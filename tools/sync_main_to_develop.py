"""Prepare the release branch for syncing into develop through a PR."""

from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from contextvars import ContextVar
from email.utils import parsedate_to_datetime
from typing import Any, Callable, Mapping, Sequence


SYNC_TITLE = "Sync main into develop"
SYNC_MARKER = "<!-- sync-main-to-develop -->"
SYNC_BODY = """Prepares `main` for syncing into `develop`.

This pull request is maintained by the **Sync main into develop** workflow.
It uses a merge commit so `main` remains in `develop`'s history.
GitHub's pull request merge API cannot require a destination base at write
time, so a maintainer must verify the base and merge this pull request manually
using a merge commit.

<!-- sync-main-to-develop -->"""

REQUIRED_CHECK = "Windows x64"
METADATA_ONLY_CHECK = "Metadata-only PR edit"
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

GITHUB_TOKEN_HOURLY_REQUEST_LIMIT = 1000
GITHUB_TOKEN_RATE_WINDOW_SECONDS = 3600.0
GITHUB_TOKEN_REQUEST_RESERVE = 50.0
REQUEST_BURST_CAPACITY = 50.0
RATE_LIMIT_HTTP_STATUSES = {403, 429}
RATE_LIMIT_MAX_RETRIES = 5
RATE_LIMIT_RESET_PADDING_SECONDS = 1.0
DEFAULT_RATE_LIMIT_BACKOFF_SECONDS = 60.0
MAX_POLL_TIMEOUT_EXTENSION_SECONDS = GITHUB_TOKEN_RATE_WINDOW_SECONDS


def _response_epoch(headers: Mapping[str, str]) -> float:
    date_value = headers.get("date")
    if date_value:
        try:
            return parsedate_to_datetime(date_value).timestamp()
        except (TypeError, ValueError, OverflowError):
            pass
    return time.time()


class _RequestPacer:
    """Slow GitHub API requests to stay within the GITHUB_TOKEN hourly budget."""

    def __init__(
        self,
        *,
        clock: Callable[[], float],
        sleep: Callable[[float], None],
        request_limit: float = GITHUB_TOKEN_HOURLY_REQUEST_LIMIT,
        window_seconds: float = GITHUB_TOKEN_RATE_WINDOW_SECONDS,
        reserve: float = GITHUB_TOKEN_REQUEST_RESERVE,
        burst_capacity: float = REQUEST_BURST_CAPACITY,
    ) -> None:
        self._clock = clock
        self._sleep = sleep
        self._reserve = float(reserve)
        self._capacity = float(burst_capacity)
        self._tokens = float(burst_capacity)
        self._base_rate = (
            float(request_limit) - float(reserve) - float(burst_capacity)
        ) / float(window_seconds)
        if self._base_rate <= 0:
            raise ValueError(
                "request limit must exceed the reserve and burst capacity"
            )
        self._effective_rate = self._base_rate
        self._last_refill = clock()
        self._reported_remaining: float | None = None
        self._reported_reset_at: float | None = None
        self.waited_seconds = 0.0
        self.extension_waited_seconds = 0.0

    def _refill(self) -> None:
        now = self._clock()
        elapsed = now - self._last_refill
        if elapsed > 0:
            self._tokens = min(
                self._capacity, self._tokens + elapsed * self._effective_rate
            )
            self._last_refill = now

    def _wait(self, seconds: float, *, extend_timeout: bool = False) -> None:
        if seconds <= 0:
            return
        _enforce_poll_wait(seconds, extend_timeout=extend_timeout)
        self._sleep(seconds)
        self.waited_seconds += seconds
        if extend_timeout:
            self.extension_waited_seconds += seconds

    def sleep(self, seconds: float) -> None:
        self._wait(seconds, extend_timeout=True)

    def observe(self, headers: Mapping[str, str]) -> None:
        """Apply GitHub's reported remaining quota and reset time."""
        remaining_text = headers.get("x-ratelimit-remaining")
        reset_text = headers.get("x-ratelimit-reset")
        if remaining_text is None or reset_text is None:
            return
        try:
            remaining = float(remaining_text)
            reset_epoch = float(reset_text)
        except ValueError:
            return
        delay = reset_epoch - _response_epoch(headers)
        if delay <= 0:
            self._reported_remaining = None
            self._reported_reset_at = None
            self._effective_rate = self._base_rate
            return
        now = self._clock()
        self._refill()
        self._reported_remaining = max(0.0, remaining)
        self._reported_reset_at = now + delay
        spendable = self._reported_remaining - self._reserve
        refillable = spendable - self._tokens
        if refillable <= 0:
            self._effective_rate = 0.0
        else:
            self._effective_rate = min(
                self._base_rate, refillable / delay
            )

    def _refresh_reported_budget(self, now: float) -> None:
        if (
            self._reported_reset_at is not None
            and now >= self._reported_reset_at
        ):
            self._reported_remaining = None
            self._reported_reset_at = None
            self._effective_rate = self._base_rate
            self._tokens = self._capacity
            self._last_refill = now

    def acquire(self) -> None:
        self._refill()
        while True:
            now = self._clock()
            self._refresh_reported_budget(now)
            if (
                self._reported_remaining is not None
                and self._reported_reset_at is not None
                and self._reported_remaining <= self._reserve
            ):
                wait = self._reported_reset_at - now
                if wait > 0:
                    self._wait(
                        wait + RATE_LIMIT_RESET_PADDING_SECONDS,
                        extend_timeout=True,
                    )
                    self._refill()
                    continue
            if self._tokens >= 1.0:
                break
            rate = self._effective_rate
            if rate <= 0.0:
                if self._reported_reset_at is not None:
                    wait = self._reported_reset_at - now
                    if wait > 0:
                        self._wait(
                            wait + RATE_LIMIT_RESET_PADDING_SECONDS,
                            extend_timeout=True,
                        )
                        self._refill()
                        continue
                    self._refresh_reported_budget(self._clock())
                    continue
                rate = self._base_rate
            wait = (1.0 - self._tokens) / rate
            if wait <= 1e-9:
                break
            self._wait(wait)
            self._refill()
        self._tokens = max(0.0, self._tokens - 1.0)
        if self._reported_remaining is not None:
            self._reported_remaining = max(
                0.0, self._reported_remaining - 1.0
            )


