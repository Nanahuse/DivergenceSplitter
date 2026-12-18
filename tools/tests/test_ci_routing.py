"""Test pull request routing and the required Windows CI result check."""

import sys
import subprocess
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ci_routing


REPOSITORY_ROOT = Path(__file__).resolve().parents[2]


def _indent(line):
    return len(line) - len(line.lstrip(" "))


def _child_block(text, *path):
    lines = text.splitlines()
    parent_indent = -1
    for key in path:
        found = None
        for index, line in enumerate(lines):
            if line.strip() == f"{key}:" and _indent(line) > parent_indent:
                found = (index, _indent(line))
                break
        if found is None:
            return None

        index, key_indent = found
        block = []
        for line in lines[index + 1 :]:
            if line.strip() and _indent(line) <= key_indent:
                break
            block.append(line)
        lines = block
        parent_indent = key_indent
    return "\n".join(lines)


def _scalar(block, key):
    for line in block.splitlines():
        if line.strip().startswith(f"{key}:"):
            return line.split(":", 1)[1].strip()
    return None


def _event_types(text, event):
    block = _child_block(text, "on", event)
    if block is None:
        return None
    types = _scalar(block, "types")
    if types is None:
        return []
    return [value.strip() for value in types.strip("[]").split(",") if value.strip()]


