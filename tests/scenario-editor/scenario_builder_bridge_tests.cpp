#include <gtest/gtest.h>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <aclapi.h>
#include <windows.h>
#endif

#include <opencv2/imgcodecs.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "divergencesplitter/scenario/editor/document.hpp"
#include "divergencesplitter/text.hpp"
#include "scenario_builder_application.hpp"
#include "scenario_builder_bridge.hpp"
#include "scenario_builder_error.hpp"
#include "scenario_builder_platform.hpp"
#include "test_filesystem.hpp"

namespace {

using divergencesplitter::scenario_builder::DiscardChangesDecision;
using divergencesplitter::scenario_builder::error_message;
using divergencesplitter::scenario_builder::prepare_response;
using divergencesplitter::scenario_builder::ScenarioBuilderApplication;
using divergencesplitter::scenario_builder::ScenarioBuilderBridge;
using divergencesplitter::scenario_builder::ScenarioBuilderBridgeResult;
using divergencesplitter::scenario_builder::ScenarioBuilderPlatform;
using divergencesplitter::scenario_editor::new_editor_session;
using divergencesplitter::scenario_editor::path_to_utf8;
using divergencesplitter::scenario_editor::save_editor_session;
using divergencesplitter::test::TemporaryDirectory;
using nlohmann::json;

constexpr std::string_view image_prefix = "data:image/png;base64,";

void write_image(const std::filesystem::path& path) {
    cv::Mat image(8, 8, CV_8UC3);
    for (int row = 0; row < image.rows; ++row) {
        for (int column = 0; column < image.cols; ++column) {
            image.at<cv::Vec3b>(row, column) = cv::Vec3b{
                static_cast<unsigned char>(row * 20),
                static_cast<unsigned char>(column * 20),
                static_cast<unsigned char>((row + column) * 10),
            };
        }
    }
    std::vector<unsigned char> encoded;
    ASSERT_TRUE(cv::imencode(".png", image, encoded));
    std::ofstream stream{path, std::ios::binary};
    ASSERT_TRUE(stream.good());
    stream.write(
        reinterpret_cast<const char*>(encoded.data()),
        static_cast<std::streamsize>(encoded.size())
    );
    ASSERT_TRUE(stream.good());
}

void write_scenario(const std::filesystem::path& path) {
    auto session = new_editor_session();
    save_editor_session(session, path);
}

void write_image_scenario(const std::filesystem::path& path) {
    std::ofstream stream{path, std::ios::binary};
    ASSERT_TRUE(stream.good());
    stream << "schema_version: 2\n"
              "start_condition:\n"
              "  type: detected\n"
              "  minimum_score: 0.9\n"
              "  detector:\n"
              "    type: template_match\n"
              "    reference: reference.png\n"
              "splits: []\n";
    ASSERT_TRUE(stream.good());
}

std::filesystem::path canonical_path(const std::filesystem::path& path) {
    return std::filesystem::weakly_canonical(path);
}

class FakePlatform final : public ScenarioBuilderPlatform {
public:
    std::filesystem::path open_path;
    std::filesystem::path save_path;
    std::filesystem::path image_path;
    std::filesystem::path workspace_path;
    std::filesystem::path last_save_current;
    DiscardChangesDecision decision{DiscardChangesDecision::discard};
    int open_calls{0};
    int save_calls{0};
    int image_calls{0};
    int workspace_calls{0};
    int confirm_calls{0};
    bool throw_on_workspace_pick{false};
    std::vector<std::string> warnings;
    std::vector<std::string> errors;

    std::filesystem::path pick_open_scenario(
        const std::filesystem::path&
    ) override {
        ++open_calls;
        return open_path;
    }

    std::filesystem::path pick_save_scenario(
        const std::filesystem::path& current,
        const std::filesystem::path&
    ) override {
        ++save_calls;
        last_save_current = current;
        return save_path;
    }

    std::filesystem::path pick_image(const std::filesystem::path&) override {
        ++image_calls;
        return image_path;
    }

    std::filesystem::path pick_workspace() override {
        ++workspace_calls;
        if (throw_on_workspace_pick) {
            throw std::runtime_error("could not configure the workspace folder picker");
        }
        return workspace_path;
    }

    DiscardChangesDecision confirm_discard_changes() override {
        ++confirm_calls;
        return decision;
    }

    void show_warning(std::string_view message) override {
        warnings.emplace_back(message);
    }

