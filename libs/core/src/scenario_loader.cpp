#include "divergencesplitter/scenario/scenario.hpp"

#include <opencv2/imgcodecs.hpp>

#include <ryml/ryml.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <locale>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "divergencesplitter/condition/conditions.hpp"
#include "divergencesplitter/detector/common.hpp"
#include "divergencesplitter/detector/detectors.hpp"
#include "divergencesplitter/scenario/limits.hpp"
#include "divergencesplitter/scenario/v2.hpp"
#include "divergencesplitter/scenario/yaml_limits.hpp"
#include "divergencesplitter/scenario/yaml_value.hpp"
#include "divergencesplitter/text.hpp"
#include "scenario_inheritance.hpp"
#include "scenario_yaml.hpp"

namespace divergencesplitter {
namespace {

using scenario_yaml::ResolvedCondition;
using scenario_yaml::StringSet;
using scenario_yaml::child;
using scenario_yaml::copy_scalar;
using scenario_yaml::is_null;
using scenario_yaml::schema_error;
using scenario_yaml::unique_key;

using RmsDetectors = std::map<std::pair<std::string, std::string>, DetectorPtr>;

struct LoadContext {
    std::filesystem::path base_directory;
    std::optional<ReferenceResizeOptions> reference_resize;
    RmsDetectors& rms_detectors;
    const ResolvedCondition* inheritance = nullptr;
    scenario::TraversalBudget* budget = nullptr;

