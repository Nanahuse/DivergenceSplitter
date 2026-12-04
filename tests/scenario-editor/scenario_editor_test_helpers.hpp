#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <string_view>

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