_active_request_pacer: ContextVar[_RequestPacer | None] = ContextVar(
    "active_request_pacer", default=None
)


def _pace_api_request() -> None:
    pacer = _active_request_pacer.get()
    if pacer is not None:
        pacer.acquire()


def _observe_api_headers(headers: Mapping[str, str]) -> None:
    pacer = _active_request_pacer.get()
    if pacer is not None:
        pacer.observe(headers)


def _sleep_api_wait(seconds: float) -> None:
    if seconds <= 0:
        return
    _enforce_poll_wait(seconds, extend_timeout=True)
    print(
        f"GitHub API rate limit reached; waiting {seconds:.0f}s before retrying."
    )
    pacer = _active_request_pacer.get()
    if pacer is not None:
        pacer.sleep(seconds)
    else:
        time.sleep(seconds)


def _pacer_waited_seconds() -> float:
    pacer = _active_request_pacer.get()
    return pacer.waited_seconds if pacer is not None else 0.0


def _pacer_extension_waited_seconds() -> float:
    pacer = _active_request_pacer.get()
    return pacer.extension_waited_seconds if pacer is not None else 0.0


def _sleep_until_next_poll(
    sleep: Callable[[float], None],
    poll_seconds: float,
    pacer_waited_before: float,
) -> None:
    pacing_wait = max(0.0, _pacer_waited_seconds() - pacer_waited_before)
    delay = max(0.0, poll_seconds - pacing_wait)
    if delay > 0:
        _enforce_poll_wait(delay, extend_timeout=False)
        sleep(delay)


def _effective_polling_time(
    started_at: float,
    extension_waited_at_start: float,
    clock: Callable[[], float],
) -> float:
    """Return time charged to polling, excluding bounded quota waits."""
    extension_wait = min(
        MAX_POLL_TIMEOUT_EXTENSION_SECONDS,
        max(
            0.0,
            _pacer_extension_waited_seconds() - extension_waited_at_start,
        ),
    )
    return clock() - extension_wait