    std::string setting_path(ryml::ConstNodeRef node, std::string path) const {
        return inheritance ? inheritance->setting_path(node, path) : std::move(path);
    }
};

void check_traversal_budget(
    scenario::TraversalBudget& budget,
    std::size_t depth,
    std::string_view subject
) {
    const auto status = budget.consume(depth);
    if (status != scenario::TraversalBudget::Status::within_limits) {
        schema_error(scenario::limit_message(status, subject));
    }
}

std::string lower_extension(const std::filesystem::path& path) {
    std::string extension = path_to_utf8(path.extension());
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return extension;
}

std::string read_source_file(
    const std::filesystem::path& path,
    std::string_view label
) {
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        throw ScenarioLoadError(
            ScenarioErrorKind::io,
            "could not open " + std::string{label} + ": " + path_to_utf8(path)
        );
    }
    std::string source{std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
    if (stream.bad()) {
        throw ScenarioLoadError(
            ScenarioErrorKind::io,
            "could not read " + std::string{label} + ": " + path_to_utf8(path)
        );
    }
    if (source.size() >= 3
        && static_cast<unsigned char>(source[0]) == 0xEF
        && static_cast<unsigned char>(source[1]) == 0xBB
        && static_cast<unsigned char>(source[2]) == 0xBF) {
        source.erase(0, 3);
    }
    return source;
}

ryml::ConstNodeRef require_map(ryml::ConstNodeRef node, std::string_view field) {
    if (node.invalid() || !node.is_map()) {
        schema_error(std::string(field) + " must be a mapping");
    }
    return node;
}

std::string as_string(ryml::ConstNodeRef node, std::string_view field) {
    if (node.invalid() || !node.has_val() || is_null(node)) {
        schema_error(std::string(field) + " must be a string");
    }
    return copy_scalar(node.val());
}

template <typename Number>
Number as_numeric(ryml::ConstNodeRef node, std::string_view field, const char* type) {
    if (!node.invalid() && node.has_val() && !is_null(node)) {
        // Match the previous loader's classic-locale scalar conversions,
        // including octal/hex integers, signs, and trailing whitespace.
        std::istringstream stream{copy_scalar(node.val())};
        stream.imbue(std::locale::classic());
        stream.unsetf(std::ios::dec);
        Number value{};
        if ((stream >> std::noskipws >> value) && (stream >> std::ws).eof()
            && std::isfinite(static_cast<double>(value))) {
            return value;
        }
    }
    schema_error(std::string(field) + " must be " + type);
}

double as_number(ryml::ConstNodeRef node, std::string_view field) {
    return as_numeric<double>(node, field, "a number");
}

int as_integer(ryml::ConstNodeRef node, std::string_view field) {
    return as_numeric<int>(node, field, "an integer");
}

std::vector<ryml::ConstNodeRef> as_list(ryml::ConstNodeRef node, std::string_view field) {
    if (node.invalid() || !node.is_seq()) {
        schema_error(std::string(field) + " must be a list");
    }
    std::vector<ryml::ConstNodeRef> result;
    result.reserve(node.num_children());
    for (const auto item : node.children()) {
        result.push_back(item);
    }
    return result;
}

void check_keys(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const StringSet& required,
    const StringSet& optional = {},
    bool allow_unknown = false
) {
    StringSet present;
    for (const auto entry : node.children()) {
        (void)unique_key(entry, field, present);
    }
    for (const auto& key : required) {
        if (!present.contains(key)) {
            schema_error(std::string(field) + "." + key + " is missing");
        }
    }
    if (!allow_unknown) {
        for (const auto& key : present) {
            if (!required.contains(key) && !optional.contains(key)) {
                schema_error(std::string(field) + "." + key + " is an unknown scenario field");
            }
        }
    }
}

[[noreturn]] void yaml_error(const std::string& message) {
    throw ScenarioLoadError(ScenarioErrorKind::yaml, "could not parse scenario YAML: " + message);
}

ryml::Callbacks yaml_callbacks() {
    ryml::Callbacks callbacks;
    callbacks.set_error_basic([](ryml::csubstr message, const ryml::ErrorDataBasic&, void*) {
        yaml_error(copy_scalar(message));
    });
    callbacks.set_error_parse([](ryml::csubstr message, const ryml::ErrorDataParse& data, void*) {
        yaml_error(copy_scalar(message) + " at line " + std::to_string(data.ymlloc.line + 1)
                   + ", column " + std::to_string(data.ymlloc.col + 1));
    });
    callbacks.set_error_visit([](ryml::csubstr message, const ryml::ErrorDataVisit&, void*) {
        yaml_error(copy_scalar(message));
    });
    return callbacks;
}

// ryml's resolver copies containers recursively and does not guard alias cycles.
// Validate references and merge operand types before calling it; expansion and
// precedence remain entirely the library's responsibility. Raw duplicates must
// also be rejected before resolution can hide them.
void validate_yaml(ryml::Tree& tree, ryml::ConstNodeRef root) {
    enum class AliasBinding {
        key,
        value,
    };
    std::map<std::string, ryml::ConstNodeRef> anchors;
    std::map<std::pair<ryml::id_type, AliasBinding>, ryml::ConstNodeRef> alias_targets;
    scenario::TraversalBudget budget;
    const auto visit = [&](auto&& self, ryml::ConstNodeRef node, std::size_t depth) -> void {
        check_traversal_budget(budget, depth, "scenario YAML");
        const auto target_for = [&](ryml::ConstNodeRef alias, ryml::csubstr name,
                                    AliasBinding binding) {
            const auto key = std::make_pair(alias.id(), binding);
            const auto bound = alias_targets.find(key);
            if (bound != alias_targets.end()) {
                return bound->second;
            }
            const auto found = anchors.find(copy_scalar(name));
            if (found == anchors.end()) {
                yaml_error("anchor not found: " + copy_scalar(name));
            }
            const auto value = found->second;
            if (!value.invalid() && (value.id() == alias.id()
                || alias.tree()->is_ancestor(alias.id(), value.id()))) {
                yaml_error("cyclic alias: " + copy_scalar(name));
            }
            alias_targets.emplace(key, value);
            return value;
        };
        const auto value_target_for = [&](ryml::ConstNodeRef alias, ryml::csubstr name) {
            return target_for(alias, name, AliasBinding::value);
        };
        if (node.is_key_ref()) {
            const auto value = target_for(node, node.key_ref(), AliasBinding::key);
            if (!value.invalid() && value.is_container()) {
                schema_error("mapping keys must be strings");
            }
        }
        if (node.is_val_ref()) {
            const auto value = target_for(node, node.val_ref(), AliasBinding::value);
            const auto parent = node.parent();
            const bool merge = (node.has_key() && node.key() == "<<")
                || (!parent.invalid() && parent.is_seq() && parent.has_key() && parent.key() == "<<");
            if (merge && (value.invalid() || !value.is_map())) {
                yaml_error("merge aliases must refer to mappings");
            }
            const auto expansion_status = scenario::account_yaml_alias_expansion(
                node,
                depth,
                budget,
                value_target_for
            );
            if (expansion_status == scenario::YamlExpansionStatus::cyclic_alias) {
                yaml_error("cyclic alias: " + copy_scalar(node.val_ref()));
            }
            if (expansion_status != scenario::YamlExpansionStatus::within_limits) {
                const auto status = expansion_status == scenario::YamlExpansionStatus::depth_exceeded
                    ? scenario::TraversalBudget::Status::depth_exceeded
                    : scenario::TraversalBudget::Status::node_budget_exceeded;
                schema_error(scenario::limit_message(
                    status,
                    "scenario YAML after alias expansion"
                ));
            }
            scenario_yaml::mark_extends_alias(tree, node);
        }
        // A key anchor always denotes a scalar, even when its value is a map.
        if (node.has_key_anchor()) {
            anchors[copy_scalar(node.key_anchor())] = {};
        }
        if (node.has_val_anchor()) {
            anchors[copy_scalar(node.val_anchor())] = node;
        }
        if (node.has_key() && node.key() == "<<") {
            if (node.is_seq()) {
                for (const auto item : node.children()) {
                    if (!item.is_val_ref()) {
                        yaml_error("merge sequences must contain mapping aliases");
                    }
                }
            } else if (!node.is_val_ref()) {
                // A literal scalar << is left for normal schema validation.
                if (node.is_container()) {
                    yaml_error("merge values must be mapping aliases or lists of mapping aliases");
                }
            }
        }
        StringSet keys;
        for (const auto item : node.children()) {
            if (node.is_map() && !item.is_key_ref()) {
                if (item.key_is_null()) {
                    schema_error("mapping keys must be strings");
                }
                const auto key = copy_scalar(item.key());
                if (!keys.insert(key).second) {
                    schema_error("duplicate scenario field: " + key);
                }
            }
            self(self, item, depth + 1);
        }
    };
    visit(visit, root, 0);
}

void validate_resolved_yaml(ryml::ConstNodeRef root) {
    scenario::TraversalBudget budget;
    const auto visit = [&](auto&& self, ryml::ConstNodeRef node, std::size_t depth) -> void {
        check_traversal_budget(budget, depth, "resolved scenario YAML");
        for (const auto child : node.children()) {
            self(self, child, depth + 1);
        }
    };
    visit(visit, root, 0);
}

ryml::ConstNodeRef first_document_root(ryml::Tree& tree, std::string_view subject) {
    ryml::ConstNodeRef root = tree.crootref();
    if (root.is_stream()) {
        // yaml-cpp loaded the first document only. Keep that behavior, and do
        // not allow anchors from subsequent documents to affect this one.
        if (root.num_children() == 0) {
            schema_error(std::string(subject) + " must be a mapping");
        }
        root = root.first_child();
        while (!root.next_sibling().invalid()) {
            scenario::remove_yaml_subtree_iteratively(tree, root.next_sibling().id());
        }
    }
    return root;
}

scenario::v2::Definitions load_shared_definitions(
    const std::filesystem::path& scenario_directory,
    const std::string& reference
) {
    std::filesystem::path shared_path = path_from_utf8(reference);
    if (shared_path.is_relative()) {
        shared_path = scenario_directory / shared_path;
    }
    const std::string extension = lower_extension(shared_path);
    if (extension != ".yaml" && extension != ".yml") {
        throw ScenarioLoadError(
            ScenarioErrorKind::schema,
            "shared definitions must be a .yaml or .yml file: " + reference
        );
    }
    const std::string source = read_source_file(shared_path, "shared definitions file");
    try {
        const auto callbacks = yaml_callbacks();
        ryml::Tree tree{callbacks};
        ryml::EventHandlerTree handler{callbacks};
        ryml::Parser parser{&handler};
        const auto filename = path_to_utf8(shared_path);
        ryml::parse_in_arena(
            &parser,
            ryml::csubstr{filename.data(), filename.size()},
            ryml::csubstr{source.data(), source.size()},
            &tree
        );
        ryml::ConstNodeRef root = first_document_root(tree, "shared definitions");
        if (root.invalid() || !root.is_map()) {
            schema_error("shared definitions must be a mapping");
        }
        validate_yaml(tree, root);
        tree.resolve();
        validate_resolved_yaml(root);
        const auto value = scenario::value_from_yaml(root);
        return scenario::v2::parse_shared_definitions(value);
    } catch (const ScenarioLoadError& error) {
        throw ScenarioLoadError(
            error.kind(),
            "shared definitions (" + path_to_utf8(shared_path) + "): " + error.what()
        );
    } catch (const std::exception& error) {
        throw ScenarioLoadError(
            ScenarioErrorKind::schema,
            "shared definitions (" + path_to_utf8(shared_path) + "): " + error.what()
        );
    }
}

std::chrono::nanoseconds parse_duration(const ryml::ConstNodeRef& node, std::string_view field) {
    static const std::regex pattern{R"(^(\d+(?:\.\d+)?)(ms|s)$)"};
    const std::string text = as_string(node, field);
    std::smatch match;
    if (!std::regex_match(text, match, pattern)) {
        schema_error(std::string(field) + " must be a duration like '500ms' or '3s'");
    }
    const double amount = std::stod(match[1].str());
    const std::string unit = match[2].str();
    const double nanoseconds = amount * (unit == "s" ? 1'000'000'000.0 : 1'000'000.0);
    if (!std::isfinite(nanoseconds) || nanoseconds < 0.0
        || nanoseconds >= static_cast<double>((std::numeric_limits<std::int64_t>::max)())) {
        schema_error(std::string(field) + " duration is invalid");
    }
    return std::chrono::nanoseconds{static_cast<std::int64_t>(nanoseconds)};
}

std::optional<Region> parse_roi(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context
) {
    if (node.invalid() || is_null(node)) {
        return std::nullopt;
    }
    const auto mapping = require_map(node, field);
    check_keys(mapping, field, scenario_yaml::roi_fields);
    const auto coordinate = [&](std::string_view key) {
        const auto value = child(mapping, key);
        return as_integer(value, context.setting_path(value, std::string(field) + "." + std::string(key)));
    };
    Region region{coordinate("x"), coordinate("y"), coordinate("width"), coordinate("height")};
    if (!region.valid()) {
        schema_error(std::string(field) + " must be non-negative with positive dimensions");
    }
    return region;
}

cv::Mat read_reference(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context,
    const std::optional<Region>& roi
) {
    std::filesystem::path path = path_from_utf8(as_string(node, field));
    if (path.is_relative()) {
        path = context.base_directory / path;
    }
    std::ifstream stream{path, std::ios::binary};
    if (!stream) {
        schema_error(std::string(field) + " could not be opened: " + path_to_utf8(path));
    }
    std::vector<unsigned char> bytes(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>()
    );
    if (bytes.empty()) {
        schema_error(std::string(field) + " is empty: " + path_to_utf8(path));
    }
    cv::Mat image = cv::imdecode(bytes, cv::IMREAD_UNCHANGED);
    if (image.empty()) {
        schema_error(
            std::string(field) + " could not be read as an image: " + path_to_utf8(path)
        );
    }
    if (context.reference_resize) {
        const auto& resize = *context.reference_resize;
        const auto size = roi ? OutputSize{roi->width, roi->height} : resize.output_size;
        image = FrameNormalizer{std::nullopt, size, resize.interpolation}.normalize(image);
    }
    return image;
}

DetectorPtr parse_detector(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context
);

ConditionPtr parse_condition(
    const ryml::ConstNodeRef& node,
    const std::string& path,
    const LoadContext& context,
    std::size_t depth
);

ConditionPtr load_condition(
    ryml::ConstNodeRef node,
    const std::string& path,
    const LoadContext& context
) {
    if (!scenario_yaml::uses_inheritance(node)) {
        return parse_condition(node, path, context, 0);
    }
    const ResolvedCondition resolved{node, path};
    LoadContext inherited_context = context;
    inherited_context.inheritance = &resolved;
    return parse_condition(resolved.root(), path, inherited_context, 0);
}

std::vector<ConditionPtr> parse_condition_list(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context,
    std::size_t depth
) {
    std::vector<ConditionPtr> result;
    for (const auto& item : as_list(node, field)) {
        result.push_back(parse_condition(
            item,
            std::string(field) + "[" + std::to_string(result.size()) + "]",
            context,
            depth
        ));
    }
    return result;
}

DetectorPtr parse_detector(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context
) try {
    const auto mapping = require_map(node, field);
    const auto path_for = [&](std::string_view key) {
        return context.setting_path(child(mapping, key), std::string(field) + "." + std::string(key));
    };
    if (child(mapping, "type").invalid()) {
        schema_error(std::string(field) + ".type is missing");
    }
    const std::string type = as_string(child(mapping, "type"), std::string(field) + ".type");
    if (type == "template_match") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<TemplateMatchDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            roi
        );
    }
    if (type == "mean_absolute_similarity") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<MeanAbsoluteSimilarityDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            roi
        );
    }
    if (type == "root_mean_square_similarity") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        const auto reference = child(mapping, "reference");
        const auto reference_field = path_for("reference");
        auto key = std::pair{as_string(reference, reference_field), detail::region_key(roi)};
        // Resize and base directory are fixed for this load. Conditions keep their own state.
        if (const auto found = context.rms_detectors.find(key); found != context.rms_detectors.end()) {
            return found->second;
        }
        auto detector = std::make_shared<RootMeanSquareSimilarityDetector>(
            read_reference(reference, reference_field, context, roi), roi);
        return context.rms_detectors.emplace(std::move(key), std::move(detector)).first->second;
    }
    if (type == "histogram_similarity") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<HistogramSimilarityDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            roi
        );
    }
    if (type == "perceptual_hash_similarity") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<PerceptualHashSimilarityDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            roi
        );
    }
    if (type == "difference_hash_similarity") {
        check_keys(mapping, field, {"type", "reference"}, {"hash_size", "roi"});
        const int hash_size = !child(mapping, "hash_size").invalid()
            ? as_integer(child(mapping, "hash_size"), path_for("hash_size"))
            : 8;
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<DifferenceHashSimilarityDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            hash_size,
            roi
        );
    }
    if (type == "phase_correlation") {
        check_keys(mapping, field, {"type", "reference"}, {"roi"});
        const auto roi = parse_roi(child(mapping, "roi"), path_for("roi"), context);
        return std::make_shared<PhaseCorrelationDetector>(
            read_reference(child(mapping, "reference"), path_for("reference"), context, roi),
            roi
        );
    }
    if (type == "mean_brightness") {
        check_keys(mapping, field, {"type"}, {"roi"});
        return std::make_shared<MeanBrightnessDetector>(
            parse_roi(child(mapping, "roi"), path_for("roi"), context)
        );
    }
    if (type == "color_range") {
        check_keys(mapping, field, {"type", "lower", "upper"}, {"roi"});
        const auto parse_bounds = [&](const ryml::ConstNodeRef& value, std::string_view bound_field) {
            std::vector<double> result;
            for (const auto& item : as_list(value, bound_field)) {
                result.push_back(as_number(item, bound_field));
            }
            return result;
        };
        return std::make_shared<ColorRangeDetector>(
            parse_bounds(child(mapping, "lower"), path_for("lower")),
            parse_bounds(child(mapping, "upper"), path_for("upper")),
            parse_roi(child(mapping, "roi"), path_for("roi"), context)
        );
    }
    schema_error(std::string(field) + ".type is an unsupported detector type: " + type);
} catch (const ScenarioLoadError&) {
    throw;
} catch (const std::exception& error) {
    schema_error(std::string(field) + ": " + error.what());
}

