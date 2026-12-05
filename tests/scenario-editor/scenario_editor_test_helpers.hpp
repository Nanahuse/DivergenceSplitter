#pragma once

#include <gtest/gtest.h>

#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "divergencesplitter/condition/conditions.hpp"
#include "divergencesplitter/scenario/editor/document.hpp"
#include "divergencesplitter/scenario/editor/model.hpp"
#include "divergencesplitter/scenario/scenario.hpp"
#include "test_filesystem.hpp"

using namespace divergencesplitter;
using namespace divergencesplitter::scenario_editor;

namespace divergencesplitter::test::scenario_editor_helpers {

using divergencesplitter::test::read_text;
using divergencesplitter::test::TemporaryDirectory;
using divergencesplitter::test::write_text;

inline void write_image(const std::filesystem::path& path) {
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

inline void write_scenario(const std::filesystem::path& path) {
    auto session = new_editor_session();
    save_editor_session(session, path);
}

inline const Value& require_setting(const Value& value, std::string_view key) {
    const auto* setting = value.find(key);
    EXPECT_NE(setting, nullptr) << key;
    static const Value missing = Value::make_null();
    return setting == nullptr ? missing : *setting;
}

inline std::string scalar_setting(const Value& value, std::string_view key) {
    const auto& setting = require_setting(value, key);
    EXPECT_TRUE(setting.is_scalar()) << key;
    return setting.scalar;
}

inline const Value& require_condition(const Value& conditions_parent, std::size_t index) {
    const auto* conditions = conditions_parent.find("conditions");
    EXPECT_NE(conditions, nullptr);
    static const Value missing = Value::make_null();
    if (conditions == nullptr) {
        return missing;
    }
    const auto* item = conditions->find_index(index);
    EXPECT_NE(item, nullptr) << index;
    return item == nullptr ? missing : *item;
}

inline nlohmann::json path(std::initializer_list<nlohmann::json> parts) {
    nlohmann::json result = nlohmann::json::array();
    for (const auto& part : parts) {
        result.push_back(part);
    }
    return result;
}

}  // namespace divergencesplitter::test::scenario_editor_helpers

