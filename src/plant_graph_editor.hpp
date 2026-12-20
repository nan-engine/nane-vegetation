#pragma once

#include "vegetation_generator.hpp"

#include <imgui.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace nane {

class PlantGraphEditor final {
public:
    void reset() noexcept;
    bool edit(VegetationRecipe& recipe, const nlohmann::json& args);
    void reveal_source(unsigned id) noexcept;
    void draw_canvas(VegetationRecipe& recipe);
    void draw_inspector(VegetationRecipe& recipe, const VegetationOptimizationReport& report, bool up_to_date);
    [[nodiscard]] nlohmann::json state() const;
    [[nodiscard]] bool take_change() noexcept;
    [[nodiscard]] bool take_new_document() noexcept;
    [[nodiscard]] const std::string& error() const noexcept { return error_; }
    [[nodiscard]] bool can_undo() const noexcept { return !undo_.empty(); }
    [[nodiscard]] bool can_redo() const noexcept { return !redo_.empty(); }
    bool show_graph = true;
    bool show_inspector = true;

private:
    struct Snapshot {
        std::optional<PlantGraph> graph;
        unsigned selection{};
    };
    using History = std::vector<Snapshot>;
    static void push(History& stack, const VegetationRecipe& recipe, unsigned selected);
    void remember(const VegetationRecipe& recipe, ImGuiID gesture = 0);
    void ensure_selection(const PlantGraph& graph);
    void draw_add_menu(VegetationRecipe& recipe);
    History undo_, redo_;
    // Kept across document changes. Nodes own their parameters and are
    // stored parent first, with no pointers into a previous recipe.
    std::vector<GrowthNode> copied_branch_;
    unsigned selected_{}, moving_{}, linking_{};
    unsigned active_knot_{};
    ImVec2 pan_{}, drag_start_{}, initial_position_{}, canvas_size_{};
    float zoom_ = 1.F;
    bool fit_ = true, changed_ = false, new_document_ = false, drag_snapshot_ = false, reveal_ = false;
    ImGuiID gesture_{};
    std::string error_;
};
} // namespace nane
