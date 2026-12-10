#pragma once

#include <cstddef>
#include <functional>
#include <set>
#include <vector>

#include <ryml/ryml.hpp>

#include "divergencesplitter/scenario/limits.hpp"

namespace divergencesplitter::scenario {

// RapidYAML 0.16.0 implements Tree::remove() by recursively releasing the
// node's children. A later YAML document is discarded before traversal limits
// apply, so bound that work with an explicit work list instead of recursing
// into an arbitrarily deep subtree.
inline void remove_yaml_subtree_iteratively(ryml::Tree& tree, ryml::id_type root) {
    std::vector<ryml::id_type> pending{root};
    std::vector<ryml::id_type> nodes;
    while (!pending.empty()) {
        const auto node = pending.back();
        pending.pop_back();
        nodes.push_back(node);
        for (auto child = tree.first_child(node);
             child != ryml::NONE;
             child = tree.next_sibling(child)) {
            pending.push_back(child);
        }
    }
    // Reverse pre-order releases every descendant before its ancestor, so each
    // Tree::remove() call only sees a leaf and cannot recurse.
    for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
        tree.remove(*it);
    }
}

enum class YamlExpansionStatus {
    within_limits,
    depth_exceeded,
    node_budget_exceeded,
    cyclic_alias,
};

// RapidYAML resolves aliases by copying the anchored subtree and applies merge
// aliases by copying their mapping children. Account for those copies before
// Tree::resolve() so an alias cannot expand past the scenario limits.
template <typename TargetFor>
[[nodiscard]] YamlExpansionStatus account_yaml_alias_expansion(
    ryml::ConstNodeRef alias,
    std::size_t alias_depth,
    TraversalBudget& budget,
    TargetFor&& target_for
) {
    std::set<ryml::id_type> active_targets;
    using Account = std::function<YamlExpansionStatus(ryml::ConstNodeRef, std::size_t)>;
    Account account_target;
    Account account_node;

    const auto merge_destination_depth = [](ryml::ConstNodeRef node, std::size_t depth) {
        if (node.has_key() && node.key() == "<<") {
            return depth;
        }
        const auto parent = node.parent();
        if (!parent.invalid() && parent.is_seq() && parent.has_key()
            && parent.key() == "<<") {
            return depth == 0 ? 0 : depth - 1;
        }
        return depth;
    };

    account_target = [&](ryml::ConstNodeRef target, std::size_t depth) {
        // Key anchors are recorded as invalid nodes because they denote scalar
        // keys rather than the mapping value that owns the anchor.
        if (target.invalid()) {
            return YamlExpansionStatus::within_limits;
        }
        if (!active_targets.insert(target.id()).second) {
            return YamlExpansionStatus::cyclic_alias;
        }

        YamlExpansionStatus status = YamlExpansionStatus::within_limits;
        if (target.is_val_ref()) {
            const auto nested_target = target_for(target, target.val_ref());
            status = account_target(nested_target, depth);
        } else {
            for (const auto child : target.children()) {
                status = account_node(child, depth);
                if (status != YamlExpansionStatus::within_limits) {
                    break;
                }
            }
        }

        active_targets.erase(target.id());
        return status;
    };

    account_node = [&](ryml::ConstNodeRef node, std::size_t depth) {
        const auto status = budget.consume(depth);
        if (status == TraversalBudget::Status::depth_exceeded) {
            return YamlExpansionStatus::depth_exceeded;
        }
        if (status == TraversalBudget::Status::node_budget_exceeded) {
            return YamlExpansionStatus::node_budget_exceeded;
        }

        if (node.is_val_ref()) {
            const auto target = target_for(node, node.val_ref());
            const auto parent = node.parent();
            const bool merge = (node.has_key() && node.key() == "<<")
                || (!parent.invalid() && parent.is_seq() && parent.has_key()
                    && parent.key() == "<<");
            const std::size_t child_depth = merge
                ? merge_destination_depth(node, depth)
                : depth + 1;
            return account_target(target, child_depth);
        }

        for (const auto child : node.children()) {
            const auto child_status = account_node(child, depth + 1);
            if (child_status != YamlExpansionStatus::within_limits) {
                return child_status;
            }
        }
        return YamlExpansionStatus::within_limits;
    };

    const auto parent = alias.parent();
    const bool merge = (alias.has_key() && alias.key() == "<<")
        || (!parent.invalid() && parent.is_seq() && parent.has_key()
            && parent.key() == "<<");
    const std::size_t child_depth = merge
        ? merge_destination_depth(alias, alias_depth)
        : alias_depth + 1;
    return account_target(target_for(alias, alias.val_ref()), child_depth);
}

}  // namespace divergencesplitter::scenario