class ClassificationTests(unittest.TestCase):
    def assert_routes(self, paths, *, full_ci, scenario_only, standalone_ci, event_name="pull_request"):
        classification = ci_routing.classify_changes(paths, event_name)
        self.assertEqual(
            classification,
            ci_routing.ChangeClassification(
                full_ci=full_ci,
                scenario_only=scenario_only,
                standalone_ci=standalone_ci,
            ),
        )

    def test_scenario_builder_frontend_and_editor_sources_use_the_dedicated_route(self):
        for paths in (
            ["apps/scenario-builder/frontend/src/app.tsx"],
            ["libs/scenario-editor/src/editor.cpp"],
            ["tests/scenario-editor/scenario_editor_state_tests.cpp"],
        ):
            with self.subTest(paths=paths):
                self.assert_routes(
                    paths,
                    full_ci=False,
                    scenario_only=True,
                    standalone_ci=False,
                )

    def test_editor_core_and_test_cmake_inputs_force_full_ci(self):
        for path, standalone_ci in (
            ("libs/scenario-editor/CMakeLists.txt", True),
            ("libs/scenario-editor/native/CMakeLists.txt", False),
            ("libs/scenario-editor/native/editor.cmake", False),
            ("libs/scenario-editor/native/editor.vcxproj", False),
            ("libs/core/CMakeLists.txt", True),
            ("tests/CMakeLists.txt", True),
        ):
            with self.subTest(path=path):
                self.assert_routes(
                    [path],
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=standalone_ci,
                )

    def test_linked_library_source_changes_require_standalone_verification(self):
        for paths in (
            ["libs/core/src/scenario_v2.cpp"],
            ["libs/core/include/divergencesplitter/scenario/v2.hpp"],
            ["libs/scenario-editor/src/workspace.cpp", "README.md"],
        ):
            with self.subTest(paths=paths):
                self.assert_routes(
                    paths,
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=True,
                )

    def test_standalone_installer_inputs_require_both_verification_paths(self):
        for path in (
            "apps/scenario-builder/CMakeLists.txt",
            "cmake/Packaging.cmake",
            "CMakePresets.json",
            "tools/verify_windows_zip.py",
            "licenses/NDI.md",
            "apps/scenario-builder/frontend/package.json",
            "apps/scenario-builder/frontend/package-lock.json",
            "apps/scenario-builder/frontend/tsconfig.json",
            "apps/scenario-builder/frontend/vite.config.ts",
        ):
            with self.subTest(path=path):
                self.assert_routes(
                    [path],
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=True,
                )

    def test_native_runtime_changes_require_standalone_verification(self):
        for paths in (
            ["apps/scenario-builder/native/main.cpp"],
            ["apps/scenario-builder/native/webview_host.cpp", "apps/scenario-builder/frontend/src/app.tsx"],
            ["apps/scenario-builder/resources/app.rc", "apps/scenario-builder/frontend/src/app.tsx"],
        ):
            with self.subTest(paths=paths):
                self.assert_routes(
                    paths,
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=True,
                )

    def test_frontend_html_entry_point_requires_both_verification_paths(self):
        for paths in (
            ["apps/scenario-builder/frontend/index.html"],
            ["apps/scenario-builder/frontend/index.html", "README.md"],
        ):
            with self.subTest(paths=paths):
                self.assert_routes(
                    paths,
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=True,
                )

    def test_workflow_and_shared_build_definition_changes_require_standalone_ci(self):
        for path in (
            ".github/actions/setup-windows-build/action.yml",
            ".github/actions/windows-build/action.yml",
        ):
            with self.subTest(path=path):
                self.assert_routes(
                    [path],
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=True,
                )

        self.assert_routes(
            [".github/workflows/scenario-builder.yml"],
            full_ci=False,
            scenario_only=True,
            standalone_ci=True,
        )

        self.assert_routes(
            [".github/workflows/ci.yml"],
            full_ci=True,
            scenario_only=False,
            standalone_ci=True,
        )

    def test_mixed_workflow_change_also_runs_standalone_builder(self):
        self.assert_routes(
            [
                ".github/workflows/scenario-builder.yml",
                "libs/core/src/scenario.cpp",
            ],
            full_ci=True,
            scenario_only=False,
            standalone_ci=True,
        )

    def test_mixed_scenario_and_shared_changes_use_full_ci(self):
        self.assert_routes(
            [
                "apps/scenario-builder/frontend/src/app.tsx",
                "libs/core/src/scenario.cpp",
                "cmake/Packaging.cmake",
            ],
            full_ci=True,
            scenario_only=False,
            standalone_ci=True,
        )

    def test_missing_or_non_pull_request_changes_use_full_ci(self):
        for paths, event_name in (([], "pull_request"), ([], "push"), (["apps/scenario-builder/frontend/src/app.tsx"], "workflow_dispatch")):
            with self.subTest(paths=paths, event_name=event_name):
                self.assert_routes(
                    paths,
                    full_ci=True,
                    scenario_only=False,
                    standalone_ci=False,
                    event_name=event_name,
                )

    def test_cli_classifies_real_git_changes_including_nested_cmake(self):
        script = Path(__file__).resolve().parents[1] / "ci_routing.py"
        cases = (
            ("apps/scenario-builder/CMakeLists.txt", "true", "false", "true"),
            ("cmake/Packaging.cmake", "true", "false", "true"),
            ("libs/scenario-editor/CMakeLists.txt", "true", "false", "true"),
            ("libs/core/CMakeLists.txt", "true", "false", "true"),
            ("libs/core/src/scenario_v2.cpp", "true", "false", "true"),
            ("libs/scenario-editor/src/workspace.cpp", "false", "true", "false"),
            ("tests/CMakeLists.txt", "true", "false", "true"),
            ("libs/scenario-editor/native/CMakeLists.txt", "true", "false", "false"),
            ("apps/scenario-builder/native/main.cpp", "true", "false", "true"),
            ("apps/scenario-builder/frontend/index.html", "true", "false", "true"),
            ("apps/scenario-builder/frontend/src/app.tsx", "false", "true", "false"),
            ("apps/scenario-builder/frontend/package.json", "true", "false", "true"),
            ("apps/scenario-builder/frontend/package-lock.json", "true", "false", "true"),
            ("apps/scenario-builder/frontend/tsconfig.json", "true", "false", "true"),
            ("apps/scenario-builder/frontend/vite.config.ts", "true", "false", "true"),
            (".github/workflows/ci.yml", "true", "false", "true"),
            (".github/workflows/scenario-builder.yml", "false", "true", "true"),
            (".github/actions/setup-windows-build/action.yml", "true", "false", "true"),
            (".github/actions/windows-build/action.yml", "true", "false", "true"),
        )
        with tempfile.TemporaryDirectory() as temporary:
            repository = Path(temporary)
            subprocess.run(["git", "init", "-q"], cwd=repository, check=True)
            subprocess.run(["git", "config", "user.email", "ci@example.invalid"], cwd=repository, check=True)
            subprocess.run(["git", "config", "user.name", "CI"], cwd=repository, check=True)
            subprocess.run(["git", "config", "commit.gpgsign", "false"], cwd=repository, check=True)
            subprocess.run(["git", "commit", "-q", "--allow-empty", "-m", "base"], cwd=repository, check=True)

            for path, full_ci, scenario_only, standalone_ci in cases:
                changed = repository / path
                changed.parent.mkdir(parents=True, exist_ok=True)
                changed.write_text("changed\n", encoding="utf-8")
                subprocess.run(["git", "add", "--", path], cwd=repository, check=True)
                subprocess.run(["git", "commit", "-q", "-m", path], cwd=repository, check=True)
                result = subprocess.run(
                    [
                        sys.executable,
                        str(script),
                        "classify",
                        "--event-name",
                        "pull_request",
                        "--base-sha",
                        "HEAD~1",
                        "--head-sha",
                        "HEAD",
                    ],
                    cwd=repository,
                    check=True,
                    capture_output=True,
                    text=True,
                    encoding="utf-8",
                )
                outputs = dict(
                    line.split("=", 1)
                    for line in result.stdout.splitlines()
                    if "=" in line
                )
                with self.subTest(path=path):
                    self.assertEqual(
                        outputs,
                        {
                            "full_ci": full_ci,
                            "scenario_only": scenario_only,
                            "standalone_ci": standalone_ci,
                        },
                    )

    def test_cli_classifies_mixed_editor_source_with_other_paths(self):
        script = Path(__file__).resolve().parents[1] / "ci_routing.py"
        with tempfile.TemporaryDirectory() as temporary:
            repository = Path(temporary)
            subprocess.run(["git", "init", "-q"], cwd=repository, check=True)
            subprocess.run(["git", "config", "user.email", "ci@example.invalid"], cwd=repository, check=True)
            subprocess.run(["git", "config", "user.name", "CI"], cwd=repository, check=True)
            subprocess.run(["git", "config", "commit.gpgsign", "false"], cwd=repository, check=True)
            subprocess.run(["git", "commit", "-q", "--allow-empty", "-m", "base"], cwd=repository, check=True)

            for path in ("libs/scenario-editor/src/workspace.cpp", "README.md"):
                changed = repository / path
                changed.parent.mkdir(parents=True, exist_ok=True)
                changed.write_text("changed\n", encoding="utf-8")
            subprocess.run(["git", "add", "--all"], cwd=repository, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "mixed editor source"], cwd=repository, check=True)

            result = subprocess.run(
                [
                    sys.executable,
                    str(script),
                    "classify",
                    "--event-name",
                    "pull_request",
                    "--base-sha",
                    "HEAD~1",
                    "--head-sha",
                    "HEAD",
                ],
                cwd=repository,
                check=True,
                capture_output=True,
                text=True,
                encoding="utf-8",
            )
            outputs = dict(
                line.split("=", 1)
                for line in result.stdout.splitlines()
                if "=" in line
            )
            self.assertEqual(
                outputs,
                {
                    "full_ci": "true",
                    "scenario_only": "false",
                    "standalone_ci": "true",
                },
            )


