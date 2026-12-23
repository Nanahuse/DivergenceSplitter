"""Sync the release branch into develop through a ruleset-compatible PR."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from typing import Any, Callable, Sequence


SYNC_TITLE = "Sync main into develop"
SYNC_MARKER = "<!-- sync-main-to-develop -->"
SYNC_BODY = """Automatically syncs `main` into `develop`.

This pull request is maintained by the **Sync main into develop** workflow.
It uses a merge commit so `main` remains in `develop`'s history.

<!-- sync-main-to-develop -->"""

REQUIRED_CHECK = "Windows x64"
ACTIONS_APP_ID = 15368
CI_WORKFLOW = "ci.yml"
TARGET_BASE_REF = "develop"
SYNCED_COMPARE_STATUSES = {"behind", "identical"}
# Repository rulesets only evaluate workflow job checks produced by these
# events. In particular, workflow_dispatch and repository_dispatch checks are
# never evaluated for required status checks.
ELIGIBLE_CHECK_EVENTS = {"push", "pull_request", "merge_group"}
ACTIVE_RUN_STATUSES = {
    "queued",
    "in_progress",
    "waiting",
    "pending",
    "requested",
    "action_required",
}
APPROVAL_REQUIRED_STATUSES = {"waiting", "action_required"}

DEFAULT_MAX_ATTEMPTS = 5
DEFAULT_WAIT_TIMEOUT_SECONDS = 3600.0
DEFAULT_POLL_SECONDS = 10.0
DEFAULT_RETRY_SECONDS = 5.0


def _gh(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["gh", *args],
        check=check,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )


def _gh_json(*args: str) -> Any:
    result = _gh(*args)
    output = result.stdout.strip()
    return json.loads(output) if output else None


def _api(repository: str, endpoint: str, *fields: str, method: str | None = None) -> Any:
    arguments = ["api"]
    if method:
        arguments.extend(["--method", method])
    arguments.append(f"repos/{repository}/{endpoint}")
    for field in fields:
        arguments.extend(["-f", field])
    return _gh_json(*arguments)


def _get_ref(repository: str, branch: str) -> str:
    data = _api(repository, f"git/ref/heads/{branch}")
    return str(data["object"]["sha"])


def _compare_status(repository: str) -> str:
    data = _api(repository, f"compare/{TARGET_BASE_REF}...main")
    return str(data["status"])


def _find_sync_pr(repository: str) -> dict[str, Any] | None:
    owner = repository.split("/", 1)[0]
    pulls = _api(
        repository,
        f"pulls?state=open&head={owner}:main&base={TARGET_BASE_REF}&per_page=100",
    )
    for pull in pulls:
        if SYNC_MARKER in (pull.get("body") or ""):
            return pull
    return None


def _ensure_sync_pr(repository: str) -> dict[str, Any]:
    existing = _find_sync_pr(repository)
    if existing:
        print(f"Reusing pull request #{existing['number']}: {existing['html_url']}")
        return existing

    created = _api(
        repository,
        "pulls",
        f"title={SYNC_TITLE}",
        "head=main",
        f"base={TARGET_BASE_REF}",
        f"body={SYNC_BODY}",
        method="POST",
    )
    print(f"Opened pull request #{created['number']}: {created['html_url']}")
    return created


def _get_pr(repository: str, number: int) -> dict[str, Any]:
    return _api(repository, f"pulls/{number}")


def _run_for_pull_request(run: dict[str, Any], number: int) -> bool:
    return any(
        pull.get("number") == number
        for pull in (run.get("pull_requests") or [])
    )


def _check_run_suite_id(run: dict[str, Any]) -> Any:
    suite = run.get("check_suite")
    if isinstance(suite, dict):
        return suite.get("id")
    return None


def _eligible_check_runs(
    repository: str,
    sha: str | None,
    suite_ids: set[Any],
) -> list[dict[str, Any]]:
    if not sha or not suite_ids:
        return []
    data = _api(repository, f"commits/{sha}/check-runs?per_page=100")
    return [
        run
        for run in data.get("check_runs", [])
        if run.get("name") == REQUIRED_CHECK
        and (run.get("app") or {}).get("id") == ACTIONS_APP_ID
        and _check_run_suite_id(run) in suite_ids
    ]


def _required_check_state(
    repository: str,
    pull: dict[str, Any],
    push_suite_ids: set[Any],
    pull_request_suite_ids: set[Any],
) -> tuple[str, Any]:
    head_sha = (pull.get("head") or {}).get("sha")
    merge_sha = pull.get("merge_commit_sha")
    runs = _eligible_check_runs(repository, head_sha, push_suite_ids)
    runs.extend(
        _eligible_check_runs(repository, merge_sha, pull_request_suite_ids)
    )
    if not runs:
        return "missing", None

    pending = [run for run in runs if run.get("status") != "completed"]
    if pending:
        latest = max(pending, key=lambda run: run.get("id", 0))
        return "pending", latest.get("html_url")

    latest = max(runs, key=lambda run: run.get("id", 0))
    if latest.get("conclusion") == "success":
        return "success", latest.get("html_url")
    return "failure", (latest.get("html_url"), latest.get("conclusion"))


def _run_awaiting_approval(run: dict[str, Any]) -> bool:
    return (
        run.get("status") in APPROVAL_REQUIRED_STATUSES
        or run.get("conclusion") == "action_required"
    )


def _run_active(run: dict[str, Any]) -> bool:
    return (
        run.get("status") in ACTIVE_RUN_STATUSES
        or _run_awaiting_approval(run)
    )


def _approve_workflow_run(repository: str, run: dict[str, Any]) -> None:
    run_id = run.get("id")
    print(
        f"Approving {CI_WORKFLOW} pull_request run {run_id} for the sync "
        "pull request."
    )
    result = _gh(
        "api",
        "--method",
        "POST",
        f"repos/{repository}/actions/runs/{run_id}/approve",
        check=False,
    )
    if result.returncode != 0:
        detail = (
            result.stderr
            or result.stdout
            or f"gh exited with status {result.returncode}"
        ).strip()
        print(
            f"Could not approve {CI_WORKFLOW} run {run_id} automatically; "
            f"waiting for maintainer approval: {detail}",
            file=sys.stderr,
        )


def _ci_runs(repository: str, sha: str) -> list[dict[str, Any]]:
    data = _api(
        repository,
        f"actions/workflows/{CI_WORKFLOW}/runs?head_sha={sha}&per_page=100",
    )
    return [
        run
        for run in data.get("workflow_runs", [])
        if run.get("head_sha") == sha
    ]


def _wait_for_mergeable_pr(
    repository: str,
    number: int,
    *,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
    timeout_seconds: float,
    poll_seconds: float,
) -> dict[str, Any] | None:
    deadline = clock() + timeout_seconds
    while True:
        pull = _get_pr(repository, number)
        state = pull.get("state")
        if state != "open":
            return None

        mergeable_state = pull.get("mergeable_state")
        mergeable = pull.get("mergeable")
        if mergeable_state == "dirty":
            raise RuntimeError(
                f"Pull request #{number} has merge conflicts and needs manual resolution: "
                f"{pull.get('html_url')}"
            )
        if mergeable_state in {None, "", "unknown"} or mergeable is None:
            if clock() >= deadline:
                raise RuntimeError(
                    f"Timed out waiting for pull request #{number} mergeability: "
                    f"{pull.get('html_url')}"
                )
            sleep(poll_seconds)
            continue
        return pull


def _wait_for_windows_check(
    repository: str,
    number: int,
    main_sha: str,
    *,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
    timeout_seconds: float,
    poll_seconds: float,
) -> tuple[bool, str | None]:
    deadline = clock() + timeout_seconds
    approval_attempted: set[Any] = set()
    announced_wait = False

    while True:
        if _get_ref(repository, "main") != main_sha:
            return False, "main advanced while waiting for CI"

        pull = _get_pr(repository, number)
        if pull.get("state") != "open":
            return False, f"pull request #{number} changed state while waiting for CI"
        if (pull.get("head") or {}).get("sha") != main_sha:
            return False, f"pull request #{number} head changed while waiting for CI"
        if (pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
            return False, f"pull request #{number} no longer targets {TARGET_BASE_REF}"

        runs = _ci_runs(repository, main_sha)
        eligible_runs = [
            run for run in runs if run.get("event") in ELIGIBLE_CHECK_EVENTS
        ]
        push_runs = [run for run in eligible_runs if run.get("event") == "push"]
        pull_request_runs = [
            run
            for run in eligible_runs
            if run.get("event") == "pull_request"
            and _run_for_pull_request(run, number)
        ]
        push_suite_ids = {
            run.get("check_suite_id")
            for run in push_runs
            if run.get("check_suite_id") is not None
        }
        pull_request_suite_ids = {
            run.get("check_suite_id")
            for run in pull_request_runs
            if run.get("check_suite_id") is not None
        }

        state, detail = _required_check_state(
            repository, pull, push_suite_ids, pull_request_suite_ids
        )
        if state == "success":
            print(f"Required {REQUIRED_CHECK} check passed for {main_sha}.")
            return True, None
        if state == "failure":
            url, conclusion = detail
            raise RuntimeError(
                f"Required {REQUIRED_CHECK} check failed for {main_sha} "
                f"({conclusion}): {url}"
            )

        push_active = any(_run_active(run) for run in push_runs)
        if not push_active:
            for run in pull_request_runs:
                run_id = run.get("id")
                if (
                    _run_awaiting_approval(run)
                    and run_id not in approval_attempted
                ):
                    approval_attempted.add(run_id)
                    _approve_workflow_run(repository, run)

        eligible_active = any(
            _run_active(run) for run in [*push_runs, *pull_request_runs]
        )
        if not eligible_active and not announced_wait:
            print(
                f"Waiting for a ruleset-eligible push or pull_request "
                f"{CI_WORKFLOW} run for {main_sha}; workflow_dispatch checks "
                "are not evaluated."
            )
            announced_wait = True

        if clock() >= deadline:
            raise RuntimeError(
                f"Timed out waiting for the required {REQUIRED_CHECK} check on "
                f"{main_sha} from a ruleset-eligible push or pull_request CI run."
            )
        sleep(poll_seconds)


def _merge_pull_request(
    repository: str, number: int, sha: str
) -> tuple[bool, str | None]:
    result = _gh(
        "api",
        "--method",
        "PUT",
        f"repos/{repository}/pulls/{number}/merge",
        "-f",
        "merge_method=merge",
        "-f",
        f"sha={sha}",
        check=False,
    )
    if result.returncode == 0:
        data = json.loads(result.stdout.strip() or "{}")
        if data.get("merged"):
            print(
                f"Merged pull request #{number} with merge commit "
                f"{data.get('sha')}."
            )
            return True, None
        return False, str(data.get("message") or "merge was not confirmed")

    error = (result.stderr or result.stdout).strip()
    print(
        f"Merge attempt for pull request #{number} failed: {error}",
        file=sys.stderr,
    )
    return False, error or f"gh exited with status {result.returncode}"


def _sync_once(
    repository: str,
    *,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
    timeout_seconds: float,
    poll_seconds: float,
) -> tuple[bool, str | None]:
    main_sha = _get_ref(repository, "main")
    status = _compare_status(repository)
    print(f"Compare develop...main status: {status} (main={main_sha})")
    if status in SYNCED_COMPARE_STATUSES:
        print("develop already contains main; nothing to sync.")
        return True, None

    try:
        pull = _ensure_sync_pr(repository)
    except subprocess.CalledProcessError as error:
        detail = (error.stderr or error.stdout or str(error)).strip()
        return False, f"could not open sync pull request: {detail}"
    number = int(pull["number"])
    mergeable_pull = _wait_for_mergeable_pr(
        repository,
        number,
        clock=clock,
        sleep=sleep,
        timeout_seconds=timeout_seconds,
        poll_seconds=poll_seconds,
    )
    if mergeable_pull is None:
        return False, f"pull request #{number} changed state before merge"
    if (mergeable_pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
        return False, f"pull request #{number} no longer targets {TARGET_BASE_REF}"

    if _get_ref(repository, "main") != main_sha:
        return False, "main advanced before required CI finished"

    ready, reason = _wait_for_windows_check(
        repository,
        number,
        main_sha,
        clock=clock,
        sleep=sleep,
        timeout_seconds=timeout_seconds,
        poll_seconds=poll_seconds,
    )
    if not ready:
        return False, reason

    if _get_ref(repository, "main") != main_sha:
        return False, "main advanced before merge"
    current_pull = _get_pr(repository, number)
    if current_pull.get("state") != "open":
        return False, f"pull request #{number} changed state before merge"
    if (current_pull.get("head") or {}).get("sha") != main_sha:
        return False, f"pull request #{number} head changed before merge"
    if (current_pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
        return (
            False,
            f"pull request #{number} no longer targets {TARGET_BASE_REF} before merge",
        )

    merged, failure = _merge_pull_request(repository, number, main_sha)
    if not merged:
        return False, failure or f"pull request #{number} merge failed"

    status_after = _compare_status(repository)
    if status_after in SYNCED_COMPARE_STATUSES:
        print(f"develop now contains main (compare status: {status_after}).")
        return True, None
    return False, (
        "develop still does not contain main after merge "
        f"(compare status: {status_after})"
    )


def sync(
    repository: str,
    *,
    max_attempts: int = DEFAULT_MAX_ATTEMPTS,
    timeout_seconds: float = DEFAULT_WAIT_TIMEOUT_SECONDS,
    poll_seconds: float = DEFAULT_POLL_SECONDS,
    retry_seconds: float = DEFAULT_RETRY_SECONDS,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> None:
    if max_attempts < 1:
        raise RuntimeError("max_attempts must be at least 1")

    last_reason: str | None = None
    for attempt in range(1, max_attempts + 1):
        if attempt > 1:
            print(f"Retrying sync ({attempt}/{max_attempts})...")
        done, last_reason = _sync_once(
            repository,
            clock=clock,
            sleep=sleep,
            timeout_seconds=timeout_seconds,
            poll_seconds=poll_seconds,
        )
        if done:
            return
        if attempt < max_attempts:
            sleep(retry_seconds)

    raise RuntimeError(
        f"Could not sync main into develop after {max_attempts} attempts: "
        f"{last_reason or 'unknown failure'}"
    )


def main(argv: Sequence[str] | None = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--repository",
        default=os.environ.get("GITHUB_REPOSITORY", ""),
        help="GitHub repository in owner/name form (defaults to GITHUB_REPOSITORY).",
    )
    args = parser.parse_args(argv)
    repository = args.repository.strip()
    if "/" not in repository:
        raise SystemExit("Repository must be supplied via --repository or GITHUB_REPOSITORY")
    sync(repository)


if __name__ == "__main__":
    main()