    void show_error(std::string_view message) override {
        errors.emplace_back(message);
    }
};

class Harness {
public:
    explicit Harness(std::filesystem::path initial = {}, bool smoke = false)
        : application(std::move(initial), smoke, platform), bridge(application) {
        EXPECT_TRUE(application.initialize());
    }

    ScenarioBuilderBridgeResult send(const json& message) {
        return bridge.handle_message(message.dump());
    }

    ScenarioBuilderBridgeResult send_raw(std::string_view text) {
        return bridge.handle_message(text);
    }

    FakePlatform platform;
    ScenarioBuilderApplication application;
    ScenarioBuilderBridge bridge;
};

#ifdef _WIN32
class DirectoryListingDenial {
public:
    explicit DirectoryListingDenial(const std::filesystem::path& path) : path_(path) {
        std::wstring mutable_path = path_.wstring();
        if (GetNamedSecurityInfoW(
                mutable_path.data(),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                nullptr,
                nullptr,
                &old_dacl_,
                nullptr,
                &descriptor_
            ) != ERROR_SUCCESS) {
            error_ = windows_error("could not read directory permissions");
            return;
        }

        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
            error_ = windows_error("could not open the current process token");
            return;
        }
        DWORD buffer_size = 0;
        (void)GetTokenInformation(token, TokenUser, nullptr, 0, &buffer_size);
        std::vector<unsigned char> buffer(buffer_size);
        if (buffer.empty() || !GetTokenInformation(
                token,
                TokenUser,
                buffer.data(),
                buffer_size,
                &buffer_size
            )) {
            const DWORD error = GetLastError();
            CloseHandle(token);
            error_ = windows_error("could not read the current process user", error);
            return;
        }
        CloseHandle(token);

        const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
        EXPLICIT_ACCESSW access{};
        access.grfAccessPermissions = FILE_LIST_DIRECTORY;
        access.grfAccessMode = DENY_ACCESS;
        access.grfInheritance = NO_INHERITANCE;
        access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        access.Trustee.TrusteeType = TRUSTEE_IS_USER;
        access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(user->User.Sid);
        if (SetEntriesInAclW(1, &access, old_dacl_, &new_dacl_) != ERROR_SUCCESS) {
            error_ = windows_error("could not build directory permissions");
            return;
        }
        if (SetNamedSecurityInfoW(
                mutable_path.data(),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                nullptr,
                nullptr,
                new_dacl_,
                nullptr
            ) != ERROR_SUCCESS) {
            error_ = windows_error("could not deny directory enumeration");
            return;
        }
        active_ = true;
    }

    ~DirectoryListingDenial() {
        if (active_) {
            std::wstring mutable_path = path_.wstring();
            (void)SetNamedSecurityInfoW(
                mutable_path.data(),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION,
                nullptr,
                nullptr,
                old_dacl_,
                nullptr
            );
        }
        if (new_dacl_ != nullptr) {
            LocalFree(new_dacl_);
        }
        if (descriptor_ != nullptr) {
            LocalFree(descriptor_);
        }
    }

    DirectoryListingDenial(const DirectoryListingDenial&) = delete;
    DirectoryListingDenial& operator=(const DirectoryListingDenial&) = delete;

    [[nodiscard]] bool active() const noexcept { return active_; }
    [[nodiscard]] const std::string& error() const noexcept { return error_; }

private:
    static std::string windows_error(std::string_view action, DWORD error = GetLastError()) {
        return std::string{action} + " (Windows error " + std::to_string(error) + ")";
    }

    std::filesystem::path path_;
    PSECURITY_DESCRIPTOR descriptor_{};
    PACL old_dacl_{};
    PACL new_dacl_{};
    bool active_{false};
    std::string error_;
};
#endif

void mark_dirty(Harness& harness) {
    const auto result = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "4s"},
        }},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_TRUE(harness.application.session().dirty);
    EXPECT_TRUE(result.messages[0]["canUndo"].get<bool>());
}

TEST(ScenarioEditorBridge, ReadyPublishesStateAndRequestsSmokeExit) {
    Harness smoke({}, true);
    const auto result = smoke.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[0]["workspace"].is_null());
    ASSERT_TRUE(result.exit_code.has_value());
    EXPECT_EQ(*result.exit_code, 0);
    EXPECT_FALSE(result.title.has_value());

    Harness interactive;
    const auto interactive_result = interactive.send(json{{"type", "ready"}});
    ASSERT_EQ(interactive_result.messages.size(), 1U);
    EXPECT_FALSE(interactive_result.exit_code.has_value());
}