class _PollDeadline:
    """Bound both active polling and rate-limit timeout extensions."""

    def __init__(
        self,
        *,
        started_at: float,
        extension_waited_at_start: float,
        timeout_seconds: float,
        clock: Callable[[], float],
        timeout_message: Callable[[], str],
    ) -> None:
        self._started_at = started_at
        self._extension_waited_at_start = extension_waited_at_start
        self._deadline = started_at + timeout_seconds
        self._clock = clock
        self._timeout_message = timeout_message
        self._token: Any = None

    def __enter__(self) -> _PollDeadline:
        self._token = _active_poll_deadline.set(self)
        return self

    def __exit__(self, *_: object) -> None:
        _active_poll_deadline.reset(self._token)

    def check(self) -> None:
        if self.remaining_active_seconds() <= 0:
            raise self.timeout_error()

    def remaining_active_seconds(self) -> float:
        return self._deadline - _effective_polling_time(
            self._started_at,
            self._extension_waited_at_start,
            self._clock,
        )

    def timeout_error(self) -> RuntimeError:
        return RuntimeError(self._timeout_message())

    def before_wait(self, seconds: float, *, extend_timeout: bool) -> None:
        if seconds <= 0:
            return
        extension_waited = max(
            0.0,
            _pacer_extension_waited_seconds()
            - self._extension_waited_at_start,
        )
        future_extension_waited = extension_waited
        if extend_timeout:
            future_extension_waited += seconds
        capped_extension_wait = min(
            MAX_POLL_TIMEOUT_EXTENSION_SECONDS,
            future_extension_waited,
        )
        future_effective_time = (
            self._clock() + seconds - capped_extension_wait
        )
        if future_effective_time > self._deadline:
            raise RuntimeError(self._timeout_message())


_active_poll_deadline: ContextVar[_PollDeadline | None] = ContextVar(
    "active_poll_deadline", default=None
)


def _check_poll_deadline() -> None:
    poll_deadline = _active_poll_deadline.get()
    if poll_deadline is not None:
        poll_deadline.check()


def _enforce_poll_wait(seconds: float, *, extend_timeout: bool) -> None:
    poll_deadline = _active_poll_deadline.get()
    if poll_deadline is not None:
        poll_deadline.before_wait(
            seconds, extend_timeout=extend_timeout
        )


def _gh(*args: str, check: bool = True) -> subprocess.CompletedProcess[str]:
    poll_deadline = _active_poll_deadline.get()
    timeout: float | None = None
    if poll_deadline is not None:
        timeout = poll_deadline.remaining_active_seconds()
        if timeout <= 0:
            raise poll_deadline.timeout_error()
    try:
        return subprocess.run(
            ["gh", *args],
            check=check,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=timeout,
        )
    except subprocess.TimeoutExpired as error:
        if poll_deadline is None:
            raise
        raise poll_deadline.timeout_error() from error


def _read_http_line(text: str, index: int) -> tuple[str, int]:
    """Read one HTTP header line, treating only CR/LF as line endings."""
    end = index
    length = len(text)
    while end < length and text[end] not in "\r\n":
        end += 1
    line = text[index:end]
    if end < length and text[end] == "\r":
        end += 1
        if end < length and text[end] == "\n":
            end += 1
    elif end < length and text[end] == "\n":
        end += 1
    return line, end


def _parse_api_output(
    output: str,
) -> tuple[int | None, dict[str, str], str]:
    """Split `gh api --include` output into status, headers, and body."""
    status: int | None = None
    headers: dict[str, str] = {}
    index = 0
    length = len(output)
    while index < length:
        while index < length:
            line, next_index = _read_http_line(output, index)
            if line.strip():
                break
            index = next_index
        if index >= length:
            break
        line, next_index = _read_http_line(output, index)
        if not line.startswith("HTTP/"):
            break
        parts = line.split()
        if len(parts) >= 2 and parts[1].isdigit():
            status = int(parts[1])
        headers = {}
        index = next_index
        while index < length:
            header_line, header_next = _read_http_line(output, index)
            if not header_line.strip():
                index = header_next
                break
            key, separator, value = header_line.partition(":")
            if separator:
                headers[key.strip().lower()] = value.strip()
            index = header_next
    body = output[index:]
    return status, headers, body


