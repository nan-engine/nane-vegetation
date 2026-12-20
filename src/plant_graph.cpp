#include "vegetation_generator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace nane {
namespace {
using Json = nlohmann::json;
using Kind = GrowthKind;

struct NumberField {
    const char* name;
    float GrowthNode::*member;
    float minimum, maximum;
};

constexpr NumberField parameters[]{
    {"start", &GrowthNode::start, 0, 1}, {"end", &GrowthNode::end, 0, 1},
    {"attachment_bias", &GrowthNode::attachment_bias, -1, 1},
    {"probability", &GrowthNode::probability, 0, 1},
    {"yaw", &GrowthNode::yaw, -360, 360}, {"sweep", &GrowthNode::sweep, 0, 360},
    {"pitch", &GrowthNode::pitch, -90, 90}, {"tip_pitch", &GrowthNode::tip_pitch, -90, 90},
    {"alignment", &GrowthNode::alignment, 0, 1},
    {"leaflet_scale", &GrowthNode::leaflet_scale, .25F, 1.75F},
    {"leaf_curl", &GrowthNode::leaf_curl, 0, 2},
    {"vein_contrast", &GrowthNode::vein_contrast, 0, 2},
    {"weathering", &GrowthNode::weathering, 0, 1},
    {"variation", &GrowthNode::variation, 0, 1}, {"jitter", &GrowthNode::jitter, 0, 1},
    {"length", &GrowthNode::length, 0.001F, 40}, {"width", &GrowthNode::width, 0.001F, 4},
    {"taper", &GrowthNode::taper, 0, 1}, {"bend", &GrowthNode::bend, -1, 1},
    {"rounding", &GrowthNode::rounding, 0, 1}, {"collar", &GrowthNode::collar, 0, 1},
    {"gravity", &GrowthNode::gravity, -1, 2}, {"noise", &GrowthNode::noise, 0, .5F},
    {"twist", &GrowthNode::twist, -3.14F, 3.14F}, {"offset", &GrowthNode::offset, 0, 2},
    {"winter_keep", &GrowthNode::winter_keep, 0, 1}, {"tint", &GrowthNode::tint, -1, 1},
    {"autumn_response", &GrowthNode::autumn_response, 0, 1},
    {"pigment_mix", &GrowthNode::pigment_mix, 0, 1},
    {"patchiness", &GrowthNode::patchiness, 0, 1}, {"patch_scale", &GrowthNode::patch_scale, .25F, 32},
    {"blade_error_mm", &GrowthNode::blade_error_mm, 1, 80}
};

bool between(float v, float lo, float hi) noexcept { return v >= lo && v <= hi; }

template<class T, std::size_t N>
bool read_enum(const Json& obj, const char* key, const std::array<std::string_view,N>& names, T& value) {
    const auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (!it->is_string()) return false;
    const auto match = std::ranges::find(names, it->get_ref<const std::string&>());
    if (match == names.end()) return false;
    value = static_cast<T>(match - names.begin());
    return true;
}

bool read_uint(const Json& obj, const char* key, std::uint32_t& value) {
    const auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (!it->is_number_integer() || *it < 0 || *it > UINT32_MAX) return false;
    value = it->get<std::uint32_t>();
    return true;
}

template<std::size_t N>
bool read_array(const Json& obj, const char* key, std::array<float,N>& value) {
    const auto it = obj.find(key);
    if (it == obj.end()) return true;
    if (!it->is_array() || it->size() != N) return false;
    for (std::size_t i = 0; i < N; ++i) {
        if (!it->at(i).is_number()) return false;
        value.at(i) = it->at(i).get<float>();
    }
    return true;
}

bool valid_node(const GrowthNode& n) {
    return n.id && n.id <= 1'000'000 && n.label.size() <= 64 &&
        std::to_underlying(n.kind) < growth_names.size() &&
        std::to_underlying(n.fruit) < fruit_names.size() &&
        (n.kind != Kind::fruit || n.segments >= 2) &&
        std::to_underlying(n.period) < period_names.size() &&
        std::to_underlying(n.layout) < phyllotaxis_names.size() &&
        std::to_underlying(n.source) < count_names.size() &&
        std::to_underlying(n.mask) < mask_names.size() &&
        std::to_underlying(n.basis) < basis_names.size() &&
        n.count >= 1 && n.count <= 128 && n.per_whorl >= 1 && n.per_whorl <= 12 &&
        n.foliage_style < leaf_source_names.size() && n.leaflets >= 1 && n.leaflets <= 64 &&
        n.outline.vein_pairs >= 1 && n.outline.vein_pairs <= 16 &&
        between(n.outline.width_ratio,.1F,1.2F) && between(n.outline.lobe_depth,0,.85F) &&
        between(n.outline.serration,0,.20F) &&
        std::ranges::all_of(n.outline.profile,[](float v) { return between(v,.05F,1.3F); }) &&
        (n.kind != Kind::fronds || frond_style(n.foliage_style)) &&
        (n.foliage_style != cattail_style || n.kind == Kind::ribbons) &&
        n.segments >= 1 && n.segments <= (n.kind == Kind::blades ? 8U : n.kind == Kind::fronds ? 12U : 32U) &&
        n.sides >= 3 && n.sides <= 24 &&
        n.start <= n.end && std::ranges::all_of(parameters, [&](const auto& p) {
            return between(n.*p.member, p.minimum, p.maximum);
        }) &&
        std::ranges::all_of(n.position, [](float v) { return between(v, -32000, 32000); }) &&
        std::ranges::all_of(n.tropism, [](float v) { return between(v, -1, 1); }) &&
        std::ranges::all_of(n.pigment, [](float v) { return between(v, 0, 1); }) &&
        std::ranges::all_of(n.curve_side, [](float v) { return between(v, -1, 1); }) &&
        std::ranges::all_of(n.curve_lift, [](float v) { return between(v, -1, 1); }) &&
        std::ranges::all_of(n.width_profile, [](float v) { return between(v, .05F, 2); }) &&
        std::ranges::all_of(n.profile, [](float v) { return between(v, 0, 2); });
}
} // namespace

