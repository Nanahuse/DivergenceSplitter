#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include "divergencesplitter/configuration/configuration.hpp"
#include "divergencesplitter/configuration/configuration_codec.hpp"
#include "divergencesplitter/configuration/profile_migration.hpp"
#include "divergencesplitter/text.hpp"

using namespace divergencesplitter;

namespace {

using json = nlohmann::json;

std::filesystem::path synthetic_fixture_root() {
#ifdef _WIN32
    return path_from_utf8("C:/DivergenceSplitter-codec-tests");
#else
    return path_from_utf8("/divergencesplitter-codec-tests");
#endif
}

std::string absolute_path(std::string_view filename) {
    return path_to_utf8(synthetic_fixture_root() / path_from_utf8(filename));
}

std::string utf8_path(std::string_view filename) {
    return absolute_path(filename);
}

template <typename Function>
std::string error_message(Function&& function) {
    try {
        std::forward<Function>(function)();
    } catch (const ConfigurationError& error) {
        return error.what();
    }
    return "<no error>";
}

void expect_app_settings_equal(const AppSettings& actual, const AppSettings& expected) {
    EXPECT_EQ(actual.version, expected.version);
    EXPECT_EQ(actual.log_level, expected.log_level);
    EXPECT_EQ(actual.reaction_time_ms, expected.reaction_time_ms);
    EXPECT_EQ(actual.last_profile, expected.last_profile);
    EXPECT_EQ(actual.theme, expected.theme);
}

json video_profile_document() {
    return {
        {"version", 2},
        {"source", {{"type", "video"}, {"path", absolute_path("codec-video.mp4")}}},
        {"instances", json::array()},
    };
}

json camera_profile_document(double fps) {
    return {
        {"version", 2},
        {"source",
         {
             {"type", "camera"},
             {"device",
              {
                  {"backend", "direct_show"},
                  {"name", "USB Video"},
                  {"index", 0},
              }},
             {"mode",
              {
                  {"width", 1920},
                  {"height", 1080},
                  {"fps", fps},
                  {"subtype_guid", "47504A4D-0000-0010-8000-00AA00389B71"},
              }},
             {"request_60_fps", false},
         }},
        {"instances", json::array()},
    };
}

json legacy_instance_document() {
    return {
        {"connection",
         {
             {"rpc_endpoint", "tcp://127.0.0.1:10000"},
             {"event_endpoint", "tcp://127.0.0.1:10001"},
         }},
        {"scenario", absolute_path("legacy-scenario.yaml")},
    };
}

json app_settings_document() {
    return {
        {"version", 1},
        {"log_level", "INFO"},
        {"reaction_time_ms", 0},
        {"last_profile", nullptr},
        {"ui", {{"theme", "light"}}},
    };
}

}  // namespace

TEST(ProfileCodec, RoundTripsVersion2WithoutFiles) {
    Profile profile;
    TransformConfiguration transform;
    transform.crop = CropConfiguration{1, 2, 3, 4};
    transform.resize = ResizeConfiguration{640, 360, ResizeInterpolation::linear, true};
    profile.source = CameraSourceConfiguration{
        CameraDeviceConfiguration{
            CameraBackend::direct_show,
            "USB Video",
            1,
        },
        CameraModeConfiguration{
            1920,
            1080,
            60.0,
            "47504A4D-0000-0010-8000-00AA00389B71",
        },
        true,
        transform,
    };
    profile.instances.push_back({ConnectionConfiguration{54000}, absolute_path("one.yaml")});
    profile.instances.push_back({ConnectionConfiguration{54001}, absolute_path("two.yaml")});

    const json document = encode_profile(profile);
    const auto from_json = decode_profile_json(document);
    ASSERT_FALSE(from_json.migrated);
    EXPECT_EQ(from_json.profile, profile);

    const auto from_text = decode_profile(document.dump());
    ASSERT_FALSE(from_text.migrated);
    EXPECT_EQ(from_text.profile, profile);
}

TEST(ProfileCodec, RoundTripsVideoAndNdiTransforms) {
    const TransformConfiguration transform{
        CropConfiguration{11, 12, 13, 14},
        ResizeConfiguration{320, 180, ResizeInterpolation::cubic, false},
    };
    Profile video_profile;
    video_profile.source = VideoSourceConfiguration{absolute_path("run.mp4"), transform};
    video_profile.instances.push_back({ConnectionConfiguration{54000}, absolute_path("run.yaml")});
    EXPECT_EQ(decode_profile_json(encode_profile(video_profile)).profile, video_profile);

    Profile ndi_profile;
    ndi_profile.source = NdiSourceConfiguration{"PC (offline)", transform};
    ndi_profile.instances.push_back({ConnectionConfiguration{54001}, absolute_path("ndi.yaml")});
    EXPECT_EQ(decode_profile_json(encode_profile(ndi_profile)).profile, ndi_profile);
}

TEST(ProfileCodec, RejectsNonFiniteCameraFpsFromJsonObject) {
    for (const double fps : {
             std::numeric_limits<double>::infinity(),
             std::numeric_limits<double>::quiet_NaN(),
         }) {
        EXPECT_EQ(
            error_message([&] { (void)decode_profile_json(camera_profile_document(fps)); }),
            "camera mode is invalid"
        );
    }
}

