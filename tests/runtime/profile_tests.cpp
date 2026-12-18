#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "divergencesplitter/configuration/configuration.hpp"
#include "divergencesplitter/text.hpp"
#include "test_filesystem.hpp"

using namespace divergencesplitter;

namespace {

using divergencesplitter::test::TemporaryDirectory;

void expect_app_settings_equal(const AppSettings& actual, const AppSettings& expected) {
    EXPECT_EQ(actual.version, expected.version);
    EXPECT_EQ(actual.log_level, expected.log_level);
    EXPECT_EQ(actual.reaction_time_ms, expected.reaction_time_ms);
    EXPECT_EQ(actual.last_profile, expected.last_profile);
    EXPECT_EQ(actual.theme, expected.theme);
}

}  // namespace

TEST(ProfileFiles, SaveAndLoadRoundTrip) {
    TemporaryDirectory directory;
    Profile profile;
    profile.source = VideoSourceConfiguration{
        path_to_utf8(path_from_utf8(reinterpret_cast<const char*>(u8"C:/資料/動画.mp4"))),
        {},
    };
    profile.instances.push_back({
        ConnectionConfiguration{54000},
        path_to_utf8(path_from_utf8(reinterpret_cast<const char*>(u8"C:/資料/シナリオ.yaml"))),
    });

    const auto path = directory.path() /
                      path_from_utf8(reinterpret_cast<const char*>(u8"プロファイル.json"));
    save_profile(path, profile);
    const auto loaded = load_profile(path);
    EXPECT_FALSE(loaded.migrated);
    EXPECT_EQ(loaded.profile, profile);
}

TEST(AppSettingsFiles, SaveAndLoadRoundTrip) {
    TemporaryDirectory directory;
    AppSettings settings;
    settings.log_level = "DEBUG";
    settings.reaction_time_ms = 250;
    settings.last_profile = (directory.path() / "profile.json").string();
    settings.theme = "dark";

    const auto path = directory.path() / "settings.json";
    save_app_settings(path, settings);
    expect_app_settings_equal(load_app_settings(path), settings);
}

TEST(ConfigurationFiles, MissingUnicodePathsThrowConfigurationError) {
    TemporaryDirectory directory;
    const auto profile_path = directory.path() / path_from_utf8(
        reinterpret_cast<const char*>(u8"🦄-missing-profile.json")
    );
    const auto settings_path = directory.path() / path_from_utf8(
        reinterpret_cast<const char*>(u8"🦄-missing-settings.json")
    );

    EXPECT_THROW((void)load_profile(profile_path), ConfigurationError);
    EXPECT_THROW((void)load_app_settings(settings_path), ConfigurationError);
}