TEST(ScenarioEditorBridge, ReadyPublishesWarningAndRequestsSmokeExitWhenWorkspaceDisappears) {
    TemporaryDirectory workspace_directory;
    Harness harness({}, true);
    harness.platform.workspace_path = workspace_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    ASSERT_FALSE(opened.messages[0]["workspace"].is_null());

    std::filesystem::remove_all(workspace_directory.path());

    const auto result = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    ASSERT_TRUE(result.messages[0].contains("warning"));
    EXPECT_FALSE(result.messages[0]["warning"].get<std::string>().empty());
    ASSERT_TRUE(result.exit_code.has_value());
    EXPECT_EQ(*result.exit_code, 0);
}

TEST(ScenarioEditorBridge, ErrorMessageBuildsScopedErrors) {
    const json plain = error_message("could not open");
    EXPECT_EQ(plain["type"], "error");
    EXPECT_EQ(plain["message"], "could not open");
    EXPECT_FALSE(plain.contains("scope"));

    const json state = error_message("could not list workspace assets", true);
    EXPECT_EQ(state["type"], "error");
    EXPECT_EQ(state["message"], "could not list workspace assets");
    EXPECT_EQ(state["scope"], "state");
}

TEST(ScenarioEditorBridge, ResponseSerializationConvertsInvalidUtf8ToError) {
    ScenarioBuilderBridgeResult response;
    response.messages.push_back(json{
        {"type", "state"},
        {"extra_root", json{{"memo", std::string{"\x81\x40", 2}}}},
    });
    response.title = "Scenario Builder - cp932.yaml";
    response.exit_code = 0;

    const auto prepared = prepare_response(std::move(response));
    ASSERT_EQ(prepared.messages.size(), 1U);
    const auto message = json::parse(prepared.messages[0]);
    EXPECT_EQ(message["type"], "error");
    EXPECT_FALSE(message["message"].get<std::string>().empty());
    ASSERT_TRUE(prepared.title.has_value());
    EXPECT_EQ(*prepared.title, "Scenario Builder - cp932.yaml");
    ASSERT_TRUE(prepared.exit_code.has_value());
    EXPECT_EQ(*prepared.exit_code, 0);
}

TEST(ScenarioEditorBridge, ResponseSerializationKeepsMessagesAfterInvalidUtf8) {
    ScenarioBuilderBridgeResult response;
    response.messages.push_back(json{
        {"type", "state"},
        {"extra_root", json{{"memo", std::string{"\x81\x40", 2}}}},
    });
    response.messages.push_back(json{
        {"type", "assetAdded"},
        {"asset", "Asset/source.png"},
    });

    const auto prepared = prepare_response(std::move(response));
    ASSERT_EQ(prepared.messages.size(), 2U);
    const auto error = json::parse(prepared.messages[0]);
    EXPECT_EQ(error["type"], "error");
    EXPECT_EQ(error["scope"], "state");
    EXPECT_FALSE(error["message"].get<std::string>().empty());
    const auto added = json::parse(prepared.messages[1]);
    EXPECT_EQ(added["type"], "assetAdded");
    EXPECT_EQ(added["asset"], "Asset/source.png");
}

TEST(ScenarioEditorBridge, NativeDiagnosticsFallbackOnMalformedUtf8) {
    const std::string malformed{"\x81\x40", 2};
    EXPECT_EQ(
        divergencesplitter::to_wide_strict(malformed, L"invalid UTF-8"),
        L"invalid UTF-8"
    );
    EXPECT_EQ(
        divergencesplitter::to_wide_strict(
            "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E",
            L"invalid UTF-8"
        ),
        L"\u65E5\u672C\u8A9E"
    );
    EXPECT_EQ(
        divergencesplitter::to_wide_strict("valid diagnostic", L"invalid UTF-8"),
        L"valid diagnostic"
    );
}

TEST(ScenarioEditorBridge, CommandCommitsOnlyWhenValid) {
    Harness harness;
    const auto accepted = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "3s"},
        }},
    });
    ASSERT_EQ(accepted.messages.size(), 1U);
    EXPECT_EQ(accepted.messages[0]["type"], "state");
    EXPECT_EQ(accepted.messages[0]["document"]["start_condition"]["duration"], "3s");
    EXPECT_TRUE(accepted.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_TRUE(accepted.title.has_value());
    EXPECT_EQ(*accepted.title, "Scenario Builder - Untitled *");
    EXPECT_EQ(harness.application.state()["document"]["start_condition"]["duration"], "3s");

    const auto rejected = harness.send(json{
        {"type", "command"},
        {"command", json{{"type", "not_a_command"}}},
    });
    ASSERT_EQ(rejected.messages.size(), 1U);
    EXPECT_EQ(rejected.messages[0]["type"], "error");
    EXPECT_FALSE(rejected.messages[0]["message"].get<std::string>().empty());
    EXPECT_EQ(harness.application.state()["document"]["start_condition"]["duration"], "3s");
    EXPECT_FALSE(rejected.title.has_value());
}

