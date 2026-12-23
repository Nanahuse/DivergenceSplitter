"""Test main-to-develop synchronization through a PR with required CI."""

from __future__ import annotations

import io
import json
import subprocess
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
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
        self.workflow_runs: dict[str, list[dict[str, Any]]] = {}
        self.next_pull = 1
        self.next_check_run = 1000
        self.next_workflow_run = 100
        self._commit_counter = 0

        self.dispatch_calls = 0
        self.merge_calls = 0
        self.merge_methods: list[str] = []
        self.ci_conclusion = "success"
        self.run_ticks = 1
        self.mergeability_ticks = 0
        self.advance_develop_before_merge = None
        self.fail_first_merge_after_advance = False
        self._merge_after_advance_failed = False

    def add_commit(self, label: str, parents: tuple[str, ...] = ()) -> str:
        self._commit_counter += 1
        sha = f"{self._commit_counter:040x}"
        self.parents[sha] = tuple(parents)
        return sha

    def init_branches(self) -> None:
        base = self.add_commit("base")
        self.refs["develop"] = self.add_commit("develop base", (base,))
        self.refs["main"] = self.add_commit("main release", (base,))

    def advance(self, branch: str, label: str) -> str:
        sha = self.add_commit(label, (self.refs[branch],))
        self.refs[branch] = sha
        return sha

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

    def add_check(
        self,
        sha: str,
        *,
        status: str = "completed",
        conclusion: str | None = "success",
        name: str = sync_main_to_develop.REQUIRED_CHECK,
    ) -> None:
        check_id = self.next_check_run
        self.next_check_run += 1
        self.check_runs.setdefault(sha, []).append(
            {
                "id": check_id,
                "name": name,
                "status": status,
                "conclusion": conclusion,
                "app": {"id": sync_main_to_develop.ACTIONS_APP_ID},
                "html_url": f"https://example.test/actions/job/{check_id}",
            }
        )

    def add_workflow_run(
        self, sha: str, *, event: str = "push", status: str = "in_progress"
    ) -> dict[str, Any]:
        run_id = self.next_workflow_run
        self.next_workflow_run += 1
        run = {
            "id": run_id,
            "name": "CI",
            "head_sha": sha,
            "event": event,
            "status": status,
            "conclusion": None,
            "html_url": f"https://example.test/actions/runs/{run_id}",
            "_ticks": 0,
        }
        self.workflow_runs.setdefault(sha, []).append(run)
        return run

    def create_pull(
        self,
        title: str,
        body: str,
        head: str = "main",
        base: str = "develop",
    ) -> dict[str, Any]:
        number = self.next_pull
        self.next_pull += 1
        pull = {
            "number": number,
            "title": title,
            "body": body,
            "state": "open",
            "merged": False,
            "html_url": f"https://example.test/pull/{number}",
            "head": {"ref": head, "sha": self.refs[head]},
            "base": {"ref": base, "sha": self.refs[base]},
            "mergeable": True,
            "mergeable_state": "clean",
            "_mergeable_polls": 0,
        }
        self.pulls[number] = pull
        return pull

    def _public_pull(self, pull: dict[str, Any]) -> dict[str, Any]:
        return {key: value for key, value in pull.items() if not key.startswith("_")}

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
        return self._completed(command, 0, stdout=json.dumps(value))

    def _api_error(
        self, command: list[str], check: bool, code: int, message: str
    ) -> subprocess.CompletedProcess[str]:
        return self._completed(
            command,
            code,
            stderr=json.dumps({"message": message}),
            check=check,
        )

    def _tick_workflow_runs(self) -> None:
        for sha, runs in self.workflow_runs.items():
            for run in runs:
                if run["status"] == "completed":
                    continue
                run["_ticks"] = run.get("_ticks", 0) + 1
                if run["_ticks"] >= self.run_ticks:
                    run["status"] = "completed"
                    run["conclusion"] = self.ci_conclusion
                    self.add_check(sha, conclusion=self.ci_conclusion)

    def _workflow_command(
        self, command: list[str], argv: list[str], check: bool
    ) -> subprocess.CompletedProcess[str]:
        assert argv[:3] == [
            "workflow",
            "run",
            sync_main_to_develop.CI_WORKFLOW,
        ], argv
        assert "--repo" in argv and argv[argv.index("--repo") + 1] == REPOSITORY
        assert "--ref" in argv and argv[argv.index("--ref") + 1] == "main"
        self.dispatch_calls += 1
        self.add_workflow_run(
            self.refs["main"], event="workflow_dispatch", status="queued"
        )
        return self._completed(command, 0, check=check)

    def _merge_pr(
        self, command: list[str], number: int, fields: dict[str, str], check: bool
    ) -> subprocess.CompletedProcess[str]:
        self.merge_calls += 1
        pull = self.pulls[number]
        merge_method = fields.get("merge_method", "merge")
        self.merge_methods.append(merge_method)

        if pull["state"] != "open":
            return self._api_error(command, check, 405, "Pull Request is not open")

        if self.advance_develop_before_merge is not None:
            callback = self.advance_develop_before_merge
            self.advance_develop_before_merge = None
            callback(self)
            if (
                self.fail_first_merge_after_advance
                and not self._merge_after_advance_failed
            ):
                self._merge_after_advance_failed = True
                return self._api_error(
                    command,
                    check,
                    405,
                    "Base branch was modified. Review and try the merge again.",
                )

        head_sha = self.refs[pull["head"]["ref"]]
        if fields.get("sha") != head_sha or self.refs["main"] != head_sha:
            return self._api_error(
                command,
                check,
                409,
                "Head branch was modified. Review and try the merge again.",
            )

        has_success = any(
            run.get("name") == sync_main_to_develop.REQUIRED_CHECK
            and run.get("conclusion") == "success"
            for run in self.check_runs.get(head_sha, [])
        )
        if not has_success:
            return self._api_error(
                command,
                check,
                405,
                'Required status check "Windows x64" is expected.',
            )

        if merge_method == "merge":
            parents = (self.refs["develop"], head_sha)
        else:
            parents = (self.refs["develop"],)
        merge_sha = self.add_commit("merge pull request", parents)
        self.refs["develop"] = merge_sha
        pull["state"] = "closed"
        pull["merged"] = True
        pull["merge_commit_sha"] = merge_sha
        return self._json(
            command,
            {
                "sha": merge_sha,
                "merged": True,
                "message": "Pull Request successfully merged",
            },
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

        if method == "GET" and route.startswith("git/ref/heads/"):
            branch = route.rsplit("/", 1)[1]
            return self._json(command, {"object": {"sha": self.refs[branch]}})

        if method == "GET" and route == "compare/develop...main":
            return self._json(command, {"status": self.compare_status()})

        if method == "GET" and route == "pulls":
            pulls = []
            for pull in sorted(self.pulls.values(), key=lambda item: item["number"]):
                if pull["state"] != "open":
                    continue
                pull["head"]["sha"] = self.refs[pull["head"]["ref"]]
                pull["base"]["sha"] = self.refs[pull["base"]["ref"]]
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
            pull["head"]["sha"] = self.refs[pull["head"]["ref"]]
            pull["base"]["sha"] = self.refs[pull["base"]["ref"]]
            pull["_mergeable_polls"] = pull.get("_mergeable_polls", 0) + 1
            if pull["_mergeable_polls"] <= self.mergeability_ticks:
                pull["mergeable"] = None
                pull["mergeable_state"] = "unknown"
            else:
                pull["mergeable"] = True
                pull["mergeable_state"] = "clean"
            return self._json(command, self._public_pull(pull))

        if method == "PUT" and route.startswith("pulls/") and route.endswith("/merge"):
            number = int(route.split("/")[1])
            return self._merge_pr(command, number, fields, check)

        if (
            method == "GET"
            and route.startswith("commits/")
            and route.endswith("/check-runs")
        ):
            sha = route.split("/")[1]
            self._tick_workflow_runs()
            runs = [dict(run) for run in self.check_runs.get(sha, [])]
            return self._json(
                command, {"total_count": len(runs), "check_runs": runs}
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
            runs = []
            for run in self.workflow_runs.get(sha, []):
                public = dict(run)
                public.pop("_ticks", None)
                runs.append(public)
            return self._json(
                command, {"total_count": len(runs), "workflow_runs": runs}
            )

        raise AssertionError(f"Unexpected GitHub API request: {method} {path}")

    def run(
        self, command: list[str], *, check: bool = True, **options: Any
    ) -> subprocess.CompletedProcess[str]:
        assert command[0] == "gh", command
        assert options.get("capture_output") is True, options
        argv = command[1:]
        if argv[0] == "workflow":
            return self._workflow_command(command, argv, check)
        if argv[0] == "api":
            return self._api_command(command, argv, check)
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

    def test_creates_pr_dispatches_ci_and_merges_with_merge_commit(self) -> None:
        main_sha = self.remote.refs["main"]
        base_develop = self.remote.refs["develop"]

        self.sync()

        self.assertEqual(self.remote.dispatch_calls, 1)
        self.assertEqual(self.remote.merge_calls, 1)
        self.assertEqual(self.remote.merge_methods, ["merge"])
        self.assertEqual(len(self.remote.pulls), 1)
        pull = self.remote.pulls[1]
        self.assertIn(sync_main_to_develop.SYNC_MARKER, pull["body"])
        self.assertEqual(pull["state"], "closed")
        self.assertTrue(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertTrue(
            self.remote.is_ancestor(base_develop, self.remote.refs["develop"])
        )
        merge_sha = self.remote.refs["develop"]
        self.assertEqual(self.remote.parents[merge_sha], (base_develop, main_sha))
        self.assertIn("Opened pull request #1", self.stdout.getvalue())

    def test_noop_when_develop_already_contains_main(self) -> None:
        main_sha = self.remote.refs["main"]
        merge_sha = self.remote.add_commit(
            "existing sync", (self.remote.refs["develop"], main_sha)
        )
        self.remote.refs["develop"] = merge_sha

        self.sync()

        self.assertEqual(self.remote.dispatch_calls, 0)
        self.assertEqual(self.remote.merge_calls, 0)
        self.assertEqual(len(self.remote.pulls), 0)
        self.assertIn("nothing to sync", self.stdout.getvalue())

    def test_reuses_open_pr_and_passing_windows_check(self) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.create_pull(
            sync_main_to_develop.SYNC_TITLE,
            f"Previously opened\n{sync_main_to_develop.SYNC_MARKER}",
        )
        self.remote.add_check(main_sha, conclusion="success")

        self.sync()

        self.assertEqual(len(self.remote.pulls), 1)
        self.assertEqual(self.remote.dispatch_calls, 0)
        self.assertEqual(self.remote.merge_calls, 1)
        self.assertTrue(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertIn("Reusing pull request #1", self.stdout.getvalue())

    def test_waits_for_existing_active_ci_run_instead_of_dispatching_duplicate(
        self,
    ) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.add_workflow_run(main_sha, event="push", status="in_progress")
        self.remote.run_ticks = 2

        self.sync()

        self.assertEqual(self.remote.dispatch_calls, 0)
        self.assertEqual(self.remote.merge_calls, 1)
        self.assertTrue(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertIn(1, self.clock.sleeps)

    def test_failed_windows_check_blocks_merge(self) -> None:
        main_sha = self.remote.refs["main"]
        self.remote.add_check(main_sha, conclusion="failure")

        with self.assertRaisesRegex(RuntimeError, "Windows x64 check failed"):
            self.sync()

        self.assertEqual(self.remote.merge_calls, 0)
        self.assertFalse(
            self.remote.is_ancestor(main_sha, self.remote.refs["develop"])
        )

    def test_develop_advance_before_merge_is_preserved_in_merge_commit(self) -> None:
        main_sha = self.remote.refs["main"]
        advanced: list[str] = []

        def advance_develop(remote: FakeGitHub) -> None:
            advanced.append(remote.advance("develop", "ordinary develop update"))

        self.remote.advance_develop_before_merge = advance_develop
        self.remote.fail_first_merge_after_advance = False

        self.sync()

        advance_sha = advanced[0]
        self.assertEqual(self.remote.merge_calls, 1)
        self.assertTrue(
            self.remote.is_ancestor(advance_sha, self.remote.refs["develop"])
        )
        self.assertTrue(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertEqual(
            self.remote.parents[self.remote.refs["develop"]],
            (advance_sha, main_sha),
        )

    def test_retries_when_develop_advances_during_merge(self) -> None:
        main_sha = self.remote.refs["main"]
        advanced: list[str] = []

        def advance_develop(remote: FakeGitHub) -> None:
            advanced.append(remote.advance("develop", "ordinary develop update"))

        self.remote.advance_develop_before_merge = advance_develop
        self.remote.fail_first_merge_after_advance = True

        self.sync(max_attempts=3)

        advance_sha = advanced[0]
        self.assertEqual(self.remote.merge_calls, 2)
        self.assertEqual(self.remote.merge_methods, ["merge", "merge"])
        self.assertEqual(len(self.remote.pulls), 1)
        self.assertTrue(
            self.remote.is_ancestor(advance_sha, self.remote.refs["develop"])
        )
        self.assertTrue(self.remote.is_ancestor(main_sha, self.remote.refs["develop"]))
        self.assertEqual(
            self.remote.parents[self.remote.refs["develop"]],
            (advance_sha, main_sha),
        )
        self.assertIn("Retrying sync (2/3)", self.stdout.getvalue())

    def test_waits_for_pr_mergeability_to_resolve(self) -> None:
        self.remote.mergeability_ticks = 2

        self.sync()

        self.assertEqual(self.remote.merge_calls, 1)
        self.assertGreaterEqual(self.clock.sleeps.count(1), 2)


class SyncWorkflowTests(unittest.TestCase):
    def test_workflow_uses_pr_merge_with_required_permissions(self) -> None:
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
