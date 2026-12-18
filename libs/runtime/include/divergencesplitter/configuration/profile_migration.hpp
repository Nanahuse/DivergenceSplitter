#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "divergencesplitter/configuration/configuration.hpp"

namespace divergencesplitter {

struct LegacyInstanceConfigurationV1 {
    std::string scenario;

    friend bool operator==(const LegacyInstanceConfigurationV1&, const LegacyInstanceConfigurationV1&) = default;
};

struct LegacyProfileV1 {
    SourceConfiguration source;
    std::vector<LegacyInstanceConfigurationV1> instances;

    friend bool operator==(const LegacyProfileV1&, const LegacyProfileV1&) = default;
};

[[nodiscard]] Profile migrate_profile_v1(LegacyProfileV1 legacy);
void validate_profile_v1_instance_count(std::size_t count);

}  // namespace divergencesplitter