TEST(ScenarioEditorBridge, MissingCommandAndMalformedMessagesBecomeErrors) {
    Harness harness;
    const auto missing = harness.send(json{{"type", "command"}});
    ASSERT_EQ(missing.messages.size(), 1U);
    EXPECT_EQ(missing.messages[0]["type"], "error");

    const auto malformed = harness.send_raw("not json");
    ASSERT_EQ(malformed.messages.size(), 1U);
    EXPECT_EQ(malformed.messages[0]["type"], "error");
    EXPECT_FALSE(malformed.messages[0]["message"].get<std::string>().empty());

    const auto unknown = harness.send(json{{"type", "unknown"}});
    EXPECT_TRUE(unknown.messages.empty());
    EXPECT_FALSE(unknown.exit_code.has_value());
}

TEST(ScenarioEditorBridge, NewDiscardsDirtySessionWhenConfirmed) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::discard;

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[0]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(harness.application.session().dirty);
    EXPECT_TRUE(harness.application.session().path.empty());
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_EQ(harness.platform.confirm_calls, 1);
}

TEST(ScenarioEditorBridge, NewStopsWhenConfirmationIsCancelled) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::cancel;

    const auto result = harness.send(json{{"type", "new"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_TRUE(harness.application.session().dirty);
    EXPECT_EQ(harness.platform.confirm_calls, 1);
}

TEST(ScenarioEditorBridge, NewSavesDirtySessionBeforeResetting) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto target = directory.path() / "before-new.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = target;

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 2U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    ASSERT_EQ(result.messages[1]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(result.messages[1]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(result.messages[1]["document"]["dirty"].get<bool>());
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_FALSE(harness.application.session().dirty);
}

TEST(ScenarioEditorBridge, NewPublishesReplacementStateWhenListingFails) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::discard;

    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "new"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_TRUE(result.messages[0]["document"]["path"].get<std::string>().empty());
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_FALSE(harness.application.session().dirty);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenWorkspaceCreatesWorkspaceState) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 1U);
    const auto& state = result.messages[0];
    ASSERT_EQ(state["type"], "state");
    ASSERT_FALSE(state["workspace"].is_null());
    EXPECT_EQ(state["workspace"]["root"], path_to_utf8(canonical_path(workspace_directory.path())));
    EXPECT_TRUE(state["workspace"]["assets"].is_array());
    EXPECT_TRUE(state["workspace"]["scenarios"].is_array());
    EXPECT_TRUE(std::filesystem::is_directory(workspace_directory.path() / "Asset"));
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - Untitled");
    EXPECT_EQ(harness.platform.workspace_calls, 1);
}

TEST(ScenarioEditorBridge, OpenWorkspaceFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = directory.path() / "missing";

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
}

TEST(ScenarioEditorBridge, OpenWorkspaceFailureAfterValidationKeepsActiveWorkspace) {
    TemporaryDirectory active_directory;
    TemporaryDirectory rejected_directory;
    {
        std::ofstream stream{rejected_directory.path() / "Asset", std::ios::binary};
        stream << "not a directory";
    }

    Harness harness;
    harness.platform.workspace_path = active_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(
        opened.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );

    mark_dirty(harness);
    const auto saved = active_directory.path() / "saved.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = rejected_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(
        result.messages[1]["message"],
        "Asset must be a directory inside the workspace"
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(active_directory.path())
    );

    const auto ready = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(ready.messages.size(), 1U);
    EXPECT_EQ(ready.messages[0]["type"], "state");
    EXPECT_EQ(
        ready.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );

    mark_dirty(harness);
    const auto saved_again = harness.send(json{{"type", "save"}});
    ASSERT_EQ(saved_again.messages.size(), 1U);
    EXPECT_EQ(saved_again.messages[0]["type"], "state");
    EXPECT_EQ(saved_again.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(saved_again.messages[0]["document"]["dirty"].get<bool>());
}

