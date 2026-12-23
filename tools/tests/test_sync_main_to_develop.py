"""Test main-to-develop synchronization through a PR with required CI."""

from __future__ import annotations

import copy
import io
import json
import math
import subprocess
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from email.utils import formatdate
from pathlib import Path
from typing import Any
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import sync_main_to_develop


REPOSITORY = "owner/repo"
REPOSITORY_ROOT = Path(__file__).resolve().parents[2]


class FakeClock:
    def __init__(self) -> None:
        self.now = 0.0
        self.sleeps: list[float] = []

    def time(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.sleeps.append(seconds)
        self.now += seconds


class FakeGitHub:
    """Small model of the GitHub REST behavior used by the sync script."""

    def __init__(self) -> None:
        self.parents: dict[str, tuple[str, ...]] = {}
        self.refs: dict[str, str] = {}
        self.pulls: dict[int, dict[str, Any]] = {}
        self.check_runs: dict[str, list[dict[str, Any]]] = {}
        self.check_suites: dict[int, dict[str, Any]] = {}
        self.workflow_runs: dict[str, list[dict[str, Any]]] = {}
        self.next_pull = 1
        self.next_check_run = 1000
        self.next_check_suite = 500
        self.next_workflow_run = 100
        self._commit_counter = 0

        self.merge_calls = 0
        self.merge_methods: list[str] = []
        self.approve_calls = 0
        self.approve_attempts = 0
        self.approve_allowed = True
        self.use_action_required_conclusion = False
        self.auto_pull_request_runs = True
        self.ci_conclusion = "success"
        self.run_ticks = 1
        self.manual_approval_ticks = 0
        self.mergeability_ticks = 0
        self.on_workflow_run_completed = None
        self.on_get_ref_main = None
        self.on_get_pull = None
        self.pull_request_checks_on_head = True
        self.clock: FakeClock | None = None
        self.request_limit: int | None = None
        self.request_window_seconds = 3600.0
        self.request_times: list[float] = []
        self.rate_limit_errors = 0
        self.report_rate_limit_headers = True
        self.rate_limit_status = 403
        self.rate_limit_retry_after: float | None = None
        self.forced_api_errors: list[tuple[int, str]] = []
        self.forced_endpoint_errors: list[
            tuple[str, int, str, dict[str, str]]
        ] = []
        self.request_epoch_base = 1_700_000_000.0
        self.manual_approval_after_seconds: float | None = None
        self.slow_requests: list[tuple[str, float]] = []
        self.api_request_timeouts: list[float | None] = []
        self.enforce_subprocess_timeout = True

    def add_commit(self, label: str, parents: tuple[str, ...] = ()) -> str:
        self._commit_counter += 1
        sha = f"{self._commit_counter:040x}"
        self.parents[sha] = tuple(parents)
        return sha

    def init_branches(self) -> None:
        base = self.add_commit("base")
        self.refs["develop"] = self.add_commit("develop base", (base,))
        self.refs["main"] = self.add_commit("main release", (base,))

    def add_branch(self, name: str, parent: str = "develop") -> str:
        sha = self.add_commit(f"{name} branch", (self.refs[parent],))
        self.refs[name] = sha
        return sha

    def advance(self, branch: str, label: str) -> str:
        sha = self.add_commit(label, (self.refs[branch],))
        self.refs[branch] = sha
        return sha

    def retarget_pull(self, number: int, base: str) -> None:
        pull = self.pulls[number]
        pull["base"] = {"ref": base, "sha": self.refs[base]}

    def mark_pull_conflicted(self, number: int) -> None:
        self.pulls[number]["_merge_conflict"] = True

    def is_ancestor(self, ancestor: str, descendant: str) -> bool:
        stack = [descendant]
        seen: set[str] = set()
        while stack:
            current = stack.pop()
            if current == ancestor:
                return True
            if current in seen:
                continue
            seen.add(current)
            stack.extend(self.parents.get(current, ()))
        return False

    def compare_status(self) -> str:
        main = self.refs["main"]
        develop = self.refs["develop"]
        if main == develop:
            return "identical"
        if self.is_ancestor(main, develop):
            return "behind"
        if self.is_ancestor(develop, main):
            return "ahead"
        return "diverged"

    def add_workflow_run(
        self,
        sha: str,
        *,
        event: str = "push",
        status: str = "in_progress",
        pull_number: int | None = None,
        check_sha: str | None = None,
        requires_approval: bool = False,
    ) -> dict[str, Any]:
        run_id = self.next_workflow_run
        self.next_workflow_run += 1
        suite_id = self.next_check_suite
        self.next_check_suite += 1
        target_check_sha = check_sha or sha
        pull_requests: list[dict[str, Any]] = []
        if pull_number is not None:
            entry: dict[str, Any] = {"number": pull_number}
            pull = self.pulls.get(pull_number)
            if pull is not None:
                entry["head"] = {
                    "ref": pull["head"]["ref"],
                    "sha": pull["head"]["sha"],
                }
                entry["base"] = {
                    "ref": pull["base"]["ref"],
                    "sha": pull["base"]["sha"],
                }
            pull_requests.append(entry)
        run = {
            "id": run_id,
            "name": "CI",
            "head_sha": sha,
            "head_branch": "main",
            "event": event,
            "status": "waiting" if requires_approval else status,
            "conclusion": None,
            "html_url": f"https://example.test/actions/runs/{run_id}",
            "check_suite_id": suite_id,
            "pull_requests": pull_requests,
            "_ticks": 0,
            "_check_sha": target_check_sha,
            "_pull_number": pull_number,
        }
        if requires_approval and self.use_action_required_conclusion:
            run["status"] = "completed"
            run["conclusion"] = "action_required"
        self.check_suites[suite_id] = {
            "event": event,
            "pull_number": pull_number,
            "run_id": run_id,
            # GitHub attaches pull_request check suites to the PR head SHA,
            # not to the synthetic test merge SHA.
            "head_sha": sha,
            "pull_requests": copy.deepcopy(pull_requests),
        }
        self.workflow_runs.setdefault(sha, []).append(run)
        return run

    def _append_check(
        self,
        sha: str,
        suite_id: int,
        *,
        name: str = sync_main_to_develop.REQUIRED_CHECK,
        status: str = "completed",
        conclusion: str | None = "success",
    ) -> dict[str, Any]:
        check_id = self.next_check_run
        self.next_check_run += 1
        check = {
            "id": check_id,
            "name": name,
            "head_sha": sha,
            "status": status,
            "conclusion": conclusion,
            "app": {"id": sync_main_to_develop.ACTIONS_APP_ID},
            "html_url": f"https://example.test/actions/job/{check_id}",
            "check_suite": {"id": suite_id},
            "pull_requests": copy.deepcopy(
                (self.check_suites.get(suite_id) or {}).get("pull_requests", [])
            ),
        }
        self.check_runs.setdefault(sha, []).append(check)
        return check

    def add_check(
        self,
        sha: str,
        *,
        status: str = "completed",
        conclusion: str | None = "success",
        name: str = sync_main_to_develop.REQUIRED_CHECK,
        event: str = "push",
        pull_number: int | None = None,
        check_sha: str | None = None,
    ) -> None:
        target_sha = check_sha or sha
        run = self.add_workflow_run(
            sha,
            event=event,
            status="in_progress",
            pull_number=pull_number,
            check_sha=target_sha,
        )
        run["_frozen"] = True
        if status == "completed":
            run["status"] = "completed"
            run["conclusion"] = conclusion
        self._append_check(
            target_sha,
            run["check_suite_id"],
            name=name,
            status=status,
            conclusion=conclusion,
        )

    def create_pull(
        self,
        title: str,
        body: str,
        head: str = "main",
        base: str = "develop",
    ) -> dict[str, Any]:
        number = self.next_pull
        self.next_pull += 1
        head_sha = self.refs[head]
        base_sha = self.refs[base]
        merge_sha = self.add_commit(
            f"test merge for pull request {number}", (base_sha, head_sha)
        )
        pull = {
            "number": number,
            "title": title,
            "body": body,
            "state": "open",
            "merged": False,
            "html_url": f"https://example.test/pull/{number}",
            "head": {"ref": head, "sha": head_sha},
            "base": {"ref": base, "sha": base_sha},
            "merge_commit_sha": merge_sha,
            "mergeable": True,
            "mergeable_state": "clean",
            "_mergeable_polls": 0,
        }
        self.pulls[number] = pull
        if self.auto_pull_request_runs:
            self.add_workflow_run(
                head_sha,
                event="pull_request",
                status="waiting",
                pull_number=number,
                check_sha=(
                    head_sha if self.pull_request_checks_on_head else merge_sha
                ),
                requires_approval=True,
            )
        return pull

    def _public_pull(self, pull: dict[str, Any]) -> dict[str, Any]:
        return copy.deepcopy(
            {key: value for key, value in pull.items() if not key.startswith("_")}
        )

    def _refresh_pull_merge_commit(self, pull: dict[str, Any]) -> None:
        pull["head"]["sha"] = self.refs[pull["head"]["ref"]]
        pull["base"]["sha"] = self.refs[pull["base"]["ref"]]
        if pull.get("_merge_conflict"):
            return
        merge_sha = pull.get("merge_commit_sha")
        expected = (pull["base"]["sha"], pull["head"]["sha"])
        if merge_sha and self.parents.get(merge_sha) == expected:
            return
        pull["merge_commit_sha"] = self.add_commit(
            f"test merge for pull request {pull['number']}", expected
        )

    def _completed(
        self,
        command: list[str],
        code: int,
        *,
        stdout: str = "",
        stderr: str = "",
        check: bool = True,
    ) -> subprocess.CompletedProcess[str]:
        if check and code != 0:
            raise subprocess.CalledProcessError(code, command, stdout, stderr)
        return subprocess.CompletedProcess(command, code, stdout, stderr)

    def _json(
        self, command: list[str], value: Any
    ) -> subprocess.CompletedProcess[str]:
        result = self._completed(command, 0, stdout=json.dumps(value))
        result._status = 200
        return result

    def _api_error(
        self, command: list[str], check: bool, code: int, message: str
    ) -> subprocess.CompletedProcess[str]:
        result = self._completed(
            command,
            code,
            stderr=json.dumps({"message": message}),
            check=check,
        )
        result._status = code
        return result

    def _find_workflow_run(self, run_id: int) -> dict[str, Any] | None:
        for runs in self.workflow_runs.values():
            for run in runs:
                if run.get("id") == run_id:
                    return run
        return None

    def _manual_approval_due(self, run: dict[str, Any]) -> bool:
        if (
            self.manual_approval_after_seconds is not None
            and self.clock is not None
            and self.clock.time() >= self.manual_approval_after_seconds
        ):
            return True
        if self.manual_approval_ticks:
            polls = run.get("_manual_approval_polls", 0) + 1
            run["_manual_approval_polls"] = polls
            return polls >= self.manual_approval_ticks
        return False

    def _tick_workflow_runs(self) -> None:
        for runs in self.workflow_runs.values():
            for run in runs:
                if run.get("_frozen"):
                    continue
                if run["status"] == "completed":
                    if run.get("conclusion") == "action_required":
                        if self._manual_approval_due(run):
                            run["status"] = "queued"
                            run["conclusion"] = None
                    continue
                if run["status"] in ("waiting", "action_required"):
                    if self._manual_approval_due(run):
                        run["status"] = "queued"
                    continue
                run["_ticks"] = run.get("_ticks", 0) + 1
                if run["_ticks"] >= self.run_ticks:
                    run["status"] = "completed"
                    run["conclusion"] = self.ci_conclusion
                    self._append_check(
                        run["_check_sha"],
                        run["check_suite_id"],
                        status="completed",
                        conclusion=self.ci_conclusion,
                    )
                    hook = self.on_workflow_run_completed
                    if hook is not None:
                        hook(self, run)

    def _suite_tests_pull_revision(
        self, suite: dict[str, Any], pull: dict[str, Any], head_sha: str
    ) -> bool:
        for entry in suite.get("pull_requests", []):
            if entry.get("number") != pull["number"]:
                continue
            entry_head = (entry.get("head") or {}).get("sha")
            entry_base = (entry.get("base") or {}).get("sha")
            if entry_head is None or entry_base is None:
                continue
            return entry_head == head_sha and entry_base == pull["base"]["sha"]
        return False

    def _has_eligible_required_check(
        self, pull: dict[str, Any], head_sha: str
    ) -> bool:
        merge_sha = pull.get("merge_commit_sha")
        candidates: list[tuple[str, dict[str, Any]]] = [
            (head_sha, check) for check in self.check_runs.get(head_sha, [])
        ]
        if merge_sha:
            candidates.extend(
                (merge_sha, check) for check in self.check_runs.get(merge_sha, [])
            )
        for check_sha, check in candidates:
            if check.get("name") != sync_main_to_develop.REQUIRED_CHECK:
                continue
            if (
                check.get("status", "completed") != "completed"
                or check.get("conclusion") != "success"
            ):
                continue
            suite_id = (check.get("check_suite") or {}).get("id")
            suite = self.check_suites.get(suite_id)
            if not suite:
                continue
            event = suite["event"]
            if event not in sync_main_to_develop.ELIGIBLE_CHECK_EVENTS:
                continue
            if event == "pull_request":
                if (
                    suite.get("pull_number") != pull["number"]
                    or suite.get("head_sha") != head_sha
                    or not self._suite_tests_pull_revision(suite, pull, head_sha)
                    or check_sha not in {head_sha, merge_sha}
                ):
                    continue
            elif event == "push":
                if check_sha != head_sha:
                    continue
            else:
                continue
            return True
        return False

    def _merge_pr(
        self, command: list[str], number: int, fields: dict[str, str], check: bool
    ) -> subprocess.CompletedProcess[str]:
        self.merge_calls += 1
        pull = self.pulls[number]
        merge_method = fields.get("merge_method", "merge")
        self.merge_methods.append(merge_method)

        if pull["state"] != "open":
            return self._api_error(command, check, 405, "Pull Request is not open")

        head_sha = self.refs[pull["head"]["ref"]]
        if fields.get("sha") != head_sha or self.refs["main"] != head_sha:
            return self._api_error(
                command,
                check,
                409,
                "Head branch was modified. Review and try the merge again.",
            )

        if not self._has_eligible_required_check(pull, head_sha):
            return self._api_error(
                command,
                check,
                405,
                'Required status check "Windows x64" is expected.',
            )

        base_ref = pull["base"]["ref"]
        base_sha = self.refs[base_ref]
        if merge_method == "merge":
            parents = (base_sha, head_sha)
        else:
            parents = (base_sha,)
        merge_sha = self.add_commit("merge pull request", parents)
        self.refs[base_ref] = merge_sha
        pull["state"] = "closed"
        pull["merged"] = True
        pull["merge_commit_sha"] = merge_sha
        pull["base"]["sha"] = merge_sha
        return self._json(
            command,
            {
                "sha": merge_sha,
                "merged": True,
                "message": "Pull Request successfully merged",
            },
        )

    def clock_time(self) -> float:
        return self.clock.time() if self.clock is not None else 0.0

    def seed_api_requests(self, count: int, *, age_seconds: float = 0.0) -> None:
        now = self.clock_time()
        self.request_times.extend([now - age_seconds] * count)

    def _quota_headers(self, now: float) -> dict[str, str]:
        if self.request_limit is None:
            return {}
        self.request_times = [
            timestamp
            for timestamp in self.request_times
            if now - timestamp < self.request_window_seconds
        ]
        remaining = max(0, self.request_limit - len(self.request_times))
        if self.request_times:
            reset_at = min(self.request_times) + self.request_window_seconds
        else:
            reset_at = now + self.request_window_seconds
        epoch_now = self.request_epoch_base + math.floor(now)
        epoch_reset = self.request_epoch_base + math.ceil(reset_at)
        return {
            "x-ratelimit-limit": str(self.request_limit),
            "x-ratelimit-remaining": str(remaining),
            "x-ratelimit-used": str(len(self.request_times)),
            "x-ratelimit-reset": str(int(epoch_reset)),
            "x-ratelimit-resource": "core",
            "date": formatdate(int(epoch_now), usegmt=True),
        }

    def _record_api_request(
        self, command: list[str], check: bool
    ) -> subprocess.CompletedProcess[str] | None:
        if self.request_limit is None:
            return None
        now = self.clock_time()
        self.request_times = [
            timestamp
            for timestamp in self.request_times
            if now - timestamp < self.request_window_seconds
        ]
        if len(self.request_times) >= self.request_limit:
            self.rate_limit_errors += 1
            result = self._api_error(
                command,
                check,
                self.rate_limit_status,
                "API rate limit exceeded for installation.",
            )
            if self.rate_limit_retry_after is not None:
                result._extra_headers = {
                    "retry-after": str(self.rate_limit_retry_after)
                }
            return result
        self.request_times.append(now)
        return None

    def _with_api_headers(
        self,
        command: list[str],
        result: subprocess.CompletedProcess[str],
    ) -> subprocess.CompletedProcess[str]:
        status = getattr(result, "_status", 200 if result.returncode == 0 else 500)
        headers: dict[str, str] = {}
        if self.report_rate_limit_headers or status >= 400:
            headers = self._quota_headers(self.clock_time())
        headers.update(getattr(result, "_extra_headers", {}))
        lines = [f"HTTP/2.0 {status}"]
        lines.extend(f"{key.title()}: {value}" for key, value in headers.items())
        lines.append("")
        stdout = "\r\n".join(lines) + "\r\n" + result.stdout
        return self._completed(
            command,
            result.returncode,
            stdout=stdout,
            stderr=result.stderr,
            check=False,
        )

    def _api_command(
        self, command: list[str], argv: list[str], check: bool
    ) -> subprocess.CompletedProcess[str]:
        rest = argv[1:]
        method = "GET"
        fields: dict[str, str] = {}
        endpoint: str | None = None
        index = 0
        while index < len(rest):
            token = rest[index]
            if token in ("--method", "-X"):
                method = rest[index + 1].upper()
                index += 2
            elif token in ("-i", "--include"):
                index += 1
            elif token in ("-f", "--raw-field"):
                key, value = rest[index + 1].split("=", 1)
                fields[key] = value
                index += 2
            elif token.startswith("-"):
                raise AssertionError(f"Unexpected gh api flag: {token}")
            else:
                assert endpoint is None, rest
                endpoint = token
                index += 1

        assert endpoint is not None
        prefix = f"repos/{REPOSITORY}/"
        assert endpoint.startswith(prefix), endpoint
        path = endpoint[len(prefix) :]
        route, _, query = path.partition("?")

        for index, error in enumerate(self.forced_endpoint_errors):
            route_fragment, status, message, headers = error
            if route_fragment in path:
                self.forced_endpoint_errors.pop(index)
                result = self._api_error(command, check, status, message)
                result._extra_headers = dict(headers)
                return result

        if self.forced_api_errors:
            status, message = self.forced_api_errors.pop(0)
            return self._api_error(command, check, status, message)

        rate_limited = self._record_api_request(command, check)
        if rate_limited is not None:
            return rate_limited

        if method == "GET" and route.startswith("git/ref/heads/"):
            branch = route.rsplit("/", 1)[1]
            if branch == "main" and self.on_get_ref_main is not None:
                hook = self.on_get_ref_main
                self.on_get_ref_main = None
                hook(self)
            return self._json(command, {"object": {"sha": self.refs[branch]}})

        if method == "GET" and route == "compare/develop...main":
            return self._json(command, {"status": self.compare_status()})

        if method == "GET" and route == "pulls":
            parameters = dict(
                item.split("=", 1) for item in query.split("&") if "=" in item
            )
            state = parameters.get("state")
            head_filter = parameters.get("head")
            base_filter = parameters.get("base")
            pulls = []
            for pull in sorted(self.pulls.values(), key=lambda item: item["number"]):
                if state and pull["state"] != state:
                    continue
                if base_filter and pull["base"]["ref"] != base_filter:
                    continue
                if head_filter:
                    _, _, filter_ref = head_filter.partition(":")
                    if filter_ref:
                        if filter_ref != pull["head"]["ref"]:
                            continue
                    elif head_filter != pull["head"]["ref"]:
                        continue
                self._refresh_pull_merge_commit(pull)
                pulls.append(self._public_pull(pull))
            return self._json(command, pulls)

        if method == "POST" and route == "pulls":
            pull = self.create_pull(
                fields["title"], fields.get("body", ""), fields["head"], fields["base"]
            )
            return self._json(command, self._public_pull(pull))

        if method == "GET" and route.startswith("pulls/"):
            number = int(route.split("/")[1])
            pull = self.pulls[number]
            self._refresh_pull_merge_commit(pull)
            pull["_mergeable_polls"] = pull.get("_mergeable_polls", 0) + 1
            if pull.get("_merge_conflict"):
                pull["mergeable"] = False
                pull["mergeable_state"] = "dirty"
            elif pull["_mergeable_polls"] <= self.mergeability_ticks:
                pull["mergeable"] = None
                pull["mergeable_state"] = "unknown"
            else:
                pull["mergeable"] = True
                pull["mergeable_state"] = "clean"
            response = self._public_pull(pull)
            hook = self.on_get_pull
            if hook is not None:
                self.on_get_pull = None
                hook(self, number)
            return self._json(command, response)

        if method == "PUT" and route.startswith("pulls/") and route.endswith("/merge"):
            number = int(route.split("/")[1])
            return self._merge_pr(command, number, fields, check)

        if (
            method == "POST"
            and route.startswith("actions/runs/")
            and route.endswith("/approve")
        ):
            run_id = int(route.split("/")[2])
            self.approve_attempts += 1
            run = self._find_workflow_run(run_id)
            if run is None:
                return self._api_error(command, check, 404, "Not Found")
            if not self.approve_allowed:
                return self._api_error(
                    command,
                    check,
                    403,
                    "Must have admin rights to approve this workflow run",
                )
            if (
                run["status"] not in ("waiting", "action_required")
                and run.get("conclusion") != "action_required"
            ):
                return self._api_error(
                    command, check, 409, "Workflow run is not awaiting approval"
                )
            run["status"] = "queued"
            run["conclusion"] = None
            self.approve_calls += 1
            return self._completed(
                command, 0, stdout=json.dumps({"message": "Accepted"}), check=check
            )

        if (
            method == "GET"
            and route.startswith("commits/")
            and route.endswith("/check-runs")
        ):
            sha = route.split("/")[1]
            self._tick_workflow_runs()
            runs = [dict(run) for run in self.check_runs.get(sha, [])]
            parameters = dict(
                item.split("=", 1) for item in query.split("&") if "=" in item
            )
            per_page = int(parameters.get("per_page", "30"))
            page = int(parameters.get("page", "1"))
            start = (page - 1) * per_page
            page_runs = runs[start : start + per_page]
            return self._json(
                command,
                {"total_count": len(runs), "check_runs": page_runs},
            )

        if (
            method == "GET"
            and route.startswith("actions/workflows/")
            and route.endswith("/runs")
        ):
            workflow = route.split("/")[2]
            assert workflow == sync_main_to_develop.CI_WORKFLOW, route
            parameters = dict(
                item.split("=", 1) for item in query.split("&") if "=" in item
            )
            sha = parameters["head_sha"]
            runs: list[dict[str, Any]] = []
            for run in self.workflow_runs.get(sha, []):
                public = copy.deepcopy(
                    {
                        key: value
                        for key, value in run.items()
                        if not key.startswith("_")
                    }
                )
                runs.append(public)
            per_page = int(parameters.get("per_page", "30"))
            page = int(parameters.get("page", "1"))
            start = (page - 1) * per_page
            page_runs = runs[start : start + per_page]
            return self._json(
                command,
                {"total_count": len(runs), "workflow_runs": page_runs},
            )

        if method == "GET" and route.startswith("check-suites/"):
            suite_id = int(route.split("/")[1])
            suite = self.check_suites[suite_id]
            return self._json(
                command,
                {
                    "id": suite_id,
                    "head_sha": suite["head_sha"],
                    "event": suite["event"],
                    "pull_requests": copy.deepcopy(
                        suite.get("pull_requests", [])
                    ),
                },
            )

        raise AssertionError(f"Unexpected GitHub API request: {method} {path}")

    def run(
        self, command: list[str], *, check: bool = True, **options: Any
    ) -> subprocess.CompletedProcess[str]:
        assert command[0] == "gh", command
        assert options.get("capture_output") is True, options
        timeout = options.get("timeout")
        self.api_request_timeouts.append(timeout)
        if self.slow_requests:
            fragment, delay = self.slow_requests[0]
            if fragment in " ".join(command):
                self.slow_requests.pop(0)
                if self.clock is not None:
                    if (
                        self.enforce_subprocess_timeout
                        and timeout is not None
                        and delay > timeout
                    ):
                        self.clock.now += timeout
                        raise subprocess.TimeoutExpired(command, timeout)
                    self.clock.now += delay
        argv = command[1:]
        if argv[0] == "api":
            result = self._api_command(command, argv, check)
            if "--include" in argv or "-i" in argv:
                return self._with_api_headers(command, result)
            return result
        raise AssertionError(f"Unexpected command: {command}")


class SyncMainToDevelopTests(unittest.TestCase):
    def setUp(self) -> None:
        self.remote = FakeGitHub()
        self.remote.init_branches()
        self.clock = FakeClock()
        self.enterContext(
            patch.object(
                sync_main_to_develop.subprocess,
                "run",
                side_effect=self.remote.run,
            )
        )
        self.stdout = io.StringIO()
        self.stderr = io.StringIO()
        self.enterContext(redirect_stdout(self.stdout))
        self.enterContext(redirect_stderr(self.stderr))

    def sync(self, **overrides: Any) -> None:
        options = {
            "max_attempts": 5,
            "timeout_seconds": 60,
            "poll_seconds": 1,
            "retry_seconds": 1,
            "clock": self.clock.time,
            "sleep": self.clock.sleep,
        }
        options.update(overrides)
        sync_main_to_develop.sync(REPOSITORY, **options)

    def test_creates_pr_approves_pending_pull_request_ci_and_hands_off(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        base_develop = self.remote.refs["develop"]

        self.sync()

        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.merge_methods, [])
        self.assertEqual(len(self.remote.pulls), 1)
        pull = self.remote.pulls[1]
        self.assertIn(sync_main_to_develop.SYNC_MARKER, pull["body"])
        self.assertEqual(pull["state"], "open")
        self.assertFalse(pull["merged"])
        self.assertEqual(self.remote.refs["develop"], base_develop)
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )
        self.assertNotEqual(pull["merge_commit_sha"], main_sha)
        self.assertEqual(
            self.remote.check_runs.get(pull["merge_commit_sha"], []),
            [],
        )
        self.assertTrue(self.remote.check_runs.get(main_sha))
        self.assertIn("Opened pull request #1", self.stdout.getvalue())
        self.assertIn("Approving ci.yml pull_request run", self.stdout.getvalue())
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())
        self.assertIn(
            "A maintainer must verify the base and merge it manually "
            "using a merge commit",
            self.stdout.getvalue(),
        )

    def test_pull_request_check_on_merge_commit_remains_supported(self) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.pull_request_checks_on_head = False

        self.sync()

        pull = self.remote.pulls[1]
        self.assertEqual(self.remote.check_runs.get(main_sha, []), [])
        self.assertTrue(self.remote.check_runs.get(pull["merge_commit_sha"]))
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_failed_merge_commit_check_is_not_masked_by_passing_head_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="failure",
            event="pull_request",
            pull_number=pull["number"],
            check_sha=pull["merge_commit_sha"],
        )
        self.remote.add_check(main_sha, conclusion="success", event="push")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_passing_merge_commit_check_takes_precedence_over_head_failure(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
            check_sha=pull["merge_commit_sha"],
        )
        self.remote.add_check(main_sha, conclusion="failure", event="push")

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_passing_push_check_waits_for_approval_gated_head_attached_pr_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.add_check(main_sha, conclusion="success", event="push")
        self.remote.run_ticks = 2

        self.sync()

        pull = self.remote.pulls[1]
        pull_request_runs = [
            run
            for run in self.remote.workflow_runs.get(main_sha, [])
            if run.get("event") == "pull_request"
        ]
        self.assertEqual(len(pull_request_runs), 1)
        suite = self.remote.check_suites[pull_request_runs[0]["check_suite_id"]]
        self.assertEqual(suite["head_sha"], main_sha)
        self.assertNotEqual(suite["head_sha"], pull["merge_commit_sha"])
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        output = self.stdout.getvalue()
        approval = (
            f"Approving ci.yml pull_request run {pull_request_runs[0]['id']}"
        )
        self.assertIn(approval, output)
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_metadata_only_pr_edit_preserves_passing_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(
            main_sha,
            name=sync_main_to_develop.METADATA_ONLY_CHECK,
            conclusion="skipped",
            event="pull_request",
            pull_number=pull["number"],
        )

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_metadata_only_pr_edit_does_not_mask_failing_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="failure",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(
            main_sha,
            name=sync_main_to_develop.METADATA_ONLY_CHECK,
            conclusion="skipped",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(main_sha, conclusion="success", event="push")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_paginated_metadata_only_marker_does_not_mask_failing_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        for index in range(105):
            self.remote._append_check(
                main_sha,
                900_000 + index,
                name=f"Other check {index}",
            )
        self.remote.add_check(
            main_sha,
            conclusion="failure",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(
            main_sha,
            name=sync_main_to_develop.METADATA_ONLY_CHECK,
            conclusion="skipped",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(main_sha, conclusion="success", event="push")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_paginated_workflow_runs_find_passing_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        for _ in range(100):
            metadata_run = self.remote.add_workflow_run(
                main_sha,
                event="pull_request",
                status="completed",
                pull_number=pull["number"],
            )
            metadata_run["conclusion"] = "skipped"
            self.remote._append_check(
                main_sha,
                metadata_run["check_suite_id"],
                name=sync_main_to_develop.METADATA_ONLY_CHECK,
                conclusion="skipped",
            )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
        )

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def _prepare_delayed_approval_window(
        self,
        *,
        seed_requests: int = 0,
        seed_age_seconds: float = 0.0,
        approve_allowed: bool = False,
        manual_approval_after_seconds: float | None = 40 * 60,
    ) -> tuple[dict[str, Any], dict[str, Any]]:
        main_sha = self.remote.refs["main"]
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.request_window_seconds = (
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS
        )
        self.remote.seed_api_requests(
            seed_requests, age_seconds=seed_age_seconds
        )
        self.remote.approve_allowed = approve_allowed
        self.remote.manual_approval_after_seconds = manual_approval_after_seconds
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
        )
        for _ in range(100):
            metadata_run = self.remote.add_workflow_run(
                main_sha,
                event="pull_request",
                status="completed",
                pull_number=pull["number"],
            )
            metadata_run["conclusion"] = "skipped"
            self.remote._append_check(
                main_sha,
                metadata_run["check_suite_id"],
                name=sync_main_to_develop.METADATA_ONLY_CHECK,
                conclusion="skipped",
            )
        pending_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
            requires_approval=True,
        )
        return pull, pending_run

    def _assert_delayed_approval_handoff(
        self,
        pull: dict[str, Any],
        pending_run: dict[str, Any],
    ) -> None:
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertGreaterEqual(self.clock.now, 40 * 60)
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {pending_run['id']}"
        self.assertIn(approval, output)
        self.assertIn("waiting for maintainer approval", self.stderr.getvalue())
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_paces_polling_within_hourly_budget_for_delayed_approval(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.request_window_seconds = (
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS
        )
        self.remote.approve_allowed = False
        self.remote.manual_approval_after_seconds = 40 * 60
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
        )
        for _ in range(100):
            metadata_run = self.remote.add_workflow_run(
                main_sha,
                event="pull_request",
                status="completed",
                pull_number=pull["number"],
            )
            metadata_run["conclusion"] = "skipped"
            self.remote._append_check(
                main_sha,
                metadata_run["check_suite_id"],
                name=sync_main_to_develop.METADATA_ONLY_CHECK,
                conclusion="skipped",
            )
        pending_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
            requires_approval=True,
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 0)
        self.assertLessEqual(
            len(self.remote.request_times),
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT,
        )
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertGreaterEqual(self.clock.now, 40 * 60)
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {pending_run['id']}"
        self.assertIn(approval, output)
        self.assertIn("waiting for maintainer approval", self.stderr.getvalue())
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_ordinary_api_pacing_counts_toward_ci_poll_timeout(self) -> None:
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.request_window_seconds = (
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS
        )
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        simulated_limit = (
            3 * sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
        )

        def bounded_sleep(seconds: float) -> None:
            if self.clock.now + seconds > simulated_limit:
                self.fail("CI polling exceeded the simulated time limit")
            self.clock.sleep(seconds)

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for the required Windows x64 check",
        ):
            sync_main_to_develop.sync(
                REPOSITORY,
                max_attempts=1,
                clock=self.clock.time,
                sleep=bounded_sleep,
            )

        self.assertEqual(self.remote.rate_limit_errors, 0)
        self.assertGreaterEqual(
            self.clock.now,
            sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
        )
        self.assertLess(self.clock.now, simulated_limit)
        self.assertEqual(pull["state"], "open")

    def test_paces_partially_used_quota_before_delayed_approval(self) -> None:
        pull, pending_run = self._prepare_delayed_approval_window(
            seed_requests=400
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 0)
        self.assertLessEqual(
            len(self.remote.request_times),
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT,
        )
        self._assert_delayed_approval_handoff(pull, pending_run)

    def test_paces_partially_used_quota_that_resets_during_wait(self) -> None:
        pull, pending_run = self._prepare_delayed_approval_window(
            seed_requests=400,
            seed_age_seconds=2400,
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 0)
        self.assertLessEqual(
            len(self.remote.request_times),
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT,
        )
        self._assert_delayed_approval_handoff(pull, pending_run)

    def test_recovers_from_rate_limited_response_after_quota_reset(self) -> None:
        self.remote.report_rate_limit_headers = False
        pull, pending_run = self._prepare_delayed_approval_window(
            seed_requests=(
                sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
            ),
            seed_age_seconds=3000,
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 1)
        self.assertIn(
            "GitHub API rate limit reached", self.stdout.getvalue()
        )
        self._assert_delayed_approval_handoff(pull, pending_run)

    def test_recovers_from_429_retry_after_during_wait(self) -> None:
        self.remote.report_rate_limit_headers = False
        self.remote.rate_limit_status = 429
        self.remote.rate_limit_retry_after = 5.0
        pull, pending_run = self._prepare_delayed_approval_window(
            seed_requests=(
                sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
            ),
            seed_age_seconds=3595,
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 1)
        self.assertIn(
            "GitHub API rate limit reached; waiting 5s before retrying.",
            self.stdout.getvalue(),
        )
        self._assert_delayed_approval_handoff(pull, pending_run)

    def test_quota_wait_before_approval_at_reset_does_not_timeout(self) -> None:
        pull, pending_run = self._prepare_delayed_approval_window(
            seed_requests=938,
            approve_allowed=True,
            manual_approval_after_seconds=None,
        )

        self.sync(
            max_attempts=1,
            timeout_seconds=sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS,
            poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
        )

        self.assertEqual(self.remote.rate_limit_errors, 0)
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertGreater(
            self.clock.now,
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS,
        )
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {pending_run['id']}"
        self.assertIn(approval, output)
        self.assertIn("Required Windows x64 check passed", output)
        self.assertIn("automatic merging is disabled", output)
        self.assertLess(
            output.index(approval),
            output.index("Required Windows x64 check passed"),
        )

    def test_recovers_from_bare_429_with_positive_remaining_quota(self) -> None:
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.request_window_seconds = (
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS
        )
        self.remote.forced_api_errors = [(429, "Too Many Requests")]

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.clock.sleeps[0], 60.0)
        self.assertEqual(self.remote.forced_api_errors, [])
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertIn(
            "GitHub API rate limit reached; waiting 60s before retrying.",
            self.stdout.getvalue(),
        )
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_persistent_secondary_rate_limit_uses_increasing_backoff(self) -> None:
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.request_window_seconds = (
            sync_main_to_develop.GITHUB_TOKEN_RATE_WINDOW_SECONDS
        )
        self.remote.forced_api_errors = [
            (403, "You have exceeded a secondary rate limit.")
        ] * (sync_main_to_develop.RATE_LIMIT_MAX_RETRIES + 1)

        with self.assertRaises(subprocess.CalledProcessError):
            self.sync(max_attempts=1)

        self.assertEqual(
            self.clock.sleeps,
            [60.0, 120.0, 240.0, 480.0, 960.0],
        )
        self.assertEqual(self.remote.forced_api_errors, [])

    def test_cumulative_rate_limit_backoff_stops_at_poll_deadline(self) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(main_sha, conclusion="success", event="push")
        self.remote.forced_endpoint_errors = [
            (
                "actions/workflows/ci.yml/runs?",
                429,
                "Too Many Requests",
                {"retry-after": "1800"},
            )
        ] * sync_main_to_develop.RATE_LIMIT_MAX_RETRIES

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for the required Windows x64 check",
        ):
            self.sync(
                max_attempts=1,
                timeout_seconds=(
                    sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
                ),
                poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
            )

        self.assertEqual(
            self.clock.now,
            sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
            + sync_main_to_develop.MAX_POLL_TIMEOUT_EXTENSION_SECONDS,
        )
        self.assertEqual(self.clock.sleeps, [1800.0] * 4)
        self.assertEqual(len(self.remote.forced_endpoint_errors), 1)
        self.assertEqual(pull["state"], "open")
        self.assertNotIn(
            "Required Windows x64 check passed", self.stdout.getvalue()
        )
        self.assertNotIn(
            "automatic merging is disabled", self.stdout.getvalue()
        )

    def test_mergeability_rate_limit_backoff_stops_at_poll_deadline(
        self,
    ) -> None:
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.forced_endpoint_errors = [
            (
                "pulls/1",
                429,
                "Too Many Requests",
                {"retry-after": "1800"},
            )
        ] * sync_main_to_develop.RATE_LIMIT_MAX_RETRIES

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for pull request #1 mergeability",
        ):
            self.sync(
                max_attempts=1,
                timeout_seconds=(
                    sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
                ),
                poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
            )

        self.assertEqual(
            self.clock.now,
            sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
            + sync_main_to_develop.MAX_POLL_TIMEOUT_EXTENSION_SECONDS,
        )
        self.assertEqual(self.clock.sleeps, [1800.0] * 4)
        self.assertEqual(len(self.remote.forced_endpoint_errors), 1)
        self.assertEqual(pull["state"], "open")

    def test_mergeability_poll_timeout_interrupts_slow_api_request(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.mergeability_ticks = 1
        self.remote.slow_requests = [
            ("pulls/1", 0.0),
            ("pulls/1", 7201.0),
        ]

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for pull request #1 mergeability",
        ):
            self.sync(max_attempts=2, timeout_seconds=60, poll_seconds=1)

        self.assertEqual(self.clock.now, 60.0)
        self.assertEqual(self.clock.sleeps, [1.0])
        self.assertEqual(self.remote.api_request_timeouts[-1], 59.0)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_ci_poll_timeout_interrupts_slow_api_request(self) -> None:
        self.remote.clock = self.clock
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 7201.0),
        ]

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for the required Windows x64 check",
        ):
            self.sync(max_attempts=2, timeout_seconds=60, poll_seconds=1)

        self.assertEqual(self.clock.now, 60.0)
        self.assertEqual(self.clock.sleeps, [1.0])
        self.assertEqual(self.remote.api_request_timeouts[-1], 59.0)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_branch_ref_response_reports_deadline_before_retry(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.enforce_subprocess_timeout = False
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 61.0),
        ]
        ref_reads = 0

        def advance_main(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                remote.advance("main", "main advanced during CI poll")
            else:
                remote.on_get_ref_main = advance_main

        self.remote.on_get_ref_main = advance_main

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for the required Windows x64 check",
        ):
            self.sync(max_attempts=2, timeout_seconds=60, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 61.0)
        self.assertEqual(self.remote.api_request_timeouts[-1], 60.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_branch_ref_http_parsing_reports_deadline_before_retry(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.99),
        ]
        advanced_sha: list[str] = []
        ref_reads = 0

        def advance_main(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                advanced_sha.append(
                    remote.advance("main", "main advanced during CI poll")
                )
            else:
                remote.on_get_ref_main = advance_main

        self.remote.on_get_ref_main = advance_main
        parse_api_output = sync_main_to_develop._parse_api_output

        def slow_parse_api_output(output: str) -> Any:
            parsed = parse_api_output(output)
            if advanced_sha and advanced_sha[0] in output:
                self.clock.now += 0.02
            return parsed

        with patch.object(
            sync_main_to_develop,
            "_parse_api_output",
            side_effect=slow_parse_api_output,
        ):
            with self.assertRaisesRegex(
                RuntimeError,
                "Timed out waiting for the required Windows x64 check",
            ):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 1.01)
        self.assertEqual(self.remote.api_request_timeouts[-1], 1.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_branch_ref_failed_http_response_reports_deadline(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.report_rate_limit_headers = False
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.99),
        ]
        ref_hook_calls = 0

        def fail_third_ref_read(remote: FakeGitHub) -> None:
            nonlocal ref_hook_calls
            ref_hook_calls += 1
            if ref_hook_calls == 2:
                remote.forced_endpoint_errors.append(
                    ("git/ref/heads/main", 500, "Internal Server Error", {})
                )
            else:
                remote.on_get_ref_main = fail_third_ref_read

        self.remote.on_get_ref_main = fail_third_ref_read
        observe_api_headers = sync_main_to_develop._observe_api_headers
        observed_failed_headers: list[dict[str, str]] = []

        def slow_observe_api_headers(headers: dict[str, str]) -> None:
            observe_api_headers(headers)
            if "date" in headers:
                observed_failed_headers.append(dict(headers))
                self.clock.now += 0.02

        with patch.object(
            sync_main_to_develop,
            "_observe_api_headers",
            side_effect=slow_observe_api_headers,
        ):
            with self.assertRaisesRegex(
                RuntimeError,
                "Timed out waiting for the required Windows x64 check",
            ):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_hook_calls, 2)
        self.assertEqual(len(observed_failed_headers), 1)
        self.assertEqual(self.remote.forced_endpoint_errors, [])
        self.assertEqual(self.clock.now, 1.01)
        self.assertEqual(self.remote.api_request_timeouts[-1], 1.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_early_ci_branch_ref_failed_http_response_reports_original_error(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.request_limit = (
            sync_main_to_develop.GITHUB_TOKEN_HOURLY_REQUEST_LIMIT
        )
        self.remote.report_rate_limit_headers = False
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.97),
        ]
        ref_hook_calls = 0

        def fail_third_ref_read(remote: FakeGitHub) -> None:
            nonlocal ref_hook_calls
            ref_hook_calls += 1
            if ref_hook_calls == 2:
                remote.forced_endpoint_errors.append(
                    ("git/ref/heads/main", 500, "Internal Server Error", {})
                )
            else:
                remote.on_get_ref_main = fail_third_ref_read

        self.remote.on_get_ref_main = fail_third_ref_read
        observe_api_headers = sync_main_to_develop._observe_api_headers
        observed_failed_headers: list[dict[str, str]] = []

        def slow_observe_api_headers(headers: dict[str, str]) -> None:
            observe_api_headers(headers)
            if "date" in headers:
                observed_failed_headers.append(dict(headers))
                self.clock.now += 0.02

        with patch.object(
            sync_main_to_develop,
            "_observe_api_headers",
            side_effect=slow_observe_api_headers,
        ):
            with self.assertRaises(subprocess.CalledProcessError) as raised:
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_hook_calls, 2)
        self.assertEqual(len(observed_failed_headers), 1)
        self.assertEqual(raised.exception.returncode, 500)
        self.assertIn("Internal Server Error", raised.exception.stderr)
        self.assertEqual(self.clock.now, 0.99)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_branch_ref_decoding_reports_deadline_before_retry(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.99),
        ]
        advanced_sha: list[str] = []
        ref_reads = 0

        def advance_main(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                advanced_sha.append(
                    remote.advance("main", "main advanced during CI poll")
                )
            else:
                remote.on_get_ref_main = advance_main

        self.remote.on_get_ref_main = advance_main
        real_loads = json.loads

        def slow_loads(body: str) -> Any:
            decoded = real_loads(body)
            if advanced_sha and advanced_sha[0] in body:
                self.clock.now += 0.02
            return decoded

        with patch.object(
            sync_main_to_develop.json, "loads", side_effect=slow_loads
        ):
            with self.assertRaisesRegex(
                RuntimeError,
                "Timed out waiting for the required Windows x64 check",
            ):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 1.01)
        self.assertEqual(self.remote.api_request_timeouts[-1], 1.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_branch_ref_malformed_json_reports_deadline(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.99),
        ]
        advanced_sha: list[str] = []
        ref_reads = 0

        def advance_main(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                advanced_sha.append(
                    remote.advance("main", "main advanced during CI poll")
                )
            else:
                remote.on_get_ref_main = advance_main

        self.remote.on_get_ref_main = advance_main
        real_loads = json.loads

        def malformed_loads(body: str) -> Any:
            if advanced_sha and advanced_sha[0] in body:
                self.clock.now += 0.02
                raise json.JSONDecodeError("Expecting value", body, 0)
            return real_loads(body)

        with patch.object(
            sync_main_to_develop.json, "loads", side_effect=malformed_loads
        ):
            with self.assertRaisesRegex(
                RuntimeError,
                "Timed out waiting for the required Windows x64 check",
            ):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 1.01)
        self.assertEqual(self.remote.api_request_timeouts[-1], 1.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_early_ci_branch_ref_malformed_json_reports_original_error(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.97),
        ]
        advanced_sha: list[str] = []
        ref_reads = 0

        def advance_main(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                advanced_sha.append(
                    remote.advance("main", "main advanced during CI poll")
                )
            else:
                remote.on_get_ref_main = advance_main

        self.remote.on_get_ref_main = advance_main
        real_loads = json.loads

        def malformed_loads(body: str) -> Any:
            if advanced_sha and advanced_sha[0] in body:
                self.clock.now += 0.02
                raise json.JSONDecodeError("Expecting value", body, 0)
            return real_loads(body)

        with patch.object(
            sync_main_to_develop.json, "loads", side_effect=malformed_loads
        ):
            with self.assertRaises(json.JSONDecodeError):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 0.99)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_late_ci_pull_decoding_reports_deadline_before_retry(
        self,
    ) -> None:
        self.remote.clock = self.clock
        self.remote.add_branch("release")
        self.remote.slow_requests = [
            ("git/ref/heads/main", 0.0),
            ("git/ref/heads/main", 0.0),
        ]
        ref_reads = 0
        decode_targets: list[str] = []

        def retarget_during_ci(remote: FakeGitHub) -> None:
            nonlocal ref_reads
            ref_reads += 1
            if ref_reads == 3:
                remote.retarget_pull(1, "release")
                remote.slow_requests.append(("pulls/1", 0.99))
                decode_targets.append("https://example.test/pull/1")
            else:
                remote.on_get_ref_main = retarget_during_ci

        self.remote.on_get_ref_main = retarget_during_ci
        real_loads = json.loads

        def slow_loads(body: str) -> Any:
            decoded = real_loads(body)
            if decode_targets and decode_targets[0] in body:
                decode_targets.pop(0)
                self.clock.now += 0.02
            return decoded

        with patch.object(
            sync_main_to_develop.json, "loads", side_effect=slow_loads
        ):
            with self.assertRaisesRegex(
                RuntimeError,
                "Timed out waiting for the required Windows x64 check",
            ):
                self.sync(max_attempts=2, timeout_seconds=1, poll_seconds=1)

        self.assertEqual(ref_reads, 3)
        self.assertEqual(self.clock.now, 1.01)
        self.assertEqual(self.remote.api_request_timeouts[-1], 1.0)
        self.assertNotIn("Retrying sync", self.stdout.getvalue())

    def test_rate_limit_backoff_longer_than_deadline_is_not_shortened(
        self,
    ) -> None:
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.forced_endpoint_errors = [
            (
                "actions/workflows/ci.yml/runs?",
                429,
                "Too Many Requests",
                {"retry-after": "7201"},
            )
        ]

        with self.assertRaisesRegex(
            RuntimeError,
            "Timed out waiting for the required Windows x64 check",
        ):
            self.sync(
                max_attempts=1,
                timeout_seconds=(
                    sync_main_to_develop.DEFAULT_WAIT_TIMEOUT_SECONDS
                ),
                poll_seconds=sync_main_to_develop.DEFAULT_POLL_SECONDS,
            )

        self.assertEqual(self.clock.now, 0.0)
        self.assertEqual(self.clock.sleeps, [])
        self.assertEqual(self.remote.forced_endpoint_errors, [])
        self.assertEqual(pull["state"], "open")
        self.assertNotIn("rate limit reached", self.stdout.getvalue())

    def test_api_preserves_unicode_line_separator_in_pull_title(self) -> None:
        title = "Sync\u2028main"
        raw_body = json.dumps(
            [{"number": 1, "title": title}], ensure_ascii=False
        )
        raw_output = (
            "HTTP/2.0 200\r\n"
            "Content-Type: application/json; charset=utf-8\r\n"
            "\r\n"
            + raw_body
        )
        result = subprocess.CompletedProcess(
            ["gh"], 0, stdout=raw_output, stderr=""
        )

        with patch.object(sync_main_to_develop, "_gh", return_value=result):
            pulls = sync_main_to_develop._api(
                REPOSITORY, "pulls?state=open"
            )

        self.assertEqual(pulls[0]["title"], title)

    def test_delayed_metadata_only_marker_does_not_mask_failing_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="failure",
            event="pull_request",
            pull_number=pull["number"],
        )
        delayed_metadata_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="completed",
            pull_number=pull["number"],
        )
        delayed_metadata_run["conclusion"] = "skipped"
        self.remote.add_check(main_sha, conclusion="success", event="push")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_delayed_metadata_only_marker_preserves_approval_gated_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        pending_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
        )
        delayed_metadata_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="completed",
            pull_number=pull["number"],
        )
        delayed_metadata_run["conclusion"] = "skipped"
        self.remote.add_check(main_sha, conclusion="success", event="push")

        self.sync()

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {pending_run['id']}"
        self.assertIn(approval, output)
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_metadata_only_edit_does_not_hide_newer_active_pull_request_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
        )
        self.remote.add_check(
            main_sha,
            name=sync_main_to_develop.METADATA_ONLY_CHECK,
            conclusion="skipped",
            event="pull_request",
            pull_number=pull["number"],
        )
        newer_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
            requires_approval=True,
        )

        self.sync()

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {newer_run['id']}"
        self.assertIn(approval, output)
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_metadata_only_pr_edit_does_not_hide_pending_approval_candidate(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        pending_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
            requires_approval=True,
        )
        self.remote.add_check(
            main_sha,
            name=sync_main_to_develop.METADATA_ONLY_CHECK,
            conclusion="skipped",
            event="pull_request",
            pull_number=pull["number"],
        )

        self.sync()

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {pending_run['id']}"
        self.assertIn(approval, output)
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_newer_approval_gated_suite_blocks_older_passing_merge_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        pull = self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Existing sync\n{sync_main_to_develop.SYNC_MARKER}",
        )
        merge_sha = pull["merge_commit_sha"]
        self.remote.add_check(
            main_sha,
            conclusion="success",
            event="pull_request",
            pull_number=pull["number"],
            check_sha=merge_sha,
        )
        newer_run = self.remote.add_workflow_run(
            main_sha,
            event="pull_request",
            status="waiting",
            pull_number=pull["number"],
            check_sha=merge_sha,
            requires_approval=True,
        )

        self.sync()

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        output = self.stdout.getvalue()
        approval = f"Approving ci.yml pull_request run {newer_run['id']}"
        self.assertIn(approval, output)
        self.assertLess(
            output.index(approval),
            output.index("automatic merging is disabled"),
        )

    def test_passing_head_check_waits_for_delayed_pull_request_merge_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.pull_request_checks_on_head = False
        self.remote.run_ticks = 2
        self.remote.add_check(main_sha, conclusion="success", event="push")

        self.sync()

        pull = self.remote.pulls[1]
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertTrue(self.remote.check_runs.get(pull["merge_commit_sha"]))
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_failing_head_check_approves_delayed_pull_request_merge_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.pull_request_checks_on_head = False
        self.remote.run_ticks = 2
        self.remote.add_check(main_sha, conclusion="failure", event="push")

        self.sync()

        pull = self.remote.pulls[1]
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertTrue(self.remote.check_runs.get(pull["merge_commit_sha"]))
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_noop_when_develop_already_contains_main(self) -> None:
        main_sha = self.remote.refs["main"]
        merge_sha = self.remote.add_commit(
            "existing sync", (self.remote.refs["develop"], main_sha)
        )
        self.remote.refs["develop"] = merge_sha

        self.sync()

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(len(self.remote.pulls), 0)
        self.assertIn("nothing to sync", self.stdout.getvalue())

    def test_reuses_open_pr_and_passing_push_check_without_current_pr_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.auto_pull_request_runs = False
        self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Previously opened\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(main_sha, conclusion="success", event="push")

        self.sync()

        self.assertEqual(len(self.remote.pulls), 1)
        self.assertEqual(self.remote.approve_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn("Reusing pull request #1", self.stdout.getvalue())
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_waits_for_active_push_run_before_approving_pr_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.add_workflow_run(main_sha, event="push", status="in_progress")
        self.remote.run_ticks = 2

        self.sync()

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn(1, self.clock.sleeps)

    def test_failed_windows_check_blocks_merge(self) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.auto_pull_request_runs = False
        self.remote.add_check(main_sha, conclusion="failure", event="push")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync()

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )

    def test_ignores_workflow_dispatch_success_and_uses_eligible_pull_request_run(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.add_check(
            main_sha, conclusion="success", event="workflow_dispatch"
        )

        self.sync()

        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_workflow_dispatch_only_success_does_not_satisfy_required_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.auto_pull_request_runs = False
        self.remote.add_check(
            main_sha, conclusion="success", event="workflow_dispatch"
        )

        with self.assertRaisesRegex(RuntimeError, "ruleset-eligible"):
            self.sync(max_attempts=1, timeout_seconds=3)

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.approve_attempts, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertIn(
            "workflow_dispatch checks are not evaluated", self.stdout.getvalue()
        )

        result = self.remote.run(
            [
                "gh",
                "api",
                "--method",
                "PUT",
                f"repos/{REPOSITORY}/pulls/1/merge",
                "-f",
                "merge_method=merge",
                "-f",
                f"sha={main_sha}",
            ],
            check=False,
            capture_output=True,
        )
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)

    def test_waits_for_maintainer_approval_of_pending_pull_request_run(self) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.approve_allowed = False
        self.remote.manual_approval_ticks = 2

        self.sync(timeout_seconds=30)

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn("waiting for maintainer approval", self.stderr.getvalue())
        self.assertIn("A maintainer must verify the base", self.stdout.getvalue())

    def test_approves_pull_request_run_with_action_required_conclusion(self) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        self.remote.use_action_required_conclusion = True

        self.sync()

        self.assertEqual(self.remote.approve_calls, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_times_out_when_pending_pull_request_run_is_not_approved(self) -> None:
        self.remote.approve_allowed = False

        with self.assertRaisesRegex(RuntimeError, "ruleset-eligible"):
            self.sync(max_attempts=1, timeout_seconds=3)

        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.approve_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)

    def test_concurrent_retarget_after_final_pull_check_is_never_merged(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        release_sha = self.remote.add_branch("release")

        def arm_retarget(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if run.get("event") == "pull_request":
                remote.on_get_pull = lambda state, number: state.retarget_pull(
                    number, "release"
                )

        self.remote.on_workflow_run_completed = arm_retarget

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.refs["release"], release_sha)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertEqual(self.remote.pulls[1]["base"]["ref"], "release")
        self.assertFalse(self.remote.is_ancestor(main_sha, self.remote.refs["release"]))
        self.assertFalse(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_waits_for_pr_mergeability_to_resolve(self) -> None:
        develop_before = self.remote.refs["develop"]
        self.remote.mergeability_ticks = 2

        self.sync()

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertGreaterEqual(self.clock.sleeps.count(1), 2)

    def test_conflict_introduced_during_ci_blocks_handoff(self) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]

        def introduce_conflict(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if run.get("event") == "pull_request":
                remote.advance("develop", "conflicting develop change")
                remote.mark_pull_conflicted(1)

        self.remote.on_workflow_run_completed = introduce_conflict

        with self.assertRaisesRegex(RuntimeError, "merge conflicts"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertNotEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_develop_advance_replacing_merge_commit_rechecks_failing_ci(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.pull_request_checks_on_head = False

        def replace_merge_commit(remote: FakeGitHub) -> None:
            remote.advance("develop", "nonconflicting develop change")
            pull = remote.pulls[1]
            remote._refresh_pull_merge_commit(pull)
            remote.add_check(
                main_sha,
                conclusion="failure",
                event="pull_request",
                pull_number=pull["number"],
                check_sha=pull["merge_commit_sha"],
            )

        def arm_replacement(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if run.get("event") == "pull_request":
                remote.on_get_ref_main = replace_merge_commit

        self.remote.on_workflow_run_completed = arm_replacement

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync(max_attempts=1, timeout_seconds=30)

        pull = self.remote.pulls[1]
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertNotEqual(pull["merge_commit_sha"], main_sha)
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )
        self.assertIn("re-evaluating required checks", self.stdout.getvalue())
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_develop_advance_does_not_reuse_stale_head_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]

        def advance_without_replacement(
            remote: FakeGitHub, run: dict[str, Any]
        ) -> None:
            if run.get("event") == "pull_request":
                remote.advance("develop", "nonconflicting develop change")
                remote._refresh_pull_merge_commit(remote.pulls[1])

        self.remote.on_workflow_run_completed = advance_without_replacement

        with self.assertRaisesRegex(RuntimeError, "ruleset-eligible"):
            self.sync(max_attempts=1, timeout_seconds=4)

        pull = self.remote.pulls[1]
        self.assertTrue(self.remote.check_runs.get(main_sha))
        self.assertFalse(self.remote.check_runs.get(pull["merge_commit_sha"]))
        self.assertEqual(self.remote.approve_attempts, 1)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(pull["state"], "open")
        self.assertIn("re-evaluating required checks", self.stdout.getvalue())
        self.assertNotIn("automatic merging is disabled", self.stdout.getvalue())

    def test_develop_advance_waits_for_replacement_head_pull_request_check(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        replacement_runs: list[dict[str, Any]] = []

        def add_replacement(remote: FakeGitHub) -> None:
            remote.advance("develop", "nonconflicting develop change")
            pull = remote.pulls[1]
            remote._refresh_pull_merge_commit(pull)
            replacement_runs.append(
                remote.add_workflow_run(
                    main_sha,
                    event="pull_request",
                    status="waiting",
                    pull_number=pull["number"],
                    check_sha=main_sha,
                    requires_approval=True,
                )
            )

        def arm_replacement(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if run.get("event") == "pull_request" and not replacement_runs:
                remote.on_get_ref_main = add_replacement

        self.remote.on_workflow_run_completed = arm_replacement

        self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(len(replacement_runs), 1)
        replacement = replacement_runs[0]
        replacement_checks = [
            check
            for check in self.remote.check_runs.get(main_sha, [])
            if (check.get("check_suite") or {}).get("id")
            == replacement["check_suite_id"]
        ]
        self.assertEqual(len(replacement_checks), 1)
        self.assertEqual(replacement_checks[0]["conclusion"], "success")
        self.assertEqual(self.remote.approve_attempts, 2)
        self.assertEqual(self.remote.approve_calls, 2)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertIn("re-evaluating required checks", self.stdout.getvalue())
        self.assertIn("automatic merging is disabled", self.stdout.getvalue())

    def test_retarget_before_handoff_blocks_new_destination(self) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        release_sha = self.remote.add_branch("release")

        def retarget_after_ci(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if run.get("event") == "pull_request":
                remote.on_get_ref_main = lambda state: state.retarget_pull(1, "release")

        self.remote.on_workflow_run_completed = retarget_after_ci

        with self.assertRaisesRegex(RuntimeError, "no longer targets develop"):
            self.sync(max_attempts=1, timeout_seconds=30)

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertEqual(self.remote.refs["release"], release_sha)
        self.assertEqual(self.remote.pulls[1]["base"]["ref"], "release")
        self.assertFalse(self.remote.is_ancestor(main_sha, self.remote.refs["release"]))
        self.assertFalse(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))

    def test_retarget_while_waiting_for_ci_retries_with_new_develop_pr(self) -> None:
        main_sha = self.remote.refs["main"]
        develop_before = self.remote.refs["develop"]
        release_sha = self.remote.add_branch("release")

        def retarget_during_ci(remote: FakeGitHub, run: dict[str, Any]) -> None:
            if (
                run.get("event") == "pull_request"
                and remote.pulls[1]["base"]["ref"] == "develop"
            ):
                remote.retarget_pull(1, "release")

        self.remote.on_workflow_run_completed = retarget_during_ci

        self.sync(max_attempts=2)

        self.assertEqual(self.remote.refs["release"], release_sha)
        self.assertEqual(self.remote.pulls[1]["state"], "open")
        self.assertEqual(self.remote.pulls[1]["base"]["ref"], "release")
        self.assertEqual(self.remote.pulls[2]["state"], "open")
        self.assertEqual(self.remote.pulls[2]["base"]["ref"], "develop")
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(self.remote.refs["develop"], develop_before)
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )
        self.assertFalse(self.remote.is_ancestor(main_sha, self.remote.refs["release"]))


class SyncWorkflowTests(unittest.TestCase):
    def test_workflow_prepares_pr_with_required_permissions(self) -> None:
        workflow = (
            REPOSITORY_ROOT / ".github/workflows/sync-main-to-develop.yml"
        ).read_text(encoding="utf-8")

        self.assertIn("workflow_dispatch:", workflow)
        self.assertIn("branches: [main]", workflow)
        self.assertIn("group: sync-main-to-develop", workflow)
        for permission in (
            "actions: write",
            "checks: read",
            "contents: write",
            "pull-requests: write",
        ):
            self.assertIn(permission, workflow)
        self.assertIn("python3 tools/sync_main_to_develop.py", workflow)
        self.assertNotIn("git push", workflow)


if __name__ == "__main__":
    unittest.main()