TEST(ProfileCodec, RoundTripsUtf8PathsWithoutFiles) {
    const std::string video_path = utf8_path("映像.mp4");
    const std::string scenario_path = utf8_path("シナリオ.yaml");
    Profile profile;
    profile.source = VideoSourceConfiguration{video_path, {}};
    profile.instances.push_back({ConnectionConfiguration{54000}, scenario_path});

    const auto loaded = decode_profile(encode_profile(profile).dump());
    EXPECT_EQ(loaded.profile, profile);
}

TEST(ProfileCodec, RejectsInvalidUtf8PathsFromJsonObject) {
    json invalid_video = video_profile_document();
    invalid_video["source"]["path"] = absolute_path("run.mp4") + "\xFF";
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(invalid_video); }),
        "video source path must be valid UTF-8"
    );

    json invalid_scenario = video_profile_document();
    invalid_scenario["instances"].push_back({
        {"connection", {{"port", 54000}}},
        {"scenario", absolute_path("scenario.yaml") + "\xFF"},
    });
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(invalid_scenario); }),
        "scenario path must be valid UTF-8"
    );
}

TEST(ProfileCodec, MigratesVersion1PortsWithoutFiles) {
    const json document = {
        {"version", 1},
        {"source", {{"type", "video"}, {"path", absolute_path("legacy.mp4")}}},
        {"instances",
         json::array({
             {
                 {"connection",
                  {
                      {"rpc_endpoint", "tcp://127.0.0.1:10000"},
                      {"event_endpoint", "tcp://127.0.0.1:10001"},
                  }},
                 {"scenario", absolute_path("one.yaml")},
             },
             {
                 {"connection",
                  {
                      {"rpc_endpoint", "tcp://127.0.0.1:10002"},
                      {"event_endpoint", "tcp://127.0.0.1:10003"},
                  }},
                 {"scenario", absolute_path("two.yaml")},
             },
         })},
    };
    const auto loaded = decode_profile_json(document);
    EXPECT_TRUE(loaded.migrated);
    EXPECT_EQ(loaded.profile.version, 2);
    ASSERT_EQ(loaded.profile.instances.size(), 2U);
    EXPECT_EQ(loaded.profile.instances[0].connection.port, 54000);
    EXPECT_EQ(loaded.profile.instances[1].connection.port, 54001);
}

TEST(ProfileMigration, AssignsLegacyPortsFromInstanceOrder) {
    LegacyProfileV1 legacy;
    legacy.source = VideoSourceConfiguration{absolute_path("legacy.mp4"), {}};
    legacy.instances.push_back({"one.yaml"});
    legacy.instances.push_back({"two.yaml"});

    const Profile migrated = migrate_profile_v1(legacy);
    EXPECT_EQ(migrated.version, 2);
    ASSERT_EQ(migrated.instances.size(), 2U);
    EXPECT_EQ(migrated.instances[0].connection.port, 54000);
    EXPECT_EQ(migrated.instances[0].scenario, "one.yaml");
    EXPECT_EQ(migrated.instances[1].connection.port, 54001);
    EXPECT_EQ(migrated.instances[1].scenario, "two.yaml");
}

TEST(ProfileMigration, RejectsLegacyPortOverflow) {
    LegacyProfileV1 legacy;
    legacy.instances.resize(11537);
    EXPECT_EQ(
        error_message([&] { (void)migrate_profile_v1(legacy); }),
        "cannot migrate instances: WebSocket port exceeds 65535"
    );
}

TEST(ProfileCodec, RejectsLegacyPortOverflowBeforeParsingOutOfRangeInstance) {
    constexpr std::size_t kMaximumLegacyInstances = 65535 - 54000 + 1;
    json instances = json::array();
    const json valid_instance = legacy_instance_document();
    for (std::size_t index = 0; index < kMaximumLegacyInstances; ++index) {
        instances.push_back(valid_instance);
    }
    instances.push_back(nullptr);

    const json document = {
        {"version", 1},
        {"source", {{"type", "video"}, {"path", absolute_path("legacy.mp4")}}},
        {"instances", std::move(instances)},
    };
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(document); }),
        "cannot migrate instances: WebSocket port exceeds 65535"
    );
}

TEST(ProfileCodec, RejectsMalformedInRangeInstanceInOversizedLegacyList) {
    constexpr std::size_t kMaximumLegacyInstances = 65535 - 54000 + 1;
    json instances = json::array({nullptr});
    const json valid_instance = legacy_instance_document();
    for (std::size_t index = 0; index < kMaximumLegacyInstances; ++index) {
        instances.push_back(valid_instance);
    }

    const json document = {
        {"version", 1},
        {"source", {{"type", "video"}, {"path", absolute_path("legacy.mp4")}}},
        {"instances", std::move(instances)},
    };
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(document); }),
        "instances[0] must be an object"
    );
}