def _is_rate_limit_error(
    status: int | None,
    headers: Mapping[str, str],
    detail: str,
) -> bool:
    if status not in RATE_LIMIT_HTTP_STATUSES:
        return False
    if status == 429:
        return True
    if headers.get("retry-after"):
        return True
    remaining = headers.get("x-ratelimit-remaining")
    if remaining is not None:
        try:
            if float(remaining) <= 0:
                return True
        except ValueError:
            pass
    return "rate limit" in detail.lower()


def _rate_limit_retry_delay(
    headers: Mapping[str, str], attempt: int = 0
) -> float:
    retry_after = headers.get("retry-after")
    if retry_after is not None:
        try:
            return max(0.0, float(retry_after))
        except ValueError:
            pass
    remaining = headers.get("x-ratelimit-remaining")
    reset = headers.get("x-ratelimit-reset")
    if remaining is not None and reset is not None:
        try:
            if float(remaining) <= 0:
                delay = float(reset) - _response_epoch(headers)
                return max(0.0, delay) + RATE_LIMIT_RESET_PADDING_SECONDS
        except ValueError:
            pass
    return DEFAULT_RATE_LIMIT_BACKOFF_SECONDS * (2 ** max(0, attempt))


def _api_call(
    repository: str,
    endpoint: str,
    *fields: str,
    method: str | None = None,
    check: bool = True,
) -> tuple[subprocess.CompletedProcess[str], str]:
    """Call the REST API, honoring GitHub's quota headers and rate limits."""
    arguments = ["api", "--include"]
    if method:
        arguments.extend(["--method", method])
    arguments.append(f"repos/{repository}/{endpoint}")
    for field in fields:
        arguments.extend(["-f", field])

    for attempt in range(RATE_LIMIT_MAX_RETRIES + 1):
        _check_poll_deadline()
        _pace_api_request()
        _check_poll_deadline()
        result = _gh(*arguments, check=False)
        _check_poll_deadline()
        status, headers, body = _parse_api_output(result.stdout)
        if status is None and result.returncode == 0:
            status = 200
        if status is None and result.stderr:
            stderr_status, stderr_headers, _ = _parse_api_output(
                result.stderr
            )
            status = stderr_status
            if not headers:
                headers = stderr_headers
        if status is None and result.returncode != 0:
            for candidate in sorted(RATE_LIMIT_HTTP_STATUSES):
                if f"HTTP {candidate}" in (result.stderr or ""):
                    status = candidate
                    break
        _check_poll_deadline()
        _observe_api_headers(headers)
        _check_poll_deadline()
        failed = result.returncode != 0 or (
            status is not None and status >= 400
        )
        if failed:
            detail = (result.stderr or body or result.stdout).strip()
            if (
                _is_rate_limit_error(status, headers, detail)
                and attempt < RATE_LIMIT_MAX_RETRIES
            ):
                _sleep_api_wait(_rate_limit_retry_delay(headers, attempt))
                continue
            if check:
                raise subprocess.CalledProcessError(
                    result.returncode or status or 1,
                    result.args,
                    output=result.stdout,
                    stderr=detail,
                )
        return result, body
    raise AssertionError("rate limit retry loop exited unexpectedly")


def _api(
    repository: str,
    endpoint: str,
    *fields: str,
    method: str | None = None,
) -> Any:
    _, body = _api_call(repository, endpoint, *fields, method=method)
    try:
        data = json.loads(body) if body else None
    except json.JSONDecodeError:
        _check_poll_deadline()
        raise
    _check_poll_deadline()
    return data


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


def _latest_workflow_run(
    runs: list[dict[str, Any]],
) -> dict[str, Any] | None:
    if not runs:
        return None
    return max(
        runs,
        key=lambda run: (
            run.get("check_suite_id") or 0,
            run.get("id") or 0,
        ),
    )


def _all_check_runs(repository: str, sha: str) -> list[dict[str, Any]]:
    page_size = 100
    check_runs: list[dict[str, Any]] = []
    page = 1
    while True:
        data = _api(
            repository,
            f"commits/{sha}/check-runs?per_page={page_size}&page={page}",
        )
        runs = list(data.get("check_runs", []))
        check_runs.extend(runs)
        total_count = data.get("total_count")
        if len(runs) < page_size:
            break
        if isinstance(total_count, int) and len(check_runs) >= total_count:
            break
        page += 1
    return check_runs