ConditionPtr parse_condition(
    const ryml::ConstNodeRef& node,
    const std::string& path,
    const LoadContext& context,
    std::size_t depth
) try {
    if (context.budget != nullptr) {
        check_traversal_budget(*context.budget, depth, "scenario condition");
    }
    const auto field = context.setting_path(node, path);
    const auto mapping = require_map(node, field);
    const auto path_for = [&](std::string_view key) {
        return context.setting_path(child(mapping, key), field + "." + std::string(key));
    };
    if (child(mapping, "type").invalid()) {
        schema_error(std::string(field) + ".type is missing");
    }
    const std::string type = as_string(child(mapping, "type"), std::string(field) + ".type");
    if (type == "detected") {
        check_keys(mapping, field, {"type", "minimum_score", "detector"});
        return std::make_shared<DetectedCondition>(
            parse_detector(child(mapping, "detector"), path_for("detector"), context),
            as_number(child(mapping, "minimum_score"), path_for("minimum_score"))
        );
    }
    if (type == "all") {
        check_keys(mapping, field, {"type", "conditions"});
        return std::make_shared<AllCondition>(
            parse_condition_list(
                child(mapping, "conditions"),
                path + ".conditions",
                context,
                depth + 1
            )
        );
    }
    if (type == "any") {
        check_keys(mapping, field, {"type", "conditions"});
        return std::make_shared<AnyCondition>(
            parse_condition_list(
                child(mapping, "conditions"),
                path + ".conditions",
                context,
                depth + 1
            )
        );
    }
    if (type == "not") {
        check_keys(mapping, field, {"type", "condition"});
        return std::make_shared<NotCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            )
        );
    }
    if (type == "rising_edge") {
        check_keys(mapping, field, {"type", "condition"});
        return std::make_shared<RisingEdgeCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            )
        );
    }
    if (type == "falling_edge") {
        check_keys(mapping, field, {"type", "condition"});
        return std::make_shared<FallingEdgeCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            )
        );
    }
    if (type == "once") {
        check_keys(mapping, field, {"type", "condition"});
        return std::make_shared<OnceCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            )
        );
    }
    if (type == "elapsed") {
        check_keys(mapping, field, {"type", "duration"});
        return std::make_shared<ElapsedCondition>(
            parse_duration(child(mapping, "duration"), path_for("duration"))
        );
    }
    if (type == "hold") {
        check_keys(mapping, field, {"type", "duration", "condition"});
        return std::make_shared<HoldCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            ),
            parse_duration(child(mapping, "duration"), path_for("duration"))
        );
    }
    if (type == "nth") {
        check_keys(mapping, field, {"type", "count", "condition"});
        return std::make_shared<NthCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            ),
            as_integer(child(mapping, "count"), path_for("count"))
        );
    }
    if (type == "reset_when") {
        check_keys(mapping, field, {"type", "condition", "reset_condition"});
        return std::make_shared<ResetWhenCondition>(
            parse_condition(
                child(mapping, "condition"),
                path + ".condition",
                context,
                depth + 1
            ),
            parse_condition(
                child(mapping, "reset_condition"),
                path + ".reset_condition",
                context,
                depth + 1
            )
        );
    }
    if (type == "then") {
        check_keys(mapping, field, {"type", "conditions"}, {"within"});
        std::optional<std::chrono::nanoseconds> within;
        if (!child(mapping, "within").invalid()) {
            within = parse_duration(child(mapping, "within"), path_for("within"));
        }
        return std::make_shared<ThenCondition>(
            parse_condition_list(
                child(mapping, "conditions"),
                path + ".conditions",
                context,
                depth + 1
            ),
            within
        );
    }
    schema_error(field + ".type is an unsupported condition type: " + type);
} catch (const ScenarioLoadError&) {
    throw;
} catch (const std::exception& error) {
    schema_error(context.setting_path(node, path) + ": " + error.what());
}