float LeafOutline::half_width(float t, float side) const noexcept {
    if (t <= 0.F || t >= 1.F) return 0.F;
    // Interpolate the basal and apical shoulders separately. The lamina
    // closes at the petiole and tip regardless of the handle positions.
    constexpr auto pi = std::numbers::pi_v<float>;
    const float f = std::abs(t*2.F-1.F);
    const float width = std::lerp(profile[1],profile[t < .5F ? 0 : 2],f*f*(3.F-2.F*f));
    const float phase = t * float(vein_pairs) + .044F * side;
    const float notch = .5F + .5F * std::cos(2.F*pi*phase);
    const float tooth = phase*4.F - std::floor(phase*4.F);
    const float edge = 1.F - serration * (1.F - std::min(tooth*1.33F,(1.F-tooth)*4.F));
    return width * std::sqrt(4.F*t*(1.F-t)) * (1.F - lobe_depth*notch*notch) * edge;
}

LeafSource leaf_source(const GrowthNode& n) noexcept {
    LeafSource result;
    if (n.kind == Kind::fruit) {
        result.style = unsigned(leaf_source_names.size()) + std::to_underlying(n.fruit);
    } else {
        result.style = n.foliage_style;
        if (n.foliage_style >= 14) {
            result.leaflets = n.leaflets;
            result.scale = n.leaflet_scale;
        }
        if (n.foliage_style == custom_leaf_style) result.outline = n.outline;
        if (blade_style(n.foliage_style)) {
            result.leaf_curl = n.leaf_curl;
            result.vein_contrast = n.vein_contrast;
            result.weathering = n.weathering;
        }
    }
    return result;
}