def _eligible_check_runs(
    check_runs: list[dict[str, Any]],
    suite_ids: set[Any],
) -> list[dict[str, Any]]:
    if not suite_ids:
        return []
    return [
        run
        for run in check_runs
        if run.get("name") == REQUIRED_CHECK
        and (run.get("app") or {}).get("id") == ACTIONS_APP_ID
        and _check_run_suite_id(run) in suite_ids
    ]


def _required_check_suite_ids(
    check_runs_by_sha: dict[str, list[dict[str, Any]]],
) -> set[Any]:
    return {
        _check_run_suite_id(check)
        for checks in check_runs_by_sha.values()
        for check in checks
        if check.get("name") == REQUIRED_CHECK
        and (check.get("app") or {}).get("id") == ACTIONS_APP_ID
    }


def _pull_request_revision_matches(
    run: dict[str, Any],
    number: int,
    base_sha: str | None,
    head_sha: str | None,
) -> bool:
    # Workflow runs and check suites are attached to the pull request head SHA.
    # The pull request association embedded in the run identifies the base and
    # head pair (and therefore the test merge revision) that the run actually
    # tested.
    for pull in run.get("pull_requests") or []:
        if pull.get("number") != number:
            continue
        entry_base = (pull.get("base") or {}).get("sha")
        entry_head = (pull.get("head") or {}).get("sha")
        if entry_base and entry_head:
            return entry_base == base_sha and entry_head == head_sha
    return False


def _ci_identity(pull: dict[str, Any]) -> tuple[Any, Any]:
    return (
        (pull.get("base") or {}).get("sha"),
        pull.get("merge_commit_sha"),
    )


def _required_check_state(
    check_runs_by_sha: dict[str, list[dict[str, Any]]],
    head_sha: str | None,
    merge_sha: str | None,
    push_suite_ids: set[Any],
    pull_request_suite_ids: set[Any],
    *,
    defer_head_fallback: bool = False,
) -> tuple[str, Any]:
    head_checks = check_runs_by_sha.get(head_sha, []) if head_sha else []
    head_pull_request_runs = _eligible_check_runs(
        head_checks,
        pull_request_suite_ids,
    )
    merge_runs: list[dict[str, Any]] = []
    if merge_sha and merge_sha != head_sha:
        merge_runs = _eligible_check_runs(
            check_runs_by_sha.get(merge_sha, []),
            pull_request_suite_ids,
        )
    pull_request_runs = merge_runs or head_pull_request_runs
    if pull_request_runs:
        runs = pull_request_runs
    elif defer_head_fallback:
        # A pull_request run for the test merge commit can still publish the
        # authoritative required check, so head fallback must not conclude.
        return "pending", None
    else:
        runs = _eligible_check_runs(head_checks, push_suite_ids)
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
    result, body = _api_call(
        repository,
        f"actions/runs/{run_id}/approve",
        method="POST",
        check=False,
    )
    if result.returncode != 0:
        detail = (
            result.stderr
            or body
            or result.stdout
            or f"gh exited with status {result.returncode}"
        ).strip()
        print(
            f"Could not approve {CI_WORKFLOW} run {run_id} automatically; "
            f"waiting for maintainer approval: {detail}",
            file=sys.stderr,
        )