std::shared_ptr<Rule> parse_rule(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context
) {
    const auto mapping = require_map(node, field);
    check_keys(mapping, field, {"condition", "action"});
    const auto action_name = as_string(child(mapping, "action"), std::string(field) + ".action");
    const auto action = parse_action(action_name);
    if (!action.has_value()) {
        schema_error("unsupported action operation: " + action_name);
    }
    return std::make_shared<Rule>(
        load_condition(child(mapping, "condition"), std::string(field) + ".condition", context),
        Action{*action}
    );
}

ScenarioRulePtr parse_scenario_rule(
    const ryml::ConstNodeRef& node,
    std::string_view field,
    const LoadContext& context
) {
    const auto mapping = require_map(node, field);
    if (!child(mapping, "sequence").invalid()) {
        check_keys(mapping, field, {"sequence"});
        const auto items = as_list(child(mapping, "sequence"), std::string(field) + ".sequence");
        if (items.empty()) {
            schema_error("rule.sequence must not be empty");
        }
        std::vector<std::shared_ptr<Rule>> rules;
        for (const auto& item : items) {
            rules.push_back(parse_rule(
                item, std::string(field) + ".sequence[" + std::to_string(rules.size()) + "]", context
            ));
        }
        return std::make_shared<RuleSequence>(std::move(rules));
    }
    return parse_rule(node, field, context);
}

