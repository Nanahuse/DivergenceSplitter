"""Route Windows CI work from pull request changes and validate its result."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Iterable, Sequence


_SCENARIO_ONLY_PATTERNS = tuple(
    re.compile(pattern)
    for pattern in (
        r"^\.github/workflows/scenario-builder\.yml$",
        r"^apps/scenario-builder/frontend/.+",
        r"^apps/scenario-builder/DISTRIBUTION-NOTICE\.txt$",
        r"^libs/scenario-editor/.+",
        r"^tests/scenario-editor/.+",
        r"^tests/core/scenario_v2_tests\.cpp$",
        r"^examples/scenario-v2\.yaml$",
        r"^docs/scenario-builder\.md$",
    )
)

_BUILD_INPUT_FILES = {
    "CMakeLists.txt",
    "CMakePresets.json",
    "vcpkg.json",
    "vcpkg-configuration.json",
}
_BUILD_INPUT_SUFFIXES = (
    ".cmake",
    ".cmake.in",
    ".props",
    ".targets",
    ".sln",
    ".vcxproj",
    ".vcxproj.filters",
)

_STANDALONE_INSTALL_FILES = {
    "CMakeLists.txt",
    "CMakePresets.json",
    "vcpkg.json",
    "LICENSE",
    "apps/scenario-builder/CMakeLists.txt",
    "apps/scenario-builder/DISTRIBUTION-NOTICE.txt",
    "tools/collect_licenses.py",
    "tools/ndi-sdk-lock.json",
    "tools/third-party-license-lock.json",
    "tools/verify_windows_zip.py",
}
_STANDALONE_INSTALL_PREFIXES = ("cmake/", "licenses/")
_STANDALONE_RUNTIME_PREFIXES = (
    "apps/scenario-builder/native/",
    "apps/scenario-builder/resources/",
)

# Scenario Builder links scenario_editor, which links core. Source or resource
# changes in either library can alter the standalone executable's DLL imports,
# so they must exercise the standalone packaging and startup check in addition
# to the combined Windows build. Scenario Builder-only changes to the editor
# already take the standalone route through ``scenario_only``.
_STANDALONE_LINKED_LIBRARY_PREFIXES = ("libs/core/",)
_SCENARIO_EDITOR_LIBRARY_PREFIX = "libs/scenario-editor/"

# The HTML entry point, npm manifest, lockfile, Vite bundle configuration, and
# TypeScript build configuration control the frontend installed into both ZIPs.
# The manifest and lockfile also feed the generated license notices, so changes
# to any of these shared build inputs must exercise the combined Windows build
# and the standalone ZIP verification rather than the Scenario Builder-only
# route.
_SCENARIO_BUILDER_FRONTEND_DEPENDENCY_FILES = {
    "apps/scenario-builder/frontend/index.html",
    "apps/scenario-builder/frontend/package.json",
    "apps/scenario-builder/frontend/package-lock.json",
    "apps/scenario-builder/frontend/tsconfig.json",
    "apps/scenario-builder/frontend/vite.config.ts",
}

# The standalone Scenario Builder build reuses its own workflow and the shared
# Windows build actions, and it names the test targets it builds explicitly.
# The main CI workflow owns the job condition and the reusable workflow
# invocation, so changing it must exercise that standalone route too. Changes
# to those definitions, or to the CMake files for libraries linked into the
# builder, must exercise the builder preset even when another changed path also
# schedules the full CI build.
_STANDALONE_BUILD_DEFINITION_FILES = {
    ".github/workflows/ci.yml",
    ".github/workflows/scenario-builder.yml",
    ".github/actions/setup-windows-build/action.yml",
    ".github/actions/windows-build/action.yml",
    "libs/core/CMakeLists.txt",
    "libs/scenario-editor/CMakeLists.txt",
    "tests/CMakeLists.txt",
}


@dataclass(frozen=True)
class ChangeClassification:
    full_ci: bool
    scenario_only: bool
    standalone_ci: bool

    def output_pairs(self) -> tuple[tuple[str, str], ...]:
        return (
            ("full_ci", _boolean(self.full_ci)),
            ("scenario_only", _boolean(self.scenario_only)),
            ("standalone_ci", _boolean(self.standalone_ci)),
        )


def _boolean(value: bool) -> str:
    return "true" if value else "false"


def normalize_path(path: str) -> str:
    path = path.strip().replace("\\", "/")
    while path.startswith("./"):
        path = path[2:]
    return path


def is_build_input(path: str) -> bool:
    path = normalize_path(path)
    name = PurePosixPath(path).name
    return name in _BUILD_INPUT_FILES or name.endswith(_BUILD_INPUT_SUFFIXES)


def is_scenario_only_path(path: str) -> bool:
    path = normalize_path(path)
    if not path or is_build_input(path) or path in _SCENARIO_BUILDER_FRONTEND_DEPENDENCY_FILES:
        return False
    return any(pattern.fullmatch(path) for pattern in _SCENARIO_ONLY_PATTERNS)


def is_scenario_editor_source(path: str) -> bool:
    path = normalize_path(path)
    return path.startswith(_SCENARIO_EDITOR_LIBRARY_PREFIX) and not is_build_input(path)


def requires_standalone_verification(path: str) -> bool:
    path = normalize_path(path)
    if path in _SCENARIO_BUILDER_FRONTEND_DEPENDENCY_FILES:
        return True
    if path in _STANDALONE_BUILD_DEFINITION_FILES:
        return True
    if path in _STANDALONE_INSTALL_FILES:
        return True
    if path.startswith(_STANDALONE_INSTALL_PREFIXES):
        return True
    if path.startswith(_STANDALONE_RUNTIME_PREFIXES):
        return True
    if path.startswith(_STANDALONE_LINKED_LIBRARY_PREFIXES):
        return True
    return path.startswith("apps/scenario-builder/") and PurePosixPath(path).name == "CMakeLists.txt"


def classify_changes(paths: Iterable[str], event_name: str) -> ChangeClassification:
    changed = tuple(normalize_path(path) for path in paths if normalize_path(path))
    if event_name != "pull_request" or not changed:
        return ChangeClassification(full_ci=True, scenario_only=False, standalone_ci=False)

    scenario_only = all(is_scenario_only_path(path) for path in changed)
    standalone_ci = any(requires_standalone_verification(path) for path in changed)
    if not scenario_only and any(is_scenario_editor_source(path) for path in changed):
        standalone_ci = True
    return ChangeClassification(
        full_ci=not scenario_only,
        scenario_only=scenario_only,
        standalone_ci=standalone_ci,
    )


def changed_paths(base_sha: str, merge_sha: str) -> list[str]:
    result = subprocess.run(
        [
            "git",
            "-c",
            "core.quotePath=false",
            "diff",
            "--name-only",
            "--no-renames",
            base_sha,
            merge_sha,
        ],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    return [line for line in result.stdout.splitlines() if line]


def verify_merge_checkout(base_sha: str, head_sha: str, merge_sha: str) -> None:
    if not base_sha or not head_sha or not merge_sha:
        raise RuntimeError("Verifying a pull request merge requires base, head, and merge SHAs")

    result = subprocess.run(
        ["git", "rev-parse", "--verify", "HEAD"],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    actual = result.stdout.strip()
    if actual != merge_sha:
        raise RuntimeError(
            f"Checked-out revision {actual} does not match pull request merge revision {merge_sha}."
        )

    result = subprocess.run(
        ["git", "rev-list", "--parents", "-n", "1", actual],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    fields = result.stdout.split()
    if len(fields) != 3:
        raise RuntimeError(
            f"Checked-out merge revision {actual} must have exactly two parents: base and head."
        )
    actual_base, actual_head = fields[1], fields[2]
    if actual_base != base_sha:
        raise RuntimeError(
            f"Checked-out merge revision {actual} has pull request base parent {actual_base}, expected {base_sha}."
        )
    if actual_head != head_sha:
        raise RuntimeError(
            f"Checked-out merge revision {actual} has pull request head parent {actual_head}, expected {head_sha}."
        )

    print(
        f"Verified pull request merge revision {actual} has base parent {base_sha} and head parent {head_sha}."
    )


def windows_check_error(
    *,
    changes_result: str,
    full_ci: str,
    scenario_only: str,
    standalone_ci: str,
    windows_result: str,
    scenario_result: str,
) -> str | None:
    if changes_result != "success":
        return "Change classification failed."
    if full_ci not in {"true", "false"} or scenario_only not in {"true", "false"} or standalone_ci not in {"true", "false"}:
        return "Change classification did not return a valid decision."

    if full_ci == "true":
        if scenario_only == "true":
            return "Change classification requested both full and Scenario Builder-only CI."
        if windows_result != "success":
            return f"The full Windows build did not succeed: {windows_result or 'missing'}"
        if standalone_ci == "true" and scenario_result != "success":
            return f"The standalone Scenario Builder verification did not succeed: {scenario_result or 'missing'}"
        return None

    if scenario_only == "true":
        if scenario_result != "success":
            return f"The Scenario Builder Windows build did not succeed: {scenario_result or 'missing'}"
        return None

    return "Change classification did not return a valid decision."


def _write_output(path: Path, pairs: Sequence[tuple[str, str]]) -> None:
    with path.open("a", encoding="utf-8") as output:
        for name, value in pairs:
            output.write(f"{name}={value}\n")


def _classify_command(args: argparse.Namespace) -> int:
    if args.event_name != "pull_request":
        paths: list[str] = []
    elif not args.base_sha or not args.merge_sha:
        raise RuntimeError("Pull request classification requires base and merge SHAs")
    else:
        paths = changed_paths(args.base_sha, args.merge_sha)

    classification = classify_changes(paths, args.event_name)
    if paths:
        print("Changed files:")
        for path in paths:
            print(f"  {path}")
    for name, value in classification.output_pairs():
        print(f"{name}={value}")
    if args.github_output:
        _write_output(Path(args.github_output), classification.output_pairs())
    return 0


def _check_windows_command(args: argparse.Namespace) -> int:
    error = windows_check_error(
        changes_result=args.changes_result,
        full_ci=args.full_ci,
        scenario_only=args.scenario_only,
        standalone_ci=args.standalone_ci,
        windows_result=args.windows_result,
        scenario_result=args.scenario_result,
    )
    if error:
        print(error, file=sys.stderr)
        return 1
    if args.full_ci == "true":
        print("Full Windows CI requirement verified.")
        if args.standalone_ci == "true":
            print("Standalone Scenario Builder verification also passed.")
    else:
        print("Scenario Builder-only change: verified by the Scenario Builder Windows job.")
    return 0


def _verify_checkout_command(args: argparse.Namespace) -> int:
    verify_merge_checkout(args.base_sha, args.head_sha, args.merge_sha)
    return 0


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    subparsers = parser.add_subparsers(dest="command", required=True)

    classify_parser = subparsers.add_parser("classify", help="classify changed paths")
    classify_parser.add_argument("--event-name", default="")
    classify_parser.add_argument("--base-sha", default="")
    classify_parser.add_argument("--merge-sha", default="")
    classify_parser.add_argument("--github-output", type=Path)
    classify_parser.set_defaults(handle=_classify_command)

    check_parser = subparsers.add_parser("check-windows", help="validate required Windows jobs")
    check_parser.add_argument("--changes-result", default="")
    check_parser.add_argument("--full-ci", default="")
    check_parser.add_argument("--scenario-only", default="")
    check_parser.add_argument("--standalone-ci", default="")
    check_parser.add_argument("--windows-result", default="")
    check_parser.add_argument("--scenario-result", default="")
    check_parser.set_defaults(handle=_check_windows_command)

    verify_parser = subparsers.add_parser("verify-checkout", help="verify the checked-out PR merge revision")
    verify_parser.add_argument("--base-sha", required=True)
    verify_parser.add_argument("--head-sha", required=True)
    verify_parser.add_argument("--merge-sha", required=True)
    verify_parser.set_defaults(handle=_verify_checkout_command)

    args = parser.parse_args(argv)
    try:
        return args.handle(args)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        print(str(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
