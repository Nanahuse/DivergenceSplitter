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
                        "--merge-sha",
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
                    "--merge-sha",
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
        self.scenario_builder = (
            REPOSITORY_ROOT / ".github/workflows/scenario-builder.yml"
        ).read_text(encoding="utf-8")
        self.classifier = (
            REPOSITORY_ROOT / ".github/actions/classify-scenario-only/action.yml"
        ).read_text(encoding="utf-8")

    def test_base_edits_run_as_pull_request_checks_without_a_dispatch_refresh(self):
        self.assertEqual(
            _event_types(self.ci, "pull_request"),
            ["opened", "synchronize", "reopened", "edited"],
        )
        self.assertFalse((REPOSITORY_ROOT / ".github/workflows/refresh-pr-base.yml").exists())
        self.assertIsNone(_scalar(_child_block(self.ci, "on", "workflow_dispatch"), "inputs"))
        self.assertNotIn("gh workflow run", self.ci)

        changes_job = _child_block(self.ci, "jobs", "changes")
        self.assertEqual(
            _scalar(changes_job, "if"),
            "github.event.action != 'edited' || github.event.changes.base != null",
        )

        windows_check_job = _child_block(self.ci, "jobs", "windows-check")
        self.assertIsNotNone(windows_check_job)
        self.assertIn("github.event.changes.base == null", _scalar(windows_check_job, "name"))
        self.assertIn("'Metadata-only PR edit'", _scalar(windows_check_job, "name"))
        self.assertIn("'Windows x64'", _scalar(windows_check_job, "name"))
        self.assertEqual(
            _scalar(windows_check_job, "if"),
            "always() && (github.event.action != 'edited' || github.event.changes.base != null)",
        )

    def test_title_and_body_edits_are_isolated_from_pr_concurrency(self):
        concurrency = _child_block(self.ci, "concurrency")
        group = _scalar(concurrency, "group")
        self.assertIn(
            "(github.event_name == 'pull_request' && (github.event.action != 'edited' || github.event.changes.base != null))",
            group,
        )
        self.assertIn("github.event.pull_request.number || github.run_id", group)
        self.assertEqual(
            _scalar(concurrency, "cancel-in-progress"),
            "${{ github.event_name == 'pull_request' && (github.event.action != 'edited' || github.event.changes.base != null) }}",
        )

    def test_windows_jobs_pin_and_verify_the_pr_merge_revision(self):
        jobs = (
            ("ci changes", _child_block(self.ci, "jobs", "changes")),
            ("ci windows", _child_block(self.ci, "jobs", "windows")),
            ("scenario builder", _child_block(self.scenario_builder, "jobs", "scenario-builder")),
        )
        for name, job in jobs:
            with self.subTest(job=name):
                self.assertIsNotNone(job)
                self.assertIn("ref: ${{ github.sha }}", job)
                self.assertIn("fetch-depth: 0", job)
                self.assertIn("if: github.event_name == 'pull_request'", job)
                self.assertIn(
                    "python tools/ci_routing.py verify-checkout",
                    job,
                )

        self.assertNotIn("inputs.base_sha", self.classifier)
        self.assertNotIn("inputs.head_sha", self.classifier)
        self.assertIn("BASE_SHA: ${{ github.event.pull_request.base.sha }}", self.classifier)
        self.assertIn("MERGE_SHA: ${{ github.sha }}", self.classifier)
        self.assertNotIn("github.event.pull_request.head.sha", self.classifier)
        self.assertIn('--merge-sha "$MERGE_SHA"', self.classifier)