class WindowsCheckTests(unittest.TestCase):
    def check(self, **overrides):
        values = {
            "changes_result": "success",
            "full_ci": "true",
            "scenario_only": "false",
            "standalone_ci": "false",
            "windows_result": "success",
            "scenario_result": "skipped",
        }
        values.update(overrides)
        return ci_routing.windows_check_error(**values)

    def test_full_ci_success(self):
        self.assertIsNone(self.check())

    def test_full_ci_and_standalone_success(self):
        self.assertIsNone(
            self.check(standalone_ci="true", scenario_result="success")
        )

    def test_scenario_only_success(self):
        self.assertIsNone(
            self.check(
                full_ci="false",
                scenario_only="true",
                standalone_ci="false",
                windows_result="skipped",
                scenario_result="success",
            )
        )

    def test_full_ci_failure_is_reported(self):
        self.assertIn("full Windows build", self.check(windows_result="failure"))

    def test_standalone_failure_is_reported_when_full_ci_also_runs(self):
        self.assertIn(
            "standalone Scenario Builder",
            self.check(standalone_ci="true", scenario_result="failure"),
        )

    def test_skipped_standalone_job_fails_when_full_ci_also_runs(self):
        self.assertIn(
            "standalone Scenario Builder",
            self.check(standalone_ci="true"),
        )

    def test_scenario_only_failure_is_reported(self):
        self.assertIn(
            "Scenario Builder Windows build",
            self.check(
                full_ci="false",
                scenario_only="true",
                windows_result="skipped",
                scenario_result="cancelled",
            ),
        )

    def test_missing_classification_or_cancelled_classifier_fails(self):
        for changes_result in ("failure", "cancelled", ""):
            with self.subTest(changes_result=changes_result):
                self.assertIsNotNone(self.check(changes_result=changes_result))
        self.assertIsNotNone(
            self.check(
                full_ci="false",
                scenario_only="false",
                windows_result="skipped",
            )
        )