TEST(ScenarioEditorBridge, OpenWorkspaceEnumerationFailureKeepsActiveWorkspace) {
#ifdef _WIN32
    TemporaryDirectory active_directory;
    TemporaryDirectory rejected_directory;
    std::filesystem::create_directory(rejected_directory.path() / "Asset");
    DirectoryListingDenial denial(rejected_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    Harness harness;
    harness.platform.workspace_path = active_directory.path();
    const auto opened = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened.messages.size(), 1U);

    mark_dirty(harness);
    const auto saved = active_directory.path() / "saved.yaml";
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.workspace_path = rejected_directory.path();

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(result.messages[1]["scope"], "state");
    EXPECT_EQ(result.messages[1]["message"], "could not list workspace assets");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(active_directory.path())
    );

    const auto ready = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(ready.messages.size(), 1U);
    EXPECT_EQ(ready.messages[0]["type"], "state");
    EXPECT_EQ(
        ready.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(active_directory.path()))
    );
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenWorkspacePickerFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.throw_on_workspace_pick = true;

    const auto result = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    EXPECT_EQ(
        result.messages[1]["message"],
        "could not configure the workspace folder picker"
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
    EXPECT_EQ(harness.platform.workspace_calls, 1);
    EXPECT_EQ(
        harness.application.workspace().root(),
        canonical_path(directory.path())
    );
}

TEST(ScenarioEditorBridge, OpenScenarioByNameUsesWorkspaceRoot) {
    TemporaryDirectory workspace_directory;
    write_scenario(workspace_directory.path() / "level.yaml");
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(
        result.messages[0]["document"]["path"],
        path_to_utf8(canonical_path(workspace_directory.path()) / "level.yaml")
    );
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - level.yaml");
}

TEST(ScenarioEditorBridge, OpenScenarioEnumerationFailureKeepsActiveDocument) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    const auto first = workspace_directory.path() / "first.yaml";
    const auto second = workspace_directory.path() / "second.yaml";
    write_scenario(first);
    write_scenario(second);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto opened = harness.send(json{
        {"type", "openScenario"},
        {"name", "first.yaml"},
    });
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(harness.application.session().path, canonical_path(first));

    DirectoryListingDenial denial(workspace_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "second.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace assets");
    EXPECT_EQ(harness.application.session().path, canonical_path(first));
    EXPECT_FALSE(result.title.has_value());
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenDialogEnumerationFailureKeepsActiveDocument) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    const auto first = workspace_directory.path() / "first.yaml";
    const auto second = workspace_directory.path() / "second.yaml";
    write_scenario(first);
    write_scenario(second);

    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto opened = harness.send(json{
        {"type", "openScenario"},
        {"name", "first.yaml"},
    });
    ASSERT_EQ(opened.messages.size(), 1U);
    EXPECT_EQ(harness.application.session().path, canonical_path(first));

    DirectoryListingDenial denial(workspace_directory.path() / "Asset");
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }
    harness.platform.open_path = second;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace assets");
    EXPECT_EQ(harness.application.session().path, canonical_path(first));
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.platform.open_calls, 1);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, OpenScenarioWithoutWorkspaceReturnsError) {
    Harness harness;
    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "workspace is not open");
}

TEST(ScenarioEditorBridge, OpenScenarioFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";
    const auto broken = directory.path() / "broken.yaml";
    {
        std::ofstream stream{broken, std::ios::binary};
        stream << "schema_version: [\n";
    }

    Harness harness;
    harness.platform.workspace_path = directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;

    const auto result = harness.send(json{
        {"type", "openScenario"},
        {"name", "broken.yaml"},
    });
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_FALSE(harness.application.session().dirty);
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
}

TEST(ScenarioEditorBridge, OpenDialogOpensSelectedFileAndWorkspace) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    Harness harness;
    harness.platform.open_path = scenario_path;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(scenario_path));
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(
        result.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(directory.path()))
    );
    EXPECT_EQ(harness.platform.open_calls, 1);
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - scene.yaml");
}