std::vector<std::optional<std::vector<ScenarioRulePtr>>> parse_splits(
    const ryml::ConstNodeRef& node,
    const LoadContext& context
) {
    std::vector<std::optional<std::vector<ScenarioRulePtr>>> splits;
    for (const auto& item : as_list(node, "splits")) {
        if (is_null(item)) {
            splits.push_back(std::nullopt);
            continue;
        }
        const auto field = "splits[" + std::to_string(splits.size()) + "]";
        const auto mapping = require_map(item, field);
        check_keys(mapping, field, {"rules"});
        std::vector<ScenarioRulePtr> rules;
        for (const auto& rule_node : as_list(child(mapping, "rules"), field + ".rules")) {
            rules.push_back(parse_scenario_rule(
                rule_node, field + ".rules[" + std::to_string(rules.size()) + "]", context
            ));
        }
        splits.push_back(std::move(rules));
    }
    return splits;
}

Scenario parse_scenario(const ryml::ConstNodeRef& root, const LoadContext& context) {
    const auto mapping = require_map(root, "scenario");
    check_keys(mapping, "scenario", {"start_condition", "splits"}, {"reset_condition", "incomplete_condition"}, true);
    for (const auto key : {"extends", "overrides"}) {
        if (!child(mapping, key).invalid()) {
            schema_error(std::string("scenario.") + key + " can only be used in a Condition");
        }
    }
    Scenario scenario;
    scenario.start_condition = load_condition(child(mapping, "start_condition"), "start_condition", context);
    if (!child(mapping, "reset_condition").invalid() && !is_null(child(mapping, "reset_condition"))) {
        scenario.reset_condition =
            load_condition(child(mapping, "reset_condition"), "reset_condition", context);
    }
    if (!child(mapping, "incomplete_condition").invalid() && !is_null(child(mapping, "incomplete_condition"))) {
        scenario.incomplete_condition =
            load_condition(child(mapping, "incomplete_condition"), "incomplete_condition", context);
    }
    scenario.splits = parse_splits(child(mapping, "splits"), context);
    return scenario;
}

}  // namespace