def _ci_runs(repository: str, sha: str) -> list[dict[str, Any]]:
    page_size = 100
    workflow_runs: list[dict[str, Any]] = []
    page = 1
    while True:
        data = _api(
            repository,
            f"actions/workflows/{CI_WORKFLOW}/runs?head_sha={sha}"
            f"&per_page={page_size}&page={page}",
        )
        runs = list(data.get("workflow_runs", []))
        workflow_runs.extend(runs)
        total_count = data.get("total_count")
        if len(runs) < page_size:
            break
        if isinstance(total_count, int) and len(workflow_runs) >= total_count:
            break
        page += 1
    return [
        run
        for run in workflow_runs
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
    started_at = clock()
    extension_waited_at_start = _pacer_extension_waited_seconds()
    last_pull_url: list[str | None] = [None]

    def timeout_message() -> str:
        suffix = (
            f": {last_pull_url[0]}" if last_pull_url[0] is not None else ""
        )
        return (
            f"Timed out waiting for pull request #{number} mergeability"
            f"{suffix}"
        )

    poll_deadline = _PollDeadline(
        started_at=started_at,
        extension_waited_at_start=extension_waited_at_start,
        timeout_seconds=timeout_seconds,
        clock=clock,
        timeout_message=timeout_message,
    )
    with poll_deadline:
        return _wait_for_mergeable_pr_loop(
            repository,
            number,
            sleep=sleep,
            poll_seconds=poll_seconds,
            last_pull_url=last_pull_url,
        )


def _wait_for_mergeable_pr_loop(
    repository: str,
    number: int,
    *,
    sleep: Callable[[float], None],
    poll_seconds: float,
    last_pull_url: list[str | None],
) -> dict[str, Any] | None:
    while True:
        _check_poll_deadline()
        pacer_waited_before = _pacer_waited_seconds()
        pull = _get_pr(repository, number)
        last_pull_url[0] = pull.get("html_url")
        _check_poll_deadline()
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
            _sleep_until_next_poll(sleep, poll_seconds, pacer_waited_before)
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
) -> tuple[bool, str | None, tuple[Any, Any] | None]:
    started_at = clock()
    extension_waited_at_start = _pacer_extension_waited_seconds()

    def timeout_message() -> str:
        return (
            f"Timed out waiting for the required {REQUIRED_CHECK} check on "
            f"{main_sha} from a ruleset-eligible push or pull_request CI run."
        )

    poll_deadline = _PollDeadline(
        started_at=started_at,
        extension_waited_at_start=extension_waited_at_start,
        timeout_seconds=timeout_seconds,
        clock=clock,
        timeout_message=timeout_message,
    )
    with poll_deadline:
        return _wait_for_windows_check_loop(
            repository,
            number,
            main_sha,
            sleep=sleep,
            poll_seconds=poll_seconds,
        )