TEST(ScenarioEditorBridge, OpenDialogCancellationPublishesNothing) {
    Harness harness;
    const auto result = harness.send(json{{"type", "open"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_FALSE(result.title.has_value());
    EXPECT_EQ(harness.platform.open_calls, 1);
    EXPECT_TRUE(harness.application.session().path.empty());
}

TEST(ScenarioEditorBridge, OpenDialogFailureKeepsSavedStateAndTitle) {
    TemporaryDirectory directory;
    const auto saved = directory.path() / "saved.yaml";
    const auto broken = directory.path() / "broken.yaml";
    {
        std::ofstream stream{broken, std::ios::binary};
        stream << "schema_version: [\n";
    }

    Harness harness;
    mark_dirty(harness);
    harness.platform.decision = DiscardChangesDecision::save;
    harness.platform.save_path = saved;
    harness.platform.open_path = broken;

    const auto result = harness.send(json{{"type", "open"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(saved));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    EXPECT_EQ(result.messages[1]["type"], "error");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
    EXPECT_EQ(harness.application.session().path, saved);
    EXPECT_TRUE(std::filesystem::is_regular_file(saved));
}

TEST(ScenarioEditorBridge, AddAssetImportsImageAndPublishesMessages) {
    TemporaryDirectory workspace_directory;
    TemporaryDirectory source_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});

    const auto source = source_directory.path() / "source.png";
    write_image(source);
    harness.platform.image_path = source;

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[1]["type"], "assetAdded");
    EXPECT_EQ(result.messages[1]["asset"], "Asset/source.png");
    ASSERT_TRUE(result.messages[0]["workspace"]["assets"].is_array());
    EXPECT_EQ(result.messages[0]["workspace"]["assets"].size(), 1U);
    EXPECT_TRUE(std::filesystem::is_regular_file(
        workspace_directory.path() / "Asset" / "source.png"
    ));
    EXPECT_EQ(harness.platform.image_calls, 1);
}

TEST(ScenarioEditorBridge, AddAssetAcknowledgesImportAfterStatePublicationError) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    TemporaryDirectory source_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    write_image_scenario(workspace_directory.path() / "level.yaml");
    const auto opened_workspace = harness.send(json{{"type", "openWorkspace"}});
    ASSERT_EQ(opened_workspace.messages.size(), 1U);
    ASSERT_EQ(opened_workspace.messages[0]["type"], "state");
    const auto opened_scenario = harness.send(json{
        {"type", "openScenario"},
        {"name", "level.yaml"},
    });
    ASSERT_EQ(opened_scenario.messages.size(), 1U);
    ASSERT_EQ(opened_scenario.messages[0]["type"], "state");
    EXPECT_EQ(
        opened_scenario.messages[0]["document"]["start_condition"]["detector"]["reference"],
        "reference.png"
    );
    ASSERT_TRUE(opened_scenario.title.has_value());
    EXPECT_EQ(*opened_scenario.title, "Scenario Builder - level.yaml");

    const auto source = source_directory.path() / "source.png";
    write_image(source);
    harness.platform.image_path = source;
    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 2U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["scope"], "state");
    EXPECT_EQ(result.messages[0]["message"], "could not list workspace scenarios");
    EXPECT_EQ(result.messages[1]["type"], "assetAdded");
    EXPECT_EQ(result.messages[1]["asset"], "Asset/source.png");
    EXPECT_TRUE(std::filesystem::is_regular_file(
        workspace_directory.path() / "Asset" / "source.png"
    ));

    const auto stored = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "detector", "reference"})},
            {"value", "Asset/source.png"},
        }},
    });
    ASSERT_EQ(stored.messages.size(), 1U);
    EXPECT_EQ(stored.messages[0]["type"], "state");
    EXPECT_EQ(stored.messages[0]["warning"], "could not list workspace scenarios");
    EXPECT_EQ(
        stored.messages[0]["document"]["start_condition"]["detector"]["reference"],
        "Asset/source.png"
    );
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, AddAssetWithoutWorkspaceReturnsError) {
    TemporaryDirectory source_directory;
    const auto source = source_directory.path() / "source.png";
    write_image(source);
    Harness harness;
    harness.platform.image_path = source;

    const auto result = harness.send(json{{"type", "addAsset"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    EXPECT_EQ(result.messages[0]["message"], "open a workspace before adding an image");
    EXPECT_EQ(harness.platform.image_calls, 0);
}

TEST(ScenarioEditorBridge, PickInputImageReturnsPreviewData) {
    TemporaryDirectory directory;
    const auto image = directory.path() / "input.png";
    write_image(image);
    Harness harness;
    harness.platform.image_path = image;

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    const auto& message = result.messages[0];
    EXPECT_EQ(message["type"], "inputImage");
    EXPECT_EQ(message["name"], "input.png");
    EXPECT_EQ(message["path"], path_to_utf8(image));
    const std::string url = message["url"].get<std::string>();
    EXPECT_EQ(url.rfind(image_prefix, 0), 0U);
    EXPECT_GT(url.size(), image_prefix.size());
}

TEST(ScenarioEditorBridge, PickInputImageDecodeFailureReturnsErrorJson) {
    TemporaryDirectory directory;
    const auto image = directory.path() / "broken.png";
    {
        std::ofstream stream{image, std::ios::binary};
        stream << "this is not an image";
    }
    Harness harness;
    harness.platform.image_path = image;

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    const std::string message = result.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not decode image"), std::string::npos);
}

TEST(ScenarioEditorBridge, PickInputImageMissingFileReturnsErrorJson) {
    TemporaryDirectory directory;
    Harness harness;
    harness.platform.image_path = directory.path() / "missing.png";

    const auto result = harness.send(json{{"type", "pickInputImage"}});
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "error");
    const std::string message = result.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not open image file"), std::string::npos);
}

TEST(ScenarioEditorBridge, LoadReferenceImageResolvesWorkspaceAsset) {
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    write_image(workspace_directory.path() / "Asset" / "reference.png");

    const auto result = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/reference.png"},
    });
    ASSERT_EQ(result.messages.size(), 1U);
    EXPECT_EQ(result.messages[0]["type"], "referenceImage");
    EXPECT_EQ(result.messages[0]["reference"], "Asset/reference.png");
    const std::string url = result.messages[0]["url"].get<std::string>();
    EXPECT_EQ(url.rfind(image_prefix, 0), 0U);

    const auto missing = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/missing.png"},
    });
    ASSERT_EQ(missing.messages.size(), 1U);
    EXPECT_EQ(missing.messages[0]["type"], "error");
    const std::string message = missing.messages[0]["message"].get<std::string>();
    EXPECT_NE(message.find("could not open image file"), std::string::npos) << message;
}