LoadedScenario load_scenario(
    const std::filesystem::path& path,
    std::optional<ReferenceResizeOptions> reference_resize
) {
    const std::string extension = lower_extension(path);
    if (extension == ".py") {
        throw ScenarioLoadError(
            ScenarioErrorKind::unsupported_python,
            "Python scenario modules are no longer supported. Convert this scenario to YAML: " +
                path_to_utf8(path)
        );
    }
    if (extension != ".yaml" && extension != ".yml") {
        throw ScenarioLoadError(
            ScenarioErrorKind::schema,
            "scenario must be a .yaml or .yml file: " + path_to_utf8(path)
        );
    }

    const std::string source = read_source_file(path, "scenario file");
    // Parser and Tree own their callbacks. Never change ryml's global handlers.
    const auto callbacks = yaml_callbacks();
    ryml::Tree tree{callbacks};
    ryml::EventHandlerTree handler{callbacks};
    ryml::Parser parser{&handler};
    const auto filename = path_to_utf8(path);
    ryml::parse_in_arena(&parser, ryml::csubstr{filename.data(), filename.size()},
                        ryml::csubstr{source.data(), source.size()}, &tree);
    ryml::ConstNodeRef root = first_document_root(tree, "scenario");
    validate_yaml(tree, root);
    tree.resolve();
    validate_resolved_yaml(root);

    try {
        RmsDetectors rms_detectors;
        scenario::TraversalBudget traversal_budget;
        LoadContext context{
            path.parent_path(),
            reference_resize,
            rms_detectors,
            nullptr,
            &traversal_budget,
        };
        const auto schema_version = scenario_yaml::child(root, "schema_version");
        const auto shared_definitions = scenario_yaml::child(root, "shared_definitions");
        if (schema_version.invalid() && !shared_definitions.invalid()) {
            schema_error("shared_definitions requires schema_version: 2");
        }
        if (!schema_version.invalid()) {
            const auto version = as_string(schema_version, "schema_version");
            if (version != "2") {
                schema_error("unsupported schema_version: " + version);
            }
            const auto document_value = scenario::value_from_yaml(root);
            auto document = scenario::v2::parse_document(document_value);
            if (document.shared_definitions) {
                document.external_definitions = load_shared_definitions(
                    path.parent_path(),
                    *document.shared_definitions
                );
            }
            scenario::v2::validate_document(document);
            const auto normalized = scenario::v2::normalize_scenario(document);
            ryml::Tree normalized_tree;
            ryml::NodeRef normalized_root = normalized_tree.rootref();
            normalized_root.set_map();
            scenario::write_yaml_value(normalized_root, normalized);
            return LoadedScenario{
                parse_scenario(normalized_tree.crootref(), context),
                path
            };
        }
        return LoadedScenario{parse_scenario(root, context), path};
    } catch (const ScenarioLoadError&) {
        throw;
    } catch (const std::exception& error) {
        throw ScenarioLoadError(ScenarioErrorKind::schema, error.what());
    }
}

}  // namespace divergencesplitter