bool is_growth_axis(GrowthKind kind) noexcept {
    return kind == Kind::stem || kind == Kind::branches || kind == Kind::roots;
}

bool growth_active(const GrowthNode& n, const VegetationRecipe& recipe) noexcept {
    if (!n.enabled || !recipe.graph) return false;
    const auto season = recipe.graph->season;
    const bool dormant = recipe.foliage_mode == VegetationFoliageMode::bare || season == Season::winter;
    switch (n.period) {
    case GrowthPeriod::always: return true;
    case GrowthPeriod::dormant: return dormant;
    case GrowthPeriod::in_leaf: return !dormant;
    default: return std::to_underlying(n.period) == std::to_underlying(season);
    }
}

bool growth_link_allowed(GrowthKind child, GrowthKind parent) noexcept {
    if (parent == Kind::patch || parent == Kind::mask) return child == Kind::blades || child == Kind::mask;
    return is_growth_axis(parent) && child != Kind::blades && child != Kind::patch && child != Kind::mask;
}

std::uint32_t growth_count(const GrowthNode& n, const VegetationRecipe& recipe) noexcept {
    switch (n.source) {
    case CountSource::primary: return recipe.primary_branches;
    case CountSource::whorls: return recipe.whorl_count;
    case CountSource::fronds: return recipe.frond_count;
    case CountSource::clump: return std::min(recipe.grass_blade_count, 128U);
    default: return n.count;
    }
}

bool validate_plant_graph(const VegetationRecipe& recipe, std::string& error) {
    if (!recipe.graph) return true;
    const auto& graph = *recipe.graph;
    const auto& nodes = graph.nodes;
    const auto fail = [&](std::string why) { error = "Growth graph: " + std::move(why); return false; };
    if (nodes.empty() || nodes.size() > max_growth_nodes) return fail("expected 1 to 48 nodes.");
    if (std::to_underlying(graph.botany) >= botanical_names.size() ||
        std::to_underlying(graph.season) >= season_names.size() ||
        !between(graph.detail, .25F, 2.F) || !between(graph.snow, 0, 1) ||
        !between(graph.edge_coverage,-1,1)) return fail("invalid output settings.");
    const bool gpu = recipe.archetype == VegetationArchetype::grass_patch_gpu;
    const bool palm = recipe.archetype == VegetationArchetype::palm_tree;
    std::size_t patches = 0, blades = 0;
    std::array<LeafSource,16> styles{};
    unsigned style_count = 0;
    for (const auto& n : nodes) {
        const auto id = std::to_string(n.id);
        if (!valid_node(n)) return fail("node " + id + " has an invalid value.");
        if (std::ranges::count(nodes, n.id, &GrowthNode::id) != 1) return fail("duplicate node " + id + ".");
        if (gpu != (n.kind == Kind::blades || n.kind == Kind::patch || n.kind == Kind::mask))
            return fail("GPU grass needs Patch and Blades.");
        if (gpu && n.kind != Kind::mask && (!n.enabled || n.period != GrowthPeriod::always))
            return fail("Keep Patch and Blades active. Use a mask to make seasonal changes to GPU grass.");
        if (!gpu && !is_growth_axis(n.kind) && n.kind != Kind::fruit && palm != (n.kind == Kind::fronds))
            return fail("fronds use the palm atlas. Other foliage uses the sprig atlas.");
        if (!gpu && !is_growth_axis(n.kind) && n.enabled) {
            const auto key = leaf_source(n);
            if (std::find(styles.begin(),styles.begin()+style_count,key) == styles.begin()+style_count) {
                if (style_count == (palm ? 8U : styles.size()))
                    return fail(palm ? "The palm atlas supports 8 distinct sources." : "The sprig atlas supports 16 distinct sources.");
                styles[style_count++] = key;
            }
        }
        if (n.kind == Kind::patch && n.enabled) ++patches;
        if (n.kind == Kind::blades && n.enabled) ++blades;
        if (gpu && n.kind != Kind::patch && !n.input) return fail("Connect masks and blades to Patch.");
        if (gpu && n.kind != Kind::blades && std::ranges::count(nodes, n.id, &GrowthNode::input) != 1)
            return fail("Connect Patch and masks in one chain ending with Blades.");
        auto parent = n.input;
        auto child = n.kind;
        std::size_t depth = 1;
        while (parent) {
            if (parent == n.id || ++depth > max_growth_depth) return fail("cycle or depth above 12 at node " + id + ".");
            const auto it = std::ranges::find(nodes, parent, &GrowthNode::id);
            if (it == nodes.end() || !growth_link_allowed(child, it->kind))
                return fail("missing or incompatible input at node " + id + ".");
            parent = it->input;
            child = it->kind;
        }
    }
    if (gpu && (patches != 1 || blades != 1))
        return fail("connect one enabled Patch to one enabled Blades node.");
    return true;
}

