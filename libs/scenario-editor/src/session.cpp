#include "divergencesplitter/scenario/editor/document.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "divergencesplitter/scenario/editor/workspace.hpp"
#include "editor_detail.hpp"
#include "shared_definitions.hpp"

namespace divergencesplitter::scenario_editor {
namespace {

constexpr std::size_t max_undo_steps = 256;

std::filesystem::path normalized_absolute_path(const std::filesystem::path& path) {
    std::error_code error;
    auto absolute = std::filesystem::absolute(path, error);
    if (error) {
        return path.lexically_normal();
    }
    const auto canonical = std::filesystem::weakly_canonical(absolute, error);
    return error ? absolute.lexically_normal() : canonical;
}

bool is_workspace_relative(const std::filesystem::path& relative) {
    if (relative.empty() || relative.is_absolute() || relative.has_root_name()
        || relative.has_root_directory()) {
        return false;
    }
    for (const auto& part : relative) {
        if (part == "..") {
            return false;
        }
    }
    return true;
}

std::filesystem::path normalized_directory(const std::filesystem::path& directory) {
    return normalized_absolute_path(directory.empty() ? std::filesystem::path{"."} : directory);
}

std::filesystem::path resolved_shared_definitions_path(
    const std::string& reference,
    const std::filesystem::path& scenario_directory
) {
    auto path = path_from_utf8(reference);
    if (path.is_relative()) {
        path = normalized_directory(scenario_directory) / path;
    }
    return normalized_absolute_path(path);
}

bool refers_to_same_shared_definitions_file(
    const std::filesystem::path& left,
    const std::filesystem::path& right
) {
    std::error_code error;
    const bool equivalent = std::filesystem::equivalent(left, right, error);
    return error ? left == right : equivalent;
}

bool references_same_shared_definitions_file(
    const std::string& left,
    const std::string& right,
    const std::filesystem::path& scenario_directory
) {
    return refers_to_same_shared_definitions_file(
        resolved_shared_definitions_path(left, scenario_directory),
        resolved_shared_definitions_path(right, scenario_directory)
    );
}

std::string rebased_shared_definitions_reference(
    const std::string& reference,
    const std::filesystem::path& source_directory,
    const std::filesystem::path& destination_directory
) {
    const auto target = resolved_shared_definitions_path(reference, source_directory);
    const auto destination_target = resolved_shared_definitions_path(
        reference,
        destination_directory
    );
    if (refers_to_same_shared_definitions_file(target, destination_target)) {
        return reference;
    }
    const auto relative = target.lexically_relative(normalized_directory(destination_directory));
    if (!relative.empty() && !relative.is_absolute() && !relative.has_root_name()
        && !relative.has_root_directory()) {
        const auto generic = relative.generic_u8string();
        return std::string{generic.begin(), generic.end()};
    }
    return path_to_utf8(target);
}

std::string shared_definitions_reference(
    const EditorSession& session,
    const std::filesystem::path& selected_path
) {
    const auto target = normalized_absolute_path(selected_path);
    const auto workspace_root = !session.workspace_root.empty()
        ? session.workspace_root
        : session.path.parent_path();
    if (!workspace_root.empty()) {
        const auto root = normalized_absolute_path(workspace_root);
        const auto relative = target.lexically_relative(root);
        if (is_workspace_relative(relative)) {
            const auto generic = relative.generic_u8string();
            return std::string{generic.begin(), generic.end()};
        }
    }
    return path_to_utf8(target);
}

void commit_document(EditorSession& session, ScenarioDocument next) {
    if (session.undo_stack.size() >= max_undo_steps) {
        session.undo_stack.erase(session.undo_stack.begin());
    }
    session.undo_stack.push_back(std::move(session.document));
    session.document = std::move(next);
    session.redo_stack.clear();
    session.dirty = true;
}

std::uint64_t next_split_id_for(const EditorSession& session) {
    std::uint64_t next = session.next_split_id == 0 ? 1 : session.next_split_id;
    const auto consider = [&](const ScenarioDocument& document) {
        if (document.split_ids.size() == document.splits.size()) {
            for (const auto id : document.split_ids) {
                if (id >= next) {
                    next = id + 1;
                }
            }
        } else if (document.splits.size() >= next) {
            next = static_cast<std::uint64_t>(document.splits.size()) + 1;
        }
    };
    consider(session.document);
    for (const auto& document : session.undo_stack) {
        consider(document);
    }
    for (const auto& document : session.redo_stack) {
        consider(document);
    }
    return next;
}

bool uses_refreshed_shared_definitions(
    const ScenarioDocument& document,
    const ScenarioDocument& refreshed,
    const std::filesystem::path& scenario_directory
) {
    return document.shared_definitions.has_value()
        && refreshed.shared_definitions.has_value()
        && references_same_shared_definitions_file(
            *document.shared_definitions,
            *refreshed.shared_definitions,
            scenario_directory
        );
}

bool retains_history_snapshot(
    ScenarioDocument& document,
    const ScenarioDocument& refreshed,
    const std::filesystem::path& scenario_directory
) {
    if (uses_refreshed_shared_definitions(document, refreshed, scenario_directory)) {
        document.external_definitions = refreshed.external_definitions;
    }
    try {
        validate_scenario_document(document);
        return true;
    } catch (const ScenarioEditorError&) {
        return false;
    }
}

void retain_compatible_history(
    std::vector<ScenarioDocument>& history,
    const ScenarioDocument& refreshed,
    const std::filesystem::path& source_directory,
    const std::filesystem::path& destination_directory
) {
    std::size_t kept = 0;
    for (std::size_t index = 0; index < history.size(); ++index) {
        if (!retains_history_snapshot(history[index], refreshed, source_directory)) {
            continue;
        }
        if (kept != index) {
            history[kept] = std::move(history[index]);
        }
        ++kept;
    }
    history.resize(kept);
    for (auto& document : history) {
        if (document.shared_definitions && !document.shared_definitions->empty()) {
            document.shared_definitions = rebased_shared_definitions_reference(
                *document.shared_definitions,
                source_directory,
                destination_directory
            );
        }
    }
}

void validate_asset_references(
    const ScenarioDocument& document,
    const ScenarioWorkspace& workspace
) {
    const auto scan = [&](const auto& self, const Value& value) -> void {
        if (value.is_mapping()) {
            for (const auto& [key, item] : value.mapping) {
                if (key == "reference" && item.is_scalar()) {
                    try {
                        const auto path = workspace.resolve_asset_reference(item.scalar);
                        std::error_code error;
                        if (!std::filesystem::is_regular_file(path, error) || error) {
                            throw ScenarioEditorError(
                                "referenced image was not found: " + item.scalar
                            );
                        }
                    } catch (const ScenarioEditorError& error) {
                        throw ScenarioEditorError(
                            "invalid image reference '" + item.scalar + "': " + error.what()
                        );
                    }
                } else {
                    self(self, item);
                }
            }
            return;
        }
        if (value.is_sequence()) {
            for (const auto& item : value.sequence) {
                self(self, item);
            }
        }
    };

    const auto definitions = effective_definitions(document);
    for (const auto& definition : document.definitions.conditions) {
        scan(
            scan,
            scenario::v2::resolve_condition(
                definitions,
                Value::make_mapping({{"use", Value::make_scalar(definition.name)}})
            )
        );
    }
    for (const auto& definition : document.definitions.detectors) {
        scan(
            scan,
            scenario::v2::resolve_detector(
                definitions,
                Value::make_mapping({{"use", Value::make_scalar(definition.name)}})
            )
        );
    }
    for (const auto& definition : document.external_definitions.conditions) {
        scan(
            scan,
            scenario::v2::resolve_condition(
                document.external_definitions,
                Value::make_mapping({{"use", Value::make_scalar(definition.name)}})
            )
        );
    }
    for (const auto& definition : document.external_definitions.detectors) {
        scan(
            scan,
            scenario::v2::resolve_detector(
                document.external_definitions,
                Value::make_mapping({{"use", Value::make_scalar(definition.name)}})
            )
        );
    }
    const auto scan_usage = [&](const std::optional<ConditionUsage>& usage) {
        if (usage) {
            scan(scan, resolved_condition(document, usage->value));
        }
    };
    scan_usage(document.start_condition);
    scan_usage(document.reset_condition);
    scan_usage(document.incomplete_condition);
    for (const auto& split : document.splits) {
        if (!split) {
            continue;
        }
        for (const auto& rule : split->rules) {
            if (rule.sequence) {
                for (const auto& step : rule.sequence_rules) {
                    scan(scan, resolved_condition(document, step.condition.value));
                }
            } else {
                scan(scan, resolved_condition(document, rule.rule.condition.value));
            }
        }
    }
}

}  // namespace

EditorSession new_editor_session(std::filesystem::path workspace_root) {
    EditorSession session;
    session.workspace_root = std::move(workspace_root);
    if (!session.workspace_root.empty()) {
        session.shared_definitions_base = normalized_directory(session.workspace_root);
    }
    session.document.start_condition = ConditionUsage{
        Value::make_mapping({
            {"type", Value::make_scalar("elapsed")},
            {"duration", Value::make_scalar("2s")},
        })
    };
    return session;
}

EditorSession open_editor_session(
    const std::filesystem::path& path,
    std::filesystem::path workspace_root
) {
    EditorSession session;
    session.document = load_scenario_document(path);
    session.next_split_id = next_split_id_for(session);
    session.path = path;
    session.workspace_root = std::move(workspace_root);
    session.shared_definitions_base = normalized_directory(path.parent_path());
    return session;
}

void apply_editor_command(EditorSession& session, const nlohmann::json& command) {
    if (!command.is_object() || !command.contains("type") || !command["type"].is_string()) {
        throw ScenarioEditorError("editor command must have a type");
    }
    const std::string type = command["type"].get<std::string>();
    if (type == "undo") {
        undo_editor(session);
        return;
    }
    if (type == "redo") {
        redo_editor(session);
        return;
    }
    const std::optional<std::uint64_t> allocated_split_id =
        type == "add_split"
            ? std::optional<std::uint64_t>{next_split_id_for(session)}
            : std::nullopt;
    ScenarioDocument next = session.document;
    detail::mutate_document(next, command, allocated_split_id);
    validate_scenario_document(next);
    commit_document(session, std::move(next));
    if (allocated_split_id) {
        session.next_split_id = *allocated_split_id + 1;
    }
}

void set_shared_definitions(
    EditorSession& session,
    const std::filesystem::path& selected_path
) {
    const auto target = normalized_absolute_path(selected_path);
    const auto reference = shared_definitions_reference(session, target);
    if (session.shared_definitions_base.empty()
        && path_from_utf8(reference).is_relative()) {
        session.shared_definitions_base = normalized_directory(
            !session.workspace_root.empty()
                ? session.workspace_root
                : session.path.parent_path()
        );
    }
    ScenarioDocument next = session.document;
    next.shared_definitions = reference;
    next.external_definitions = detail::load_shared_definitions_file(target);
    validate_scenario_document(next);
    commit_document(session, std::move(next));
}

void clear_shared_definitions(EditorSession& session) {
    if (!session.document.shared_definitions) {
        return;
    }
    ScenarioDocument next = session.document;
    next.shared_definitions.reset();
    next.external_definitions = {};
    validate_scenario_document(next);
    commit_document(session, std::move(next));
}

void undo_editor(EditorSession& session) {
    if (session.undo_stack.empty()) {
        throw ScenarioEditorError("nothing to undo");
    }
    session.redo_stack.push_back(std::move(session.document));
    session.document = std::move(session.undo_stack.back());
    session.undo_stack.pop_back();
    session.dirty = true;
}

void redo_editor(EditorSession& session) {
    if (session.redo_stack.empty()) {
        throw ScenarioEditorError("nothing to redo");
    }
    session.undo_stack.push_back(std::move(session.document));
    session.document = std::move(session.redo_stack.back());
    session.redo_stack.pop_back();
    session.dirty = true;
}

void save_editor_session(EditorSession& session, const std::filesystem::path& path) {
    std::optional<ScenarioWorkspace> workspace;
    if (!session.workspace_root.empty()) {
        workspace.emplace();
        workspace->open(session.workspace_root);
        workspace->validate_scenario_destination(path);
    }
    const auto destination_directory = normalized_directory(path.parent_path());
    auto shared_definitions_directory = session.shared_definitions_base;
    if (shared_definitions_directory.empty() && !session.path.empty()) {
        shared_definitions_directory = normalized_directory(session.path.parent_path());
    }
    if (shared_definitions_directory.empty() && !session.workspace_root.empty()) {
        shared_definitions_directory = normalized_directory(session.workspace_root);
    }
    if (shared_definitions_directory.empty()) {
        shared_definitions_directory = destination_directory;
    }
    const ScenarioDocument current = detail::prepare_scenario_document_for_save(
        session.document,
        path,
        shared_definitions_directory
    );
    if (workspace) {
        validate_asset_references(current, *workspace);
    }
    detail::save_prepared_scenario_document(current, path);
    session.document = current;
    retain_compatible_history(
        session.undo_stack,
        current,
        shared_definitions_directory,
        destination_directory
    );
    retain_compatible_history(
        session.redo_stack,
        current,
        shared_definitions_directory,
        destination_directory
    );
    session.path = path;
    session.shared_definitions_base = destination_directory;
    session.dirty = false;
}

}  // namespace divergencesplitter::scenario_editor