class WorkflowEventTests(unittest.TestCase):
    def setUp(self):
        self.ci = (REPOSITORY_ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        self.refresh = (REPOSITORY_ROOT / ".github/workflows/refresh-pr-base.yml").read_text(encoding="utf-8")
        self.classifier = (
            REPOSITORY_ROOT / ".github/actions/classify-scenario-only/action.yml"
        ).read_text(encoding="utf-8")

    def test_title_and_body_edits_are_inert_to_ci_concurrency_and_required_check(self):
        self.assertEqual(
            _event_types(self.ci, "pull_request"),
            ["opened", "synchronize", "reopened"],
        )
        self.assertEqual(_event_types(self.refresh, "pull_request_target"), ["edited"])

        refresh_job = _child_block(self.refresh, "jobs", "refresh")
        self.assertIsNotNone(refresh_job)
        self.assertEqual(_scalar(refresh_job, "if"), "github.event.changes.base != null")
        self.assertNotEqual(_scalar(refresh_job, "name"), "Windows x64")

        windows_check_job = _child_block(self.ci, "jobs", "windows-check")
        self.assertIsNotNone(windows_check_job)
        self.assertEqual(_scalar(windows_check_job, "name"), "Windows x64")
        self.assertEqual(_scalar(windows_check_job, "if"), "always()")

        refresh_concurrency = _child_block(self.refresh, "concurrency")
        self.assertIn(
            "github.event.changes.base != null && 'base' || github.run_id",
            _scalar(refresh_concurrency, "group"),
        )
        self.assertEqual(
            _scalar(refresh_concurrency, "cancel-in-progress"),
            "${{ github.event.changes.base != null }}",
        )

    def test_base_edit_dispatches_fresh_ci_with_pull_request_context(self):
        refresh_job = _child_block(self.refresh, "jobs", "refresh")
        self.assertEqual(_scalar(refresh_job, "if"), "github.event.changes.base != null")
        self.assertIn("gh workflow run ci.yml", self.refresh)
        self.assertIn('--ref "$HEAD_REF"', self.refresh)
        self.assertIn('-f pull_request_number="$PR_NUMBER"', self.refresh)
        self.assertIn('-f base_sha="$BASE_SHA"', self.refresh)
        self.assertIn('-f head_sha="$HEAD_SHA"', self.refresh)

        dispatch_inputs = _child_block(self.ci, "on", "workflow_dispatch", "inputs")
        for name in ("pull_request_number", "base_sha", "head_sha"):
            self.assertIsNotNone(_child_block(dispatch_inputs, name))
        self.assertIn("base_sha: ${{ github.event.inputs.base_sha }}", self.ci)
        self.assertIn("head_sha: ${{ github.event.inputs.head_sha }}", self.ci)

        ci_concurrency = _child_block(self.ci, "concurrency")
        self.assertIn("github.event.inputs.pull_request_number", _scalar(ci_concurrency, "group"))
        self.assertIn("github.event.inputs.pull_request_number != ''", _scalar(ci_concurrency, "cancel-in-progress"))

        self.assertIn("inputs.base_sha", self.classifier)
        self.assertIn("inputs.head_sha", self.classifier)
        self.assertIn("github.event.pull_request.base.sha || inputs.base_sha", self.classifier)
        self.assertIn("github.event.pull_request.head.sha || inputs.head_sha", self.classifier)
        self.assertIn("&& 'pull_request' || github.event_name", self.classifier)


if __name__ == "__main__":
    unittest.main()
