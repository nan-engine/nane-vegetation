#pragma once

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nane {

struct VegetationRecipe;

enum class BotanicalSpecies : std::uint8_t {
    hazel_shrub, arid_scrub, silver_birch, ancient_oak, sugar_maple, nordic_pine, alpine_spruce,
    coconut_palm, date_palm, woodland_fern, wetland_reed, fescue_grass, steppe_grass,
    weeping_willow, flowering_cherry
};

enum class GrowthKind : std::uint8_t { stem, branches, roots, leaves, needles, fronds, ribbons, fruit, patch, blades, mask };
enum class FruitForm : std::uint8_t { berry, cone, coconut, catkin };
enum class MaskField : std::uint8_t { noise, height, width, bend, radius, bands };
enum class Phyllotaxis : std::uint8_t { spiral, whorls, alternate, fan, radial };
enum class LengthBasis : std::uint8_t { height, canopy, parent, metres };
enum class CountSource : std::uint8_t { local, primary, whorls, fronds, clump };
enum class Season : std::uint8_t { custom, spring, summer, autumn, winter };
enum class GrowthPeriod : std::uint8_t { always, spring, summer, autumn, winter, in_leaf, dormant };

inline constexpr std::array<std::string_view, 11> growth_names{
    "stem", "branches", "roots", "leaves", "needles", "fronds", "ribbons", "fruit", "patch", "blades", "mask"};
inline constexpr std::array<std::string_view, 4> fruit_names{"berry", "cone", "coconut", "catkin"};
inline constexpr std::array<std::string_view, 6> mask_names{"noise", "height", "width", "bend", "radius", "bands"};
inline constexpr std::array<std::string_view, 5> phyllotaxis_names{"spiral", "whorls", "alternate", "fan", "radial"};
inline constexpr std::array<std::string_view, 4> basis_names{"height", "canopy", "parent", "metres"};
inline constexpr std::array<std::string_view, 5> count_names{"local", "primary", "whorls", "fronds", "clump"};
inline constexpr std::array<std::string_view, 5> season_names{"custom", "spring", "summer", "autumn", "winter"};
inline constexpr std::array<std::string_view,7> period_names{
    "always", "spring", "summer", "autumn", "winter", "in_leaf", "dormant"};
// 1..13 select a photographed botanical source. The remaining options
// rasterize a fresh twig into each atlas tile at the requested resolution.
inline constexpr unsigned custom_leaf_style = 22;
inline constexpr unsigned cattail_style = 23;
inline constexpr std::array<std::string_view,24> leaf_source_names{
    "From plant", "Birch", "Oak and maple", "Shrub", "Needles", "Palm", "Tree fern",
    "Elephant ear", "Sword fern", "Maidenhair", "Fig", "Bird's nest", "Coconut", "Lace fern",
    "Grow birch", "Grow oak", "Grow maple", "Grow pine", "Grow spruce", "Grow willow",
    "Grow blossoms", "Grow seed spikes", "Shape a leaf", "Grow cattail"};
inline constexpr bool frond_style(unsigned style) {
    return style == 0U || style == 5U || style == 6U || style == 12U || style == 13U;
}
inline constexpr bool blade_style(unsigned style) {
    return (style >= 14U && style <= 16U) || style == 19U || style == custom_leaf_style;
}
inline constexpr std::array<std::string_view, 15> botanical_names{
    "hazel", "scrub", "birch", "oak", "maple", "pine", "spruce", "coconut",
    "date", "fern", "reed", "fescue", "steppe", "willow", "cherry"};

inline constexpr std::size_t max_growth_nodes = 48;
inline constexpr std::size_t max_growth_depth = 12;
inline constexpr std::size_t max_growth_axes = 6144;
inline constexpr std::size_t max_growth_leaves = 24576;

struct LeafOutline {
    std::array<float,3> profile{.96F,.89F,.47F};
    float width_ratio = .64F;
    float lobe_depth = .16F;
    float serration = .035F;
    unsigned vein_pairs = 6;
    [[nodiscard]] float half_width(float t, float side) const noexcept;
    friend bool operator==(const LeafOutline&,const LeafOutline&) = default;
};

struct LeafSource {
    unsigned style{}, leaflets{};
    float scale = 1.F;
    float leaf_curl = 1.F, vein_contrast = 1.F, weathering = .25F;
    LeafOutline outline{};
    [[nodiscard]] bool is_fruit() const noexcept { return style >= leaf_source_names.size(); }
    [[nodiscard]] FruitForm form() const noexcept { return FruitForm(style - leaf_source_names.size()); }
    friend bool operator==(const LeafSource&, const LeafSource&) = default;
};

// Input 0 is the planting site. A producer may feed several children. Numeric
// ids, rather than array offsets, make random streams independent of layout.
struct GrowthNode {
    std::uint32_t id = 1, input = 0;
    GrowthKind kind = GrowthKind::stem;
    FruitForm fruit = FruitForm::berry;
    GrowthPeriod period = GrowthPeriod::always;
    std::string label;
    std::array<float, 2> position{};
    bool enabled = true;
    bool guide = false;
    std::uint32_t seed = 0;

    Phyllotaxis layout = Phyllotaxis::spiral;
    LengthBasis basis = LengthBasis::height;
    CountSource source = CountSource::local;
    std::uint32_t count = 1, per_whorl = 4;
    float start = 0.F, end = 1.F;
    float attachment_bias = 0.F;
    float probability = 1.F;
    float yaw = 0.F, sweep = 130.F;
    float pitch = 90.F, tip_pitch = 90.F;
    float alignment = 0.F;
    float variation = 0.18F, jitter = 0.25F;
    float length = 1.F, width = 1.F;
    std::array<float, 3> profile{1.F, 1.F, 1.F};
    std::array<float, 3> width_profile{1.F, 1.F, 1.F};
    // Cubic control offsets in the plane perpendicular to the initial
    // tangent, expressed as a fraction of the generated axis length.
    std::array<float, 2> curve_side{}, curve_lift{};
    float taper = 0.06F;
    float rounding = .68F, collar = .62F;
    float bend = 0.F, gravity = 0.F, noise = 0.04F;
    float twist = 0.2F, offset = 0.F;
    std::array<float,3> tropism{};
    float autumn_response = 1.F, winter_keep = 0.F, tint = 0.F;
    std::array<float,3> pigment{1.F,1.F,1.F};
    float pigment_mix = 0.F;
    std::uint32_t segments = 12, sides = 12, foliage_style = 0;
    std::uint32_t leaflets = 12;
    float leaflet_scale = 1.F;
    float leaf_curl = 1.F, vein_contrast = 1.F, weathering = .25F;
    LeafOutline outline{};
    // Patch noise is applied in the tile's rest space before LOD selection.
    float patchiness = 0.F, patch_scale = 4.F;
    MaskField mask = MaskField::noise;
    float blade_error_mm = 9.F;

    friend bool operator==(const GrowthNode&, const GrowthNode&) = default;
};

struct PlantGraph {
    BotanicalSpecies botany = BotanicalSpecies::ancient_oak;
    Season season = Season::custom;
    float snow = 0.F;
    float detail = 1.F;
    bool project_canopy = true;
    float edge_coverage = 0.F;
    std::vector<GrowthNode> nodes;

    friend bool operator==(const PlantGraph&, const PlantGraph&) = default;
};

[[nodiscard]] GrowthNode make_growth_node(GrowthKind kind, std::uint32_t id, std::uint32_t input);
[[nodiscard]] LeafSource leaf_source(const GrowthNode& n) noexcept;
[[nodiscard]] PlantGraph make_plant_graph(const VegetationRecipe& recipe, BotanicalSpecies species);
[[nodiscard]] PlantGraph make_empty_plant(const VegetationRecipe& recipe);
[[nodiscard]] PlantGraph graph_from_recipe(const VegetationRecipe& recipe);
[[nodiscard]] bool growth_link_allowed(GrowthKind child, GrowthKind parent) noexcept;
[[nodiscard]] bool is_growth_axis(GrowthKind kind) noexcept;
[[nodiscard]] bool growth_active(const GrowthNode& node, const VegetationRecipe& recipe) noexcept;
[[nodiscard]] std::uint32_t growth_count(const GrowthNode& node, const VegetationRecipe& recipe) noexcept;
[[nodiscard]] bool validate_plant_graph(const VegetationRecipe& recipe, std::string& error);
[[nodiscard]] nlohmann::json serialize_plant_graph(const PlantGraph& graph);
[[nodiscard]] bool read_plant_graph(const nlohmann::json& json, PlantGraph& graph, std::string& error);
void arrange_plant_graph(PlantGraph& graph);

} // namespace nane
