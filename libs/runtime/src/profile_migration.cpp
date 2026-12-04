#include "divergencesplitter/configuration/profile_migration.hpp"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>

namespace divergencesplitter {
namespace {

constexpr int kLegacyMigrationPortStart = 54000;
constexpr int kMaximumPort = 65535;
constexpr std::size_t kMaximumLegacyInstances =
    static_cast<std::size_t>(kMaximumPort - kLegacyMigrationPortStart + 1);

[[noreturn]] void fail(const std::string& message) {
    throw ConfigurationError(message);
}

}  // namespace

void validate_profile_v1_instance_count(std::size_t count) {
    if (count > kMaximumLegacyInstances) {
        fail("cannot migrate instances: WebSocket port exceeds 65535");
    }
}

Profile migrate_profile_v1(LegacyProfileV1 legacy) {
    validate_profile_v1_instance_count(legacy.instances.size());
    Profile profile;
    profile.source = std::move(legacy.source);
    profile.instances.reserve(legacy.instances.size());
    for (std::size_t index = 0; index < legacy.instances.size(); ++index) {
        const int port = kLegacyMigrationPortStart + static_cast<int>(index);
        if (port > kMaximumPort) {
            fail("cannot migrate instances: WebSocket port exceeds 65535");
        }
        profile.instances.push_back(
            InstanceConfiguration{
                ConnectionConfiguration{port},
                std::move(legacy.instances[index].scenario),
            }
        );
    }
    return profile;
}

}  // namespace divergencesplitter