TEST(ProfileCodec, PreservesProfileErrorMessages) {
    json unknown = video_profile_document();
    unknown["runtime"] = json::object();
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(unknown); }),
        "unknown field: runtime"
    );

    json missing = video_profile_document();
    missing.erase("instances");
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(missing); }),
        "missing field: instances"
    );

    json wrong_type = video_profile_document();
    wrong_type["version"] = "2";
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(wrong_type); }),
        "version must be an integer"
    );

    json relative_video = video_profile_document();
    relative_video["source"]["path"] = "run.mp4";
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(relative_video); }),
        "video source path must be an absolute path: run.mp4"
    );

    json relative_scenario = video_profile_document();
    relative_scenario["instances"].push_back({
        {"connection", {{"port", 54000}}},
        {"scenario", "scenario.yaml"},
    });
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(relative_scenario); }),
        "scenario path must be an absolute path: scenario.yaml"
    );

    json invalid_port = video_profile_document();
    invalid_port["instances"].push_back({
        {"connection", {{"port", 0}}},
        {"scenario", absolute_path("scenario.yaml")},
    });
    EXPECT_EQ(
        error_message([&] { (void)decode_profile_json(invalid_port); }),
        "instances[0].connection.port must be between 1 and 65535"
    );
}

TEST(AppSettingsCodec, RoundTripsWithoutFiles) {
    AppSettings settings;
    settings.log_level = "DEBUG";
    settings.reaction_time_ms = 250;
    settings.last_profile = utf8_path("プロファイル.json");
    settings.theme = "dark";

    const json document = encode_app_settings(settings);
    expect_app_settings_equal(decode_app_settings_json(document), settings);
    expect_app_settings_equal(decode_app_settings(document.dump()), settings);
}

TEST(AppSettingsCodec, RejectsInvalidUtf8LastProfileFromJsonObject) {
    json document = app_settings_document();
    document["last_profile"] = absolute_path("profile.json") + "\xFF";
    EXPECT_EQ(
        error_message([&] { (void)decode_app_settings_json(document); }),
        "last_profile must be valid UTF-8"
    );
}

TEST(AppSettingsCodec, PreservesSettingsErrorMessages) {
    json unknown = app_settings_document();
    unknown["extra"] = true;
    EXPECT_EQ(
        error_message([&] { (void)decode_app_settings_json(unknown); }),
        "unknown field: extra"
    );

    json missing = app_settings_document();
    missing.erase("log_level");
    EXPECT_EQ(
        error_message([&] { (void)decode_app_settings_json(missing); }),
        "missing field: log_level"
    );

    json wrong_type = app_settings_document();
    wrong_type["reaction_time_ms"] = "0";
    EXPECT_EQ(
        error_message([&] { (void)decode_app_settings_json(wrong_type); }),
        "reaction_time_ms must be an integer"
    );

    json relative_profile = app_settings_document();
    relative_profile["last_profile"] = "profile.json";
    EXPECT_EQ(
        error_message([&] { (void)decode_app_settings_json(relative_profile); }),
        "last_profile must be an absolute path"
    );
}

TEST(ConfigurationFiles, MissingUnicodePathsThrowConfigurationError) {
    const auto profile_path = path_from_utf8(absolute_path(
        "\xF0\x9F\xA6\x84-missing-profile.json"
    ));
    const auto settings_path = path_from_utf8(absolute_path(
        "\xF0\x9F\xA6\x84-missing-settings.json"
    ));

    EXPECT_THROW((void)load_profile(profile_path), ConfigurationError);
    EXPECT_THROW((void)load_app_settings(settings_path), ConfigurationError);
}

TEST(ConfigurationEnvironment, WindowsUsesAppDataWhenAvailable) {
    EXPECT_EQ(
        windows_application_data_directory("C:/Users/example/AppData/Roaming", "C:/Users/example"),
        std::filesystem::path{"C:/Users/example/AppData/Roaming"} / "DivergenceSplitter"
    );
}

TEST(ConfigurationEnvironment, WindowsFallsBackToUserProfile) {
    EXPECT_EQ(
        windows_application_data_directory("", "C:/Users/example"),
        std::filesystem::path{"C:/Users/example"} / "AppData" / "Roaming" /
            "DivergenceSplitter"
    );
}

TEST(ConfigurationEnvironment, NonWindowsUsesXdgConfigHomeWhenAvailable) {
    EXPECT_EQ(
        non_windows_application_data_directory("/home/example/.config-custom", "/home/example"),
        std::filesystem::path{"/home/example/.config-custom"} / "DivergenceSplitter"
    );
}

TEST(ConfigurationEnvironment, NonWindowsFallsBackToHomeConfig) {
    EXPECT_EQ(
        non_windows_application_data_directory("", "/home/example"),
        std::filesystem::path{"/home/example"} / ".config" / "DivergenceSplitter"
    );
}

TEST(ConfigurationEnvironment, DefaultFilesUseApplicationDataDirectory) {
    EXPECT_EQ(default_settings_path(), application_data_directory() / "settings.json");
    EXPECT_EQ(default_log_path(), application_data_directory() / "diagnostics.log");
}