class MergeRevisionTests(unittest.TestCase):
    def _git(self, repository, *arguments):
        result = subprocess.run(
            ["git", *arguments],
            cwd=repository,
            check=True,
            capture_output=True,
            text=True,
            encoding="utf-8",
        )
        return result.stdout.strip()

    def _write(self, repository, path, content):
        target = Path(repository) / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(content, encoding="utf-8")

    def _run_cli(self, repository, *arguments):
        script = Path(__file__).resolve().parents[1] / "ci_routing.py"
        return subprocess.run(
            [sys.executable, str(script), *arguments],
            cwd=repository,
            capture_output=True,
            text=True,
            encoding="utf-8",
        )

    def test_diverged_destination_base_builds_and_verifies_the_same_merge_revision(self):
        with tempfile.TemporaryDirectory() as temporary:
            repository = Path(temporary)
            self._git(repository, "init", "-q")
            self._git(repository, "config", "user.email", "ci@example.invalid")
            self._git(repository, "config", "user.name", "CI")
            self._git(repository, "config", "commit.gpgsign", "false")
            self._git(repository, "config", "core.autocrlf", "false")

            self._write(repository, "README.md", "root\n")
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "root")
            root = self._git(repository, "rev-parse", "HEAD")

            self._git(repository, "checkout", "-q", "-B", "destination", root)
            self._write(repository, "docs/base-only.md", "destination base\n")
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "destination base")
            base_sha = self._git(repository, "rev-parse", "HEAD")

            self._git(repository, "checkout", "-q", "-B", "feature", root)
            self._write(
                repository,
                "apps/scenario-builder/frontend/src/app.tsx",
                "pr head\n",
            )
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "pr head")
            head_sha = self._git(repository, "rev-parse", "HEAD")

            self.assertEqual(
                self._git(repository, "merge-base", base_sha, head_sha),
                root,
            )

            self._git(repository, "checkout", "-q", "-B", "destination", base_sha)
            self._git(repository, "merge", "-q", "--no-ff", "feature", "-m", "merge pull request")
            merge_sha = self._git(repository, "rev-parse", "HEAD")
            self.assertTrue((repository / "docs/base-only.md").exists())
            self.assertTrue(
                (repository / "apps/scenario-builder/frontend/src/app.tsx").exists()
            )

            verified = self._run_cli(
                repository,
                "verify-checkout",
                "--base-sha",
                base_sha,
                "--head-sha",
                head_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertEqual(verified.returncode, 0, verified.stderr)
            self.assertIn(f"merge revision {merge_sha}", verified.stdout)

            classified = self._run_cli(
                repository,
                "classify",
                "--event-name",
                "pull_request",
                "--base-sha",
                base_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertEqual(classified.returncode, 0, classified.stderr)
            outputs = dict(
                line.split("=", 1)
                for line in classified.stdout.splitlines()
                if "=" in line
            )
            self.assertEqual(
                outputs,
                {
                    "full_ci": "false",
                    "scenario_only": "true",
                    "standalone_ci": "false",
                },
            )

            # A workflow that checks out only the head branch builds the wrong
            # revision even though the classifier used the pull request SHAs.
            self._git(repository, "checkout", "-q", "--detach", head_sha)
            head_only = self._run_cli(
                repository,
                "verify-checkout",
                "--base-sha",
                base_sha,
                "--head-sha",
                head_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertNotEqual(head_only.returncode, 0)
            self.assertIn("does not match pull request merge revision", head_only.stderr)

            # If the destination moves again, the pinned merge revision is
            # rejected instead of being reported as verified against the new base.
            self._git(repository, "checkout", "-q", "-B", "destination", merge_sha)
            self._write(repository, "docs/base-followup.md", "new destination base\n")
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "destination advanced")
            advanced_base_sha = self._git(repository, "rev-parse", "HEAD")
            self._git(repository, "checkout", "-q", "--detach", merge_sha)
            stale_base = self._run_cli(
                repository,
                "verify-checkout",
                "--base-sha",
                advanced_base_sha,
                "--head-sha",
                head_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertNotEqual(stale_base.returncode, 0)
            self.assertIn("has pull request base parent", stale_base.stderr)
            self.assertIn(f"expected {advanced_base_sha}", stale_base.stderr)

            # Retargeting to an ancestor of the merge's original base parent
            # must not accept the stale merge tree and its old destination changes.
            ancestor_base = self._run_cli(
                repository,
                "verify-checkout",
                "--base-sha",
                root,
                "--head-sha",
                head_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertNotEqual(ancestor_base.returncode, 0)
            self.assertIn("has pull request base parent", ancestor_base.stderr)
            self.assertIn(f"expected {root}", ancestor_base.stderr)

    def test_classification_uses_merge_tree_paths_after_destination_rename(self):
        with tempfile.TemporaryDirectory() as temporary:
            repository = Path(temporary)
            self._git(repository, "init", "-q")
            self._git(repository, "config", "user.email", "ci@example.invalid")
            self._git(repository, "config", "user.name", "CI")
            self._git(repository, "config", "commit.gpgsign", "false")
            self._git(repository, "config", "core.autocrlf", "false")

            self._write(
                repository,
                "tests/scenario-editor/moved_tests.cpp",
                "original\n",
            )
            self._write(
                repository,
                "tests/core/existing_tests.cpp",
                "existing core test\n",
            )
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "root")
            root = self._git(repository, "rev-parse", "HEAD")

            self._git(repository, "checkout", "-q", "-B", "destination", root)
            self._git(
                repository,
                "mv",
                "tests/scenario-editor/moved_tests.cpp",
                "tests/core/moved_tests.cpp",
            )
            self._git(repository, "commit", "-q", "-m", "destination renames test")
            base_sha = self._git(repository, "rev-parse", "HEAD")

            self._git(repository, "checkout", "-q", "-B", "feature", root)
            self._write(
                repository,
                "tests/scenario-editor/moved_tests.cpp",
                "pull request edit\n",
            )
            self._git(repository, "add", "--all")
            self._git(repository, "commit", "-q", "-m", "pull request edits test")
            head_sha = self._git(repository, "rev-parse", "HEAD")

            self._git(repository, "checkout", "-q", "destination")
            self._git(
                repository,
                "merge",
                "-q",
                "--no-ff",
                "feature",
                "-m",
                "merge pull request",
            )
            merge_sha = self._git(repository, "rev-parse", "HEAD")
            self.assertFalse(
                (repository / "tests/scenario-editor/moved_tests.cpp").exists()
            )
            self.assertEqual(
                (repository / "tests/core/moved_tests.cpp").read_text(encoding="utf-8"),
                "pull request edit\n",
            )

            verified = self._run_cli(
                repository,
                "verify-checkout",
                "--base-sha",
                base_sha,
                "--head-sha",
                head_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertEqual(verified.returncode, 0, verified.stderr)

            classified = self._run_cli(
                repository,
                "classify",
                "--event-name",
                "pull_request",
                "--base-sha",
                base_sha,
                "--merge-sha",
                merge_sha,
            )
            self.assertEqual(classified.returncode, 0, classified.stderr)
            self.assertIn(
                "Changed files:\n  tests/core/moved_tests.cpp",
                classified.stdout,
            )
            outputs = dict(
                line.split("=", 1)
                for line in classified.stdout.splitlines()
                if "=" in line
            )
            self.assertEqual(
                outputs,
                {
                    "full_ci": "true",
                    "scenario_only": "false",
                    "standalone_ci": "false",
                },
            )


if __name__ == "__main__":
    unittest.main()
