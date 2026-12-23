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
SYNCED_COMPARE_STATUSES = {"behind", "identical"}
ACTIVE_RUN_STATUSES = {"queued", "in_progress", "waiting", "pending", "requested"}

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
    data = _api(repository, "compare/develop...main")
    return str(data["status"])


def _find_sync_pr(repository: str) -> dict[str, Any] | None:
    owner = repository.split("/", 1)[0]
    pulls = _api(
        repository,
        f"pulls?state=open&head={owner}:main&base=develop&per_page=100",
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
        "base=develop",
        f"body={SYNC_BODY}",
        method="POST",
    )
    print(f"Opened pull request #{created['number']}: {created['html_url']}")
    return created


def _get_pr(repository: str, number: int) -> dict[str, Any]:
    return _api(repository, f"pulls/{number}")


def _windows_check_state(repository: str, sha: str) -> tuple[str, Any]:
    data = _api(repository, f"commits/{sha}/check-runs?per_page=100")
    runs = [
        run
        for run in data.get("check_runs", [])
        if run.get("name") == REQUIRED_CHECK
        and (run.get("app") or {}).get("id") == ACTIONS_APP_ID
    ]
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
    main_sha: str,
    *,
    clock: Callable[[], float],
    sleep: Callable[[float], None],
    timeout_seconds: float,
    poll_seconds: float,
) -> tuple[bool, str | None]:
    deadline = clock() + timeout_seconds
    dispatch_attempted = False
    known_run_ids: set[Any] = set()

    while True:
        if _get_ref(repository, "main") != main_sha:
            return False, "main advanced while waiting for CI"

        state, detail = _windows_check_state(repository, main_sha)
        if state == "success":
            print(f"Required {REQUIRED_CHECK} check passed for {main_sha}.")
            return True, None
        if state == "failure":
            url, conclusion = detail
            raise RuntimeError(
                f"Required {REQUIRED_CHECK} check failed for {main_sha} "
                f"({conclusion}): {url}"
            )

        runs = _ci_runs(repository, main_sha)
        active = [run for run in runs if run.get("status") in ACTIVE_RUN_STATUSES]
        if state == "pending" or active:
            pass
        elif not dispatch_attempted:
            known_run_ids = {run.get("id") for run in runs}
            print(
                f"Dispatching {CI_WORKFLOW} on main at {main_sha} because no "
                f"in-progress CI run will report {REQUIRED_CHECK}."
            )
            _gh(
                "workflow",
                "run",
                CI_WORKFLOW,
                "--repo",
                repository,
                "--ref",
                "main",
            )
            dispatch_attempted = True
        else:
            new_runs = [run for run in runs if run.get("id") not in known_run_ids]
            completed = [
                run for run in new_runs if run.get("status") == "completed"
            ]
            if completed:
                latest = max(completed, key=lambda run: run.get("id", 0))
                if latest.get("conclusion") != "success":
                    raise RuntimeError(
                        f"Dispatched {CI_WORKFLOW} run failed for {main_sha}: "
                        f"{latest.get('html_url')} ({latest.get('conclusion')})"
                    )

        if clock() >= deadline:
            raise RuntimeError(
                f"Timed out waiting for the required {REQUIRED_CHECK} check on "
                f"{main_sha}."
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

    if _get_ref(repository, "main") != main_sha:
        return False, "main advanced before required CI finished"

    ready, reason = _wait_for_windows_check(
        repository,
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
    if (
        current_pull.get("state") != "open"
        or (current_pull.get("head") or {}).get("sha") != main_sha
    ):
        return False, f"pull request #{number} head changed before merge"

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