nlohmann::json serialize_plant_graph(const PlantGraph& graph) {
    Json nodes = Json::array();
    for (const auto& n : graph.nodes) {
        Json j{{"id", n.id}, {"input", n.input}, {"kind", growth_names.at(std::to_underlying(n.kind))},
               {"label", n.label}, {"position", n.position}, {"enabled", n.enabled}, {"guide", n.guide},
               {"period",period_names.at(std::to_underlying(n.period))},
               {"seed", n.seed}, {"layout", phyllotaxis_names.at(std::to_underlying(n.layout))},
               {"basis", basis_names.at(std::to_underlying(n.basis))}, {"source", count_names.at(std::to_underlying(n.source))},
               {"count", n.count}, {"per_whorl", n.per_whorl}, {"profile", n.profile},
               {"width_profile", n.width_profile}, {"curve_side", n.curve_side}, {"curve_lift", n.curve_lift},
               {"mask", mask_names.at(std::to_underlying(n.mask))},
               {"fruit", fruit_names.at(std::to_underlying(n.fruit))},
               {"leaf_profile",n.outline.profile},{"leaf_width",n.outline.width_ratio},
               {"vein_pairs",n.outline.vein_pairs},{"lobe_depth",n.outline.lobe_depth},
               {"serration",n.outline.serration},
               {"segments", n.segments}, {"sides", n.sides}, {"foliage_style", n.foliage_style},
               {"leaflets", n.leaflets}, {"tropism",n.tropism}, {"pigment",n.pigment}};
        for (const auto& p : parameters) j[p.name] = n.*p.member;
        nodes.push_back(std::move(j));
    }
    return {{"botany", botanical_names.at(std::to_underlying(graph.botany))},
            {"season", season_names.at(std::to_underlying(graph.season))},
            {"snow", graph.snow}, {"detail", graph.detail}, {"project_canopy",graph.project_canopy},
            {"edge_coverage",graph.edge_coverage},
            {"nodes", std::move(nodes)}};
}

