#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace divergencesplitter::scenario {

// Scenario files are authored data, so keep recursive walks bounded well below
// the process stack limit. The node budget also bounds broad documents and
// repeated definition expansion that does not increase nesting depth.
inline constexpr std::size_t max_nesting_depth = 100;
inline constexpr std::size_t max_traversal_nodes = 10'000;

class TraversalBudget {
public:
    enum class Status {
        within_limits,
        depth_exceeded,
        node_budget_exceeded,
    };

    explicit TraversalBudget(std::size_t node_budget = max_traversal_nodes) noexcept
        : node_budget_(node_budget) {}

    [[nodiscard]] Status consume(std::size_t depth) noexcept {
        if (depth >= max_nesting_depth) {
            return Status::depth_exceeded;
        }
        if (nodes_ >= node_budget_) {
            return Status::node_budget_exceeded;
        }
        ++nodes_;
        return Status::within_limits;
    }

    [[nodiscard]] std::size_t nodes() const noexcept { return nodes_; }

private:
    std::size_t node_budget_{};
    std::size_t nodes_{};
};

[[nodiscard]] inline std::string limit_message(
    TraversalBudget::Status status,
    std::string_view subject
) {
    std::string message{subject};
    if (status == TraversalBudget::Status::depth_exceeded) {
        message += " exceeds the maximum nesting depth of ";
        message += std::to_string(max_nesting_depth);
    } else {
        message += " exceeds the maximum traversal node budget of ";
        message += std::to_string(max_traversal_nodes);
    }
    return message;
}

}  // namespace divergencesplitter::scenario