TEST(ScenarioEditorBridge, LoadReferenceImageValidatesWorkspaceAndReference) {
    Harness harness;
    const auto closed = harness.send(json{
        {"type", "loadReferenceImage"},
        {"reference", "Asset/reference.png"},
    });
    ASSERT_EQ(closed.messages.size(), 1U);
    EXPECT_EQ(closed.messages[0]["message"], "open a workspace before previewing an image");

    TemporaryDirectory workspace_directory;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    const auto empty = harness.send(json{{"type", "loadReferenceImage"}});
    ASSERT_EQ(empty.messages.size(), 1U);
    EXPECT_EQ(empty.messages[0]["message"], "reference image is empty");
}

TEST(ScenarioEditorBridge, SaveWritesFileAndClearsDirtyState) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto target = directory.path() / "saved.yaml";
    harness.platform.save_path = target;

    const auto result = harness.send(json{{"type", "save"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(
        result.messages[0]["workspace"]["root"],
        path_to_utf8(canonical_path(directory.path()))
    );
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_FALSE(harness.application.session().dirty);
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved.yaml");
}

TEST(ScenarioEditorBridge, SaveCancellationPublishesNothing) {
    Harness harness;
    mark_dirty(harness);
    harness.platform.save_path = std::filesystem::path{};

    const auto result = harness.send(json{{"type", "save"}});
    EXPECT_TRUE(result.messages.empty());
    EXPECT_FALSE(result.title.has_value());
    EXPECT_TRUE(harness.application.session().dirty);
    EXPECT_TRUE(harness.application.session().path.empty());
    EXPECT_FALSE(harness.application.workspace().is_open());
    EXPECT_EQ(harness.platform.save_calls, 1);
}

TEST(ScenarioEditorBridge, SaveAsForcesTheSaveDialog) {
    TemporaryDirectory directory;
    Harness harness;
    mark_dirty(harness);
    const auto first = directory.path() / "first.yaml";
    harness.platform.save_path = first;
    (void)harness.send(json{{"type", "save"}});
    ASSERT_EQ(harness.platform.save_calls, 1);

    mark_dirty(harness);
    const auto second = directory.path() / "second.yaml";
    harness.platform.save_path = second;
    const auto result = harness.send(json{{"type", "saveAs"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(second));
    EXPECT_EQ(harness.platform.save_calls, 2);
    EXPECT_EQ(harness.platform.last_save_current, first);
    EXPECT_TRUE(std::filesystem::is_regular_file(second));
}

TEST(ScenarioEditorBridge, SaveAsPublishesDocumentStateWhenListingFails) {
#ifdef _WIN32
    TemporaryDirectory workspace_directory;
    Harness harness;
    harness.platform.workspace_path = workspace_directory.path();
    (void)harness.send(json{{"type", "openWorkspace"}});
    mark_dirty(harness);
    const auto target = workspace_directory.path() / "saved-as.yaml";
    harness.platform.save_path = target;

    DirectoryListingDenial denial(workspace_directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }

    const auto result = harness.send(json{{"type", "saveAs"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(target));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
    ASSERT_TRUE(result.title.has_value());
    EXPECT_EQ(*result.title, "Scenario Builder - saved-as.yaml");
    EXPECT_TRUE(std::filesystem::is_regular_file(target));
    EXPECT_EQ(harness.application.session().path, target);
    EXPECT_FALSE(harness.application.session().dirty);
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

TEST(ScenarioEditorBridge, WindowTitlePreservesUtf8FileNames) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / std::filesystem::path{L"シーン.yaml"};
    write_scenario(scenario_path);
    Harness harness;
    harness.platform.open_path = scenario_path;
    const auto opened = harness.send(json{{"type", "open"}});
    ASSERT_TRUE(opened.title.has_value());
    EXPECT_EQ(*opened.title, "Scenario Builder - シーン.yaml");

    const auto edited = harness.send(json{
        {"type", "command"},
        {"command", json{
            {"type", "set_value"},
            {"path", json::array({"start_condition", "duration"})},
            {"value", "5s"},
        }},
    });
    ASSERT_TRUE(edited.title.has_value());
    EXPECT_EQ(*edited.title, "Scenario Builder - シーン.yaml *");
}

TEST(ScenarioEditorBridge, InitialDocumentFailureStopsSmokeTest) {
    TemporaryDirectory directory;
    FakePlatform platform;
    ScenarioBuilderApplication application(directory.path() / "missing.yaml", true, platform);
    EXPECT_FALSE(application.initialize());
    EXPECT_TRUE(platform.warnings.empty());
    EXPECT_TRUE(platform.errors.empty());
}

TEST(ScenarioEditorBridge, InitialDocumentFailureWarnsAndStartsFreshSession) {
    TemporaryDirectory directory;
    FakePlatform platform;
    ScenarioBuilderApplication application(directory.path() / "missing.yaml", false, platform);
    EXPECT_TRUE(application.initialize());
    ASSERT_EQ(platform.warnings.size(), 1U);
    EXPECT_TRUE(application.session().path.empty());
    EXPECT_TRUE(application.workspace().is_open());
}

TEST(ScenarioEditorBridge, InitialDocumentOpensSessionAndWorkspace) {
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    FakePlatform platform;
    ScenarioBuilderApplication application(scenario_path, false, platform);
    EXPECT_TRUE(application.initialize());
    EXPECT_EQ(application.session().path, scenario_path);
    EXPECT_FALSE(application.session().dirty);
    EXPECT_TRUE(application.workspace().is_open());
    EXPECT_EQ(application.workspace().root(), canonical_path(directory.path()));
}

TEST(ScenarioEditorBridge, ReadyPublishesLoadedDocumentWhenWorkspaceListingIsDenied) {
#ifdef _WIN32
    TemporaryDirectory directory;
    const auto scenario_path = directory.path() / "scene.yaml";
    write_scenario(scenario_path);
    ASSERT_TRUE(std::filesystem::create_directories(directory.path() / "Asset"));

    DirectoryListingDenial denial(directory.path());
    if (!denial.active()) {
        GTEST_SKIP() << denial.error();
    }
    {
        std::error_code enumeration_error;
        (void)std::filesystem::directory_iterator(directory.path(), enumeration_error);
        if (!enumeration_error) {
            GTEST_SKIP() << "workspace enumeration is still permitted";
        }
    }

    Harness harness(scenario_path);
    EXPECT_TRUE(harness.platform.warnings.empty());
    EXPECT_EQ(harness.application.session().path, scenario_path);

    const auto result = harness.send(json{{"type", "ready"}});
    ASSERT_EQ(result.messages.size(), 1U);
    ASSERT_EQ(result.messages[0]["type"], "state");
    EXPECT_EQ(result.messages[0]["document"]["path"], path_to_utf8(scenario_path));
    EXPECT_FALSE(result.messages[0]["document"]["dirty"].get<bool>());
    ASSERT_FALSE(result.messages[0]["workspace"].is_null());
    EXPECT_TRUE(result.messages[0]["workspace"]["scenarios"].empty());
    EXPECT_TRUE(result.messages[0]["workspace"]["assets"].empty());
    EXPECT_EQ(result.messages[0]["warning"], "could not list workspace scenarios");
#else
    GTEST_SKIP() << "directory permission denial is Windows-specific";
#endif
}

}  // namespace
