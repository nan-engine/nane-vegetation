#pragma once

#include "plant_graph.hpp"

#include <glm/vec3.hpp>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace nane {

inline constexpr std::uint32_t planting_site = UINT32_MAX;
inline constexpr std::size_t max_axis_samples = 33;

struct PlantSite {
    glm::vec3 point{};
    std::uint32_t seed{};
};

struct PlantAxis {
    std::array<glm::vec3, max_axis_samples> points{};
    std::array<float, max_axis_samples> radii{};
    std::uint32_t segments{}, node{}, parent = planting_site;
    std::uint32_t seed{};
    float azimuth{}, length{}, parent_t{}, rank{};
    float order{};
};

struct PlantSpray {
    std::uint32_t node{}, seed{}, parent = planting_site;
    glm::vec3 base{}, direction{};
    float length{}, width{}, rank{}, order{}, parent_t{};
    bool dry{};
};

struct PlantSkeleton {
    std::vector<PlantAxis> axes;
    std::vector<PlantSpray> sprays;
};

// The graph creates one immutable skeleton. Each mesh level samples it without
// advancing a shared RNG or recursively growing another plant.
[[nodiscard]] bool grow_plant(const VegetationRecipe& recipe, std::span<const PlantSite> sites,
                              PlantSkeleton& result, std::string& error);

struct AxisStrip {
    std::array<glm::vec3, max_axis_samples> points{};
    std::array<float, max_axis_samples> radii{};
    std::array<float, max_axis_samples> t{};
    std::uint32_t size{}, sides{};

    [[nodiscard]] glm::vec3 sample(float at) const noexcept;
};

struct BranchCollar {
    glm::vec3 parent_tangent{};
    float radius{}, strength{};
};

[[nodiscard]] BranchCollar shape_branch_collar(const PlantGraph& graph, const PlantSkeleton& skeleton,
    std::span<AxisStrip> strips, unsigned index, unsigned lod, float size);

[[nodiscard]] std::vector<unsigned> rank_bare_branches(const PlantGraph& graph, const PlantSkeleton& skeleton);
void support_forks(const PlantGraph& graph, const PlantSkeleton& skeleton, std::span<AxisStrip> strips);
// Pass zero for LOD0 to measure the reference, then reuse it for lower levels.
[[nodiscard]] float preserve_branch_coverage(const PlantGraph& graph, const PlantSkeleton& skeleton,
    std::span<AxisStrip> strips, float size, float reference);
[[nodiscard]] AxisStrip sample_plant_axis(const VegetationRecipe& recipe, const PlantAxis& axis,
    std::uint32_t lod, bool leafless, glm::vec3 translation, bool preserve);

} // namespace nane