def _wait_for_windows_check_loop(
    repository: str,
    number: int,
    main_sha: str,
    *,
    sleep: Callable[[float], None],
    poll_seconds: float,
) -> tuple[bool, str | None, tuple[Any, Any] | None]:
    approval_attempted: set[Any] = set()
    announced_wait = False

    while True:
        _check_poll_deadline()
        pacer_waited_before = _pacer_waited_seconds()
        if _get_ref(repository, "main") != main_sha:
            return False, "main advanced while waiting for CI", None

        pull = _get_pr(repository, number)
        if pull.get("state") != "open":
            return (
                False,
                f"pull request #{number} changed state while waiting for CI",
                None,
            )
        if (pull.get("head") or {}).get("sha") != main_sha:
            return (
                False,
                f"pull request #{number} head changed while waiting for CI",
                None,
            )
        if (pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
            return (
                False,
                f"pull request #{number} no longer targets {TARGET_BASE_REF}",
                None,
            )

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
        latest_push_run = _latest_workflow_run(push_runs)
        push_suite_ids = (
            {latest_push_run.get("check_suite_id")}
            if latest_push_run is not None
            and latest_push_run.get("check_suite_id") is not None
            else set()
        )
        head_sha = (pull.get("head") or {}).get("sha")
        base_sha = (pull.get("base") or {}).get("sha")
        merge_sha = pull.get("merge_commit_sha")
        check_shas: list[str] = []
        for sha in (head_sha, merge_sha):
            if sha and sha not in check_shas:
                check_shas.append(sha)
        check_runs_by_sha = {
            sha: _all_check_runs(repository, sha) for sha in check_shas
        }
        metadata_only_suite_ids = {
            _check_run_suite_id(check)
            for checks in check_runs_by_sha.values()
            for check in checks
            if check.get("name") == METADATA_ONLY_CHECK
        }
        required_check_suite_ids = _required_check_suite_ids(
            check_runs_by_sha
        )
        # A newer completed PR run whose suite has neither the metadata-only
        # marker nor a required check may be a metadata-only edit whose marker
        # is delayed. Keep the earlier PR result or approval candidate instead
        # of treating that unclassified suite as authoritative.
        tested_pull_request_runs = [
            run
            for run in pull_request_runs
            if run.get("check_suite_id") not in metadata_only_suite_ids
            and _pull_request_revision_matches(
                run, number, base_sha, head_sha
            )
            and (
                run.get("check_suite_id") in required_check_suite_ids
                or _run_active(run)
            )
        ]
        latest_pull_request_run = _latest_workflow_run(
            tested_pull_request_runs
        )
        pull_request_suite_ids = (
            {latest_pull_request_run.get("check_suite_id")}
            if latest_pull_request_run is not None
            and latest_pull_request_run.get("check_suite_id") is not None
            else set()
        )
        defer_head_fallback = bool(
            latest_pull_request_run is not None
            and _run_active(latest_pull_request_run)
        )

        state, detail = _required_check_state(
            check_runs_by_sha,
            head_sha,
            merge_sha,
            push_suite_ids,
            pull_request_suite_ids,
            defer_head_fallback=defer_head_fallback,
        )
        _check_poll_deadline()
        if state == "success":
            print(f"Required {REQUIRED_CHECK} check passed for {main_sha}.")
            return True, None, _ci_identity(pull)
        if state == "failure":
            url, conclusion = detail
            raise RuntimeError(
                f"Required {REQUIRED_CHECK} check failed for {main_sha} "
                f"({conclusion}): {url}"
            )

        push_active = latest_push_run is not None and _run_active(
            latest_push_run
        )
        if not push_active and latest_pull_request_run is not None:
            run_id = latest_pull_request_run.get("id")
            if (
                _run_awaiting_approval(latest_pull_request_run)
                and run_id not in approval_attempted
            ):
                approval_attempted.add(run_id)
                _approve_workflow_run(repository, latest_pull_request_run)
                _check_poll_deadline()

        eligible_active = any(
            run is not None and _run_active(run)
            for run in (latest_push_run, latest_pull_request_run)
        )
        if not eligible_active and not announced_wait:
            print(
                f"Waiting for a ruleset-eligible push or pull_request "
                f"{CI_WORKFLOW} run for {main_sha}; workflow_dispatch checks "
                "are not evaluated."
            )
            announced_wait = True

        _sleep_until_next_poll(sleep, poll_seconds, pacer_waited_before)


def _handoff_to_maintainer(number: int, pull: dict[str, Any]) -> None:
    url = pull.get("html_url")
    print(
        f"Pull request #{number} is ready for {TARGET_BASE_REF}, but automatic "
        "merging is disabled because GitHub's pull request merge API cannot "
        "require a destination base at write time. A maintainer must verify "
        f"the base and merge it manually using a merge commit: {url}"
    )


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
        return False, f"pull request #{number} changed state before handoff"
    if (mergeable_pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
        return False, f"pull request #{number} no longer targets {TARGET_BASE_REF}"

    if _get_ref(repository, "main") != main_sha:
        return False, "main advanced before required CI finished"

    while True:
        ready, reason, checked_identity = _wait_for_windows_check(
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
            return False, "main advanced before handoff"
        current_pull = _wait_for_mergeable_pr(
            repository,
            number,
            clock=clock,
            sleep=sleep,
            timeout_seconds=timeout_seconds,
            poll_seconds=poll_seconds,
        )
        if current_pull is None:
            return False, f"pull request #{number} changed state before handoff"
        if (current_pull.get("head") or {}).get("sha") != main_sha:
            return False, f"pull request #{number} head changed before handoff"
        if (current_pull.get("base") or {}).get("ref") != TARGET_BASE_REF:
            return (
                False,
                f"pull request #{number} no longer targets {TARGET_BASE_REF} "
                "before handoff",
            )
        if _ci_identity(current_pull) != checked_identity:
            print(
                f"Pull request #{number} base or test merge commit changed "
                "after CI passed; re-evaluating required checks."
            )
            continue
        break

    _handoff_to_maintainer(number, current_pull)
    return True, None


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

    pacer_token = _active_request_pacer.set(
        _RequestPacer(clock=clock, sleep=sleep)
    )
    try:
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
    finally:
        _active_request_pacer.reset(pacer_token)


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