bool read_plant_graph(const Json& json, PlantGraph& graph, std::string& error) {
    error = "Invalid growth graph. Supply a nodes array with 1 to 48 unique positive IDs.";
    if (!json.is_object() || !json.contains("nodes") || !json["nodes"].is_array() ||
        json["nodes"].empty() || json["nodes"].size() > max_growth_nodes) return false;
    PlantGraph next;
    if (!read_enum(json, "botany", botanical_names, next.botany) ||
        !read_enum(json, "season", season_names, next.season)) return false;
    for (const char* key : {"snow", "detail", "edge_coverage"}) if (json.contains(key) && !json[key].is_number()) return false;
    next.snow = json.value("snow", 0.F);
    next.detail = json.value("detail", 1.F);
    next.edge_coverage = json.value("edge_coverage",0.F);
    if (json.contains("project_canopy") && !json["project_canopy"].is_boolean()) return false;
    next.project_canopy = json.value("project_canopy",true);
    for (const auto& j : json["nodes"]) {
        std::uint32_t id = 0, input = 0;
        Kind kind{};
        if (!j.is_object() || !read_uint(j, "id", id) || !id || !read_uint(j, "input", input) ||
            !j.contains("kind") || !read_enum(j, "kind", growth_names, kind)) return false;
        auto n = make_growth_node(kind, id, input);
        error = "Invalid parameters for growth node " + std::to_string(id) + ".";
        if (!read_enum(j, "layout", phyllotaxis_names, n.layout) || !read_enum(j, "basis", basis_names, n.basis) ||
            !read_enum(j, "period", period_names, n.period) ||
            !read_enum(j, "mask", mask_names, n.mask) ||
            !read_enum(j, "fruit", fruit_names, n.fruit) ||
            !read_enum(j, "source", count_names, n.source) || !read_uint(j, "seed", n.seed) ||
            !read_uint(j, "count", n.count) || !read_uint(j, "per_whorl", n.per_whorl) ||
            !read_uint(j, "segments", n.segments) || !read_uint(j, "sides", n.sides) ||
            !read_uint(j, "foliage_style", n.foliage_style) ||
            !read_uint(j, "leaflets", n.leaflets) ||
            !read_uint(j, "vein_pairs", n.outline.vein_pairs) ||
            !read_array(j,"leaf_profile",n.outline.profile) ||
            !read_array(j, "width_profile", n.width_profile) || !read_array(j, "curve_side", n.curve_side) ||
            !read_array(j, "curve_lift", n.curve_lift) ||
            !read_array(j, "tropism", n.tropism) || !read_array(j, "pigment", n.pigment) ||
            !read_array(j, "profile", n.profile) || !read_array(j, "position", n.position)) return false;
        if ((j.contains("label") && !j["label"].is_string()) || (j.contains("enabled") && !j["enabled"].is_boolean()) ||
            (j.contains("guide") && !j["guide"].is_boolean())) return false;
        n.label = j.value("label", n.label);
        n.enabled = j.value("enabled", true);
        n.guide = j.value("guide", false);
        const auto shape = [&](const char* key, float& value) {
            const auto it = j.find(key);
            if (it == j.end()) return true;
            if (!it->is_number()) return false;
            value = it->get<float>();
            return true;
        };
        if (!shape("leaf_width",n.outline.width_ratio) || !shape("lobe_depth",n.outline.lobe_depth) ||
            !shape("serration",n.outline.serration)) return false;
        for (const auto& p : parameters) {
            if (const auto it = j.find(p.name); it != j.end()) {
                if (!it->is_number()) return false;
                n.*p.member = it->get<float>();
            }
        }
        if (!valid_node(n)) return false;
        next.nodes.push_back(std::move(n));
    }
    if (std::ranges::none_of(json["nodes"], [](const auto& j) { return j.contains("position"); }))
        arrange_plant_graph(next);
    graph = std::move(next);
    error.clear();
    return true;
}

void arrange_plant_graph(PlantGraph& graph) {
    // Visit each column in parent order. This keeps all outgoing wires
    // adjacent without reserving one full row per terminal or sorting nodes.
    std::vector<unsigned> parents{0}, next;
    for (unsigned column = 0; !parents.empty() && column < max_growth_depth; ++column) {
        next.clear();
        for (unsigned input : parents) {
            for (const auto& node : graph.nodes)
                if (node.input == input && std::ranges::find(next,node.id) == next.end()) next.push_back(node.id);
        }
        for (unsigned row = 0; row < next.size(); ++row) {
            auto it = std::ranges::find(graph.nodes,next[row],&GrowthNode::id);
            it->position = {float(column) * 200.F, (float(row) - .5F * (float(next.size()) - 1.F)) * 68.F};
        }
        parents.swap(next);
    }
}

} // namespace nane
