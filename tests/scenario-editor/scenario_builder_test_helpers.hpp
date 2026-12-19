#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <aclapi.h>
#include <windows.h>
#endif

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "divergencesplitter/scenario/editor/document.hpp"
#include "scenario_builder_application.hpp"
#include "scenario_builder_bridge.hpp"
#include "scenario_builder_error.hpp"
#include "scenario_builder_platform.hpp"
#include "scenario_editor_test_helpers.hpp"
#include "test_filesystem.hpp"

namespace divergencesplitter::test::scenario_builder_helpers {

using divergencesplitter::scenario_builder::DiscardChangesDecision;
using divergencesplitter::scenario_builder::ScenarioBuilderApplication;
using divergencesplitter::scenario_builder::ScenarioBuilderBridge;
using divergencesplitter::scenario_builder::ScenarioBuilderBridgeResult;
using divergencesplitter::scenario_builder::ScenarioBuilderPlatform;
using divergencesplitter::scenario_editor::path_to_utf8;
using divergencesplitter::test::TemporaryDirectory;
using divergencesplitter::test::scenario_editor_helpers::write_image;
using divergencesplitter::test::scenario_editor_helpers::write_scenario;
using nlohmann::json;

constexpr std::string_view image_prefix = "data:image/png;base64,";

inline void write_image_scenario(const std::filesystem::path& path) {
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

inline std::filesystem::path canonical_path(const std::filesystem::path& path) {
    return std::filesystem::weakly_canonical(path);
}

class FakePlatform final : public ScenarioBuilderPlatform {
public:
    std::filesystem::path open_path;
    std::filesystem::path save_path;
    std::filesystem::path image_path;
    std::filesystem::path shared_definitions_path;
    std::filesystem::path workspace_path;
    std::filesystem::path last_save_current;
    std::filesystem::path last_shared_definitions_directory;
    DiscardChangesDecision decision{DiscardChangesDecision::discard};
    int open_calls{0};
    int save_calls{0};
    int image_calls{0};
    int shared_definitions_calls{0};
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

    std::filesystem::path pick_shared_definitions(
        const std::filesystem::path& initial_directory
    ) override {
        ++shared_definitions_calls;
        last_shared_definitions_directory = initial_directory;
        return shared_definitions_path;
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

inline void mark_dirty(Harness& harness) {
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

}  // namespace divergencesplitter::test::scenario_builder_helpers
