#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "divergencesplitter/runtime/logging.hpp"
#include "test_filesystem.hpp"

using namespace divergencesplitter;

namespace {

using divergencesplitter::test::read_text;
using divergencesplitter::test::TemporaryDirectory;

}  // namespace

TEST(Logging, LevelFiltering) {
    TemporaryDirectory directory;
    Logger logger(directory.path() / "test.log", LogLevel::warning);
    EXPECT_FALSE(logger.enabled(LogLevel::debug));
    EXPECT_FALSE(logger.enabled(LogLevel::info));
    EXPECT_TRUE(logger.enabled(LogLevel::warning));
    EXPECT_TRUE(logger.enabled(LogLevel::error));
    logger.log(LogLevel::info, "hidden");
    logger.log(LogLevel::warning, "visible", "message");

    const auto content = read_text(directory.path() / "test.log");
    EXPECT_EQ(content.find("hidden"), std::string::npos);
    EXPECT_NE(content.find("visible"), std::string::npos);
}

TEST(Logging, RotatesAtSizeLimit) {
    TemporaryDirectory directory;
    const auto path = directory.path() / "diagnostics.log";
    Logger logger(path, LogLevel::info, 80);
    for (int index = 0; index < 20; ++index) {
        logger.log(LogLevel::info, "rotation", std::string(40, 'x'));
    }
    EXPECT_TRUE(std::filesystem::exists(path));
    EXPECT_TRUE(std::filesystem::exists(path.string() + ".1"));
}

TEST(Logging, ParsesConfigurationNames) {
    EXPECT_EQ(parse_log_level("OFF"), LogLevel::off);
    EXPECT_EQ(parse_log_level("DEBUG"), LogLevel::debug);
    EXPECT_EQ(parse_log_level("INFO"), LogLevel::info);
    EXPECT_EQ(parse_log_level("WARNING"), LogLevel::warning);
    EXPECT_EQ(parse_log_level("ERROR"), LogLevel::error);
}
