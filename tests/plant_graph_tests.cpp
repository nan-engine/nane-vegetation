#include "vegetation_generator.hpp"
#include "plant_growth.hpp"
#include "plant_canopy.hpp"
#include "gpu_grass.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace nane;
using Kind = GrowthKind;
using Json = nlohmann::json;

void check(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

// A comparison retains several complete six-LOD models at once.
std::unique_ptr<GeneratedVegetationAsset> bake(const VegetationRecipe& r) {
    auto result = std::make_unique<GeneratedVegetationAsset>();
    std::string error;
    if (!generate_vegetation_asset(r,*result,error)) throw std::runtime_error(r.asset_slug + " - " + error);
    return result;
}

VegetationRecipe preset(std::string_view name) {
    auto p = find_vegetation_preset(name);
    if (!p || !p->recipe.graph) throw std::runtime_error(std::string(name) + " should be a graph.");
    p->recipe.atlas_resolution = 512;
    p->recipe.bark_resolution = 128;
    return p->recipe;
}

void same_mesh(const GeneratedVegetationAsset& a, const GeneratedVegetationAsset& b) {
    for (unsigned i=0; i<model_lod_count; ++i) {
        const auto& m = a.lod_models[i];
        const auto& n = b.lod_models[i];
        check(m.indices == n.indices && m.vertices.size() == n.vertices.size() &&
              std::memcmp(m.vertices.data(),n.vertices.data(),m.vertices.size()*sizeof(CookedModelVertex)) == 0,
              "Geometry changed on LOD" + std::to_string(i));
    }
}

void test_from_scratch() {
    using Type = VegetationArchetype;
    for (auto a : {Type::grass_patch_gpu,Type::grass_tuft,Type::bush,Type::broadleaf_tree,
                   Type::conifer_tree,Type::palm_tree}) {
        auto r = new_vegetation_recipe(a);
        r.atlas_resolution = 256;
        r.bark_resolution = 128;
        check(r.graph && r.graph->nodes.size() == (a == Type::grass_patch_gpu ? 2U : 1U),
              "New document inherited a preset.");
        const auto seedling = bake(r);
        check(seedling->report.triangles.back() != 0,"Blank document should be visible.");
    }
    auto r = new_vegetation_recipe(Type::broadleaf_tree);
    r.atlas_resolution = 512;
    r.bark_resolution = 128;
    auto& nodes = r.graph->nodes;
    auto roots = r;
    roots.graph->nodes.front().guide = true;
    roots.graph->nodes.push_back(make_growth_node(Kind::roots,2,1));
    check(bake(roots)->report.wood_triangles.back() > 0, "Roots on a guide vanished at distant LOD.");
    nodes.push_back(make_growth_node(Kind::branches,13,1));
    nodes.back().count = 9;
    nodes.back().layout = Phyllotaxis::spiral;
    nodes.push_back(make_growth_node(Kind::leaves,24,13));
    nodes.back().foliage_style = 19;
    nodes.back().leaflets = 17;
    nodes.push_back(make_growth_node(Kind::roots,8,1));
    nodes.push_back(make_growth_node(Kind::needles,7,13));
    nodes.back().foliage_style = 17;
    nodes.back().pigment = {.4F,.75F,.31F};
    nodes.back().pigment_mix = .53F;
    const auto tree = bake(r);
    check(tree->report.has_foliage_submesh && tree->report.wood_triangles.front() &&
          tree->report.leaf_triangles.front(), "Graph did not emit both wood and leaves.");
    check(tree->foliage_cluster_centers.size() == 9U * 14U, "Unexpected number of terminal sprays.");
    r.asset_slug = "not_a_silver_birch";
    r.display_name = "New maple";
    std::ranges::reverse(nodes);
    arrange_plant_graph(*r.graph);
    nodes.front().label = "Cosmetic rename";
    auto renamed = bake(r);
    same_mesh(*tree,*renamed);
    check(tree->foliage_atlas.pixels == renamed->foliage_atlas.pixels &&
          tree->bark_albedo.pixels == renamed->bark_albedo.pixels,"Layout or names changed the generated material.");
    nodes.front().leaflet_scale = 1.7F;
    const auto repainted = bake(r);
    check(renamed->foliage_atlas.pixels != repainted->foliage_atlas.pixels, "Needle shape is disconnected.");
    check(renamed->bark_albedo.pixels == repainted->bark_albedo.pixels, "Needle edits affected bark.");
    const std::array sites{PlantSite{{},r.seed}};
    std::string error;
    PlantSkeleton before, after;
    check(grow_plant(r,sites,before,error),error);
    nodes.front().seed = 562;
    check(grow_plant(r,sites,after,error),error);
    check(before.axes.size() == after.axes.size() && before.sprays.size() == after.sprays.size(),
          "Local seed changed unrelated branch counts.");
    bool changed = false;
    for (unsigned i=0; i<before.sprays.size(); ++i) {
        const auto& original = before.sprays[i];
        if (nodes.at(original.node).id == 7) changed |= original.direction != after.sprays[i].direction;
        else check(original.base == after.sprays[i].base && original.direction == after.sprays[i].direction,
                   "Random streams should be independent across siblings.");
    }
    check(changed,"Local seed had no effect.");
    for (unsigned i=0; i<before.axes.size(); ++i)
        check(before.axes[i].points == after.axes[i].points,"Terminal edit changed its parent.");
    nodes.front().enabled = false;
    check(bake(r)->foliage_cluster_centers.size() == 9U*7U,"Muting one leaf producer broke sibling links.");
    std::ranges::find(nodes,13U,&GrowthNode::id)->enabled = false;
    check(!bake(r)->report.has_foliage_submesh,"Children of muted branches remained visible.");
}

void test_controls() {
    auto r = new_vegetation_recipe(VegetationArchetype::broadleaf_tree);
    r.graph->nodes.push_back(make_growth_node(Kind::branches,2,1));
    const std::array sites{PlantSite{{},r.seed}};
    std::string error;
    PlantSkeleton a,b;
    check(grow_plant(r,sites,a,error),error);
    r.graph->nodes[0].curve_side = {-.27F,.29F};
    r.graph->nodes[0].curve_lift = {.21F,.12F};
    check(grow_plant(r,sites,b,error),error);
    const auto tip = a.axes[0].segments;
    check(a.axes[0].points[0] == b.axes[0].points[0] && a.axes[0].points[tip] == b.axes[0].points[tip] &&
          a.axes[0].points[tip/2] != b.axes[0].points[tip/2] && a.axes[1].points[0] != b.axes[1].points[0],
          "Curve did not bend the trunk and carry the attached limb.");
    auto& branches = r.graph->nodes[1];
    branches.attachment_bias = .73F;
    branches.width_profile = {.42F,.42F,.42F};
    check(grow_plant(r,sites,b,error),error);
    check(b.axes[1].parent_t > a.axes[1].parent_t && b.axes[1].radii[0] < a.axes[1].radii[0],
          "Attachment and width controls did not reach the skeleton.");
    r.display_name = std::string(95,'a') + "\xD0\xAF";
    const auto serialized = serialize_vegetation_recipe_json(r);
    VegetationRecipe loaded;
    check(deserialize_vegetation_recipe_json(Json::parse(serialized.dump()),loaded,error) &&
          loaded.display_name.size() == 95 && loaded.graph == r.graph,"UTF-8 name or curve lost during serialization.");
    for (auto id : {"tropical_coconut_palm","meadow_rush_tile","ancient_oak","alpine_spruce","meadow_fescue_gpu"}) {
        r = preset(id);
        const auto original = bake(r)->report;
        r.lod_keep_ratios = {.36F,.18F,.06F};
        const auto reduced = bake(r)->report;
        check(reduced.triangles[0] == original.triangles[0] && reduced.triangles[1] < original.triangles[1],
              std::string(id) + " is not honoring the authored LOD ratios.");
    }
}

void test_branch_joints() {
    auto recipe = new_vegetation_recipe(VegetationArchetype::broadleaf_tree);
    auto& graph = recipe.graph.value();
    auto limb = make_growth_node(Kind::branches,2,1);
    limb.start = .20F; limb.end = .41F; limb.width = .66F;
    limb.basis = LengthBasis::height; limb.length = .59F;
    limb.segments = 1; limb.pitch = limb.tip_pitch = 10;
    limb.count = 3; limb.collar = .83F;
    graph.nodes.push_back(limb);
    graph.nodes.front().segments = 32;
    graph.nodes.front().rounding = 1.F;
    graph.nodes.front().noise = .12F;
    const std::array sites{PlantSite{{},recipe.seed}};
    PlantSkeleton skeleton;
    std::string error;
    check(grow_plant(recipe,sites,skeleton,error) && skeleton.axes.size() == 4,"Missing scaffold. " + error);
    const float size = std::max(recipe.height_meters,recipe.canopy_radius_meters);
    std::vector<AxisStrip> strips(skeleton.axes.size());
    for (unsigned i = 0; i < skeleton.axes.size(); ++i) {
        const auto& axis = skeleton.axes[i];
        auto& strip = strips[i];
        strip = sample_plant_axis(recipe,axis,0,true,{},true);
        const auto middle = strip.sample(.55F);
        const auto joint = shape_branch_collar(graph,skeleton,strips,i,0,size);
        check(strip.size <= max_axis_samples && strip.t[0]==0.F && strip.t[strip.size-1]==1.F,
              "Branch refinement lost an endpoint.");
        for (unsigned j = 1; j < strip.size; ++j)
            check(strip.t[j] > strip.t[j-1],"Branch refinement inverted its parameterization.");
        if (i) {
            check(joint.radius > 0 && joint.strength == limb.collar && strip.size==3,
                  "A major fork missed its collar.");
            check(glm::length(middle-strip.sample(.55F)) < .00001F,"A collar moved its children.");
            check(shape_branch_collar(graph,skeleton,strips,i,2,size).strength == 0.F,
                  "Far LOD still uses a collar.");
        }
    }
    graph.nodes.back().collar = 0.F;
    check(shape_branch_collar(graph,skeleton,strips,1,0,size).strength == 0.F,"Cannot disable branch collars.");

    // Four slight kinks precede the sharpest turn. The extra rings should
    // follow curvature even when the first few bends could spend them all.
    PlantAxis zigzag;
    zigzag.segments = 6;
    zigzag.points = {{{0,0,0},{0,1,0},{.4F,2,0},{.4F,3,0},{.8F,4,0},{.8F,5,0},{2,5,0}}};
    zigzag.radii.fill(.3F);
    const auto rounded = sample_plant_axis(recipe,zigzag,0,true,{},true);
    const auto knots = std::span(rounded.t).first(rounded.size);
    check(rounded.size == 11 && std::ranges::count_if(knots,[](float t) {
        return t > 4.5F/6.F && t < 5.5F/6.F;
    }) == 2, "Earlier shallow turns exhausted the fillets before the sharp fork.");
    graph.nodes.front().rounding = 0.F;
    check(sample_plant_axis(recipe,zigzag,0,true,{},true).size == 7,"Disabled rounding still inserts rings.");
}

void test_planting_origin() {
    for (const auto* id : {"ancient_oak", "nordic_pine", "windswept_pine", "tropical_coconut_palm"}) {
        auto r = preset(id);
        const std::array sites{PlantSite{{},r.seed}};
        PlantSkeleton skeleton;
        std::string error;
        check(grow_plant(r,sites,skeleton,error) && !skeleton.axes.empty(),"Missing trunk for " + r.asset_slug);
        for (const auto& a : skeleton.axes) {
            if (r.graph->nodes.at(a.node).kind == Kind::roots)
                check(a.points.at(a.segments).y < 0,"Floating root tip on " + r.asset_slug);
        }
        const auto asset = bake(r);
        for (unsigned i=0; i<model_lod_count; ++i) {
            const auto trunk = sample_plant_axis(r,skeleton.axes.front(),i,false,{},true);
            const auto& mesh = asset->lod_models[i];
            // The SDK remaps vertex indices in first-use order. Follow the
            // bottom edge of each quad (or triangle for a single cone).
            const unsigned stride = mesh.indices.at(2) == mesh.indices.at(5) ? 3U : 6U;
            for (unsigned j=0; j<trunk.sides; ++j)
                for (const unsigned off : {0U,1U}) {
                    const auto& v = mesh.vertices.at(mesh.indices.at(stride*j+off));
                    check(v.texcoord[1] == 0.F && v.position[1] < 0,
                          "Exposed trunk base on " + r.asset_slug + " LOD" + std::to_string(i));
                }
        }
    }
}

void test_safety() {
    auto r = preset("silver_birch");
    const auto json = serialize_vegetation_recipe_json(r);
    std::string error;
    const auto reject = [&](const Json& bad) {
        auto target = r;
        check(!deserialize_vegetation_recipe_json(bad,target,error) && !error.empty() && target == r,
              "Invalid document was accepted or partially applied.");
    };
    for (const Json value : {Json(0),Json(-1),Json(1.1),Json(1ULL<<34),Json("1"),Json(nullptr)}) {
        auto bad = json;
        bad["graph"]["nodes"][0]["id"] = value;
        reject(bad);
    }
    for (const auto key : {"season","botany","snow","detail","project_canopy","edge_coverage","nodes"}) {
        auto bad = json;
        bad["graph"][key] = "Invalid";
        reject(bad);
    }
    for (const auto& [key,value] : Json::object_t{
        {"input",99},{"kind","mushroom"},{"length",-1},{"probability",1.5},{"profile",{.5,2.1,0}},
        {"curve_side", {0,.1,.2}}, {"curve_lift",{.5,1.1}}, {"width_profile",{.5,0,.5}}, {"attachment_bias",1.2},
        {"label",std::string(65,'x')},{"period","unknown"},{"fruit","invalid"},{"seed",-1},{"sides",25},{"segments",33},
        {"leaf_profile",{.1,.1,2.2}},{"leaf_width",-.1},{"serration",.4},{"lobe_depth",1},{"vein_pairs",0},
        {"tropism",{0,1,1.1}},{"enabled",1},{"start",1.1},{"foliage_style",200},{"position",{0,2,3}}}) {
        auto bad = json;
        bad["graph"]["nodes"][0][key] = value;
        reject(bad);
    }
    auto bad = json;
    bad["graph"]["nodes"][0]["input"] = 2;
    reject(bad);
    bad = json;
    bad["graph"]["nodes"][0]["id"] = 2;
    reject(bad);
    bad = json;
    bad.erase("graph");
    reject(bad);
    bad = json;
    bad["version"] = 70;
    reject(bad);
    auto& g = *r.graph;
    g.nodes[0].tropism[1] = std::numeric_limits<float>::quiet_NaN();
    check(!validate_plant_graph(r,error),"NaN growth accepted.");
    g.nodes.clear();
    for (unsigned i=0; i<=max_growth_depth; ++i) g.nodes.push_back(make_growth_node(Kind::branches,i+1,i));
    check(!validate_plant_graph(r,error),"Depth cap was bypassed.");
    g.nodes.clear();
    for (unsigned i=0; i<=max_growth_nodes; ++i) g.nodes.push_back(make_growth_node(Kind::stem,i+1,0));
    check(!validate_plant_graph(r,error),"Node cap was bypassed.");
    g.nodes = {make_growth_node(Kind::stem,1,0),make_growth_node(Kind::branches,2,1),
               make_growth_node(Kind::leaves,3,2)};
    g.nodes[0].count = g.nodes[1].count = g.nodes[2].count = 128;
    GeneratedVegetationAsset oversized;
    check(!generate_vegetation_asset(r,oversized,error) && error.find("budget") != std::string::npos,
          "Too many branches should fail with a budget diagnostic.");
    g.nodes[0].count = 3;
    g.nodes[1].segments = 1;
    check(!generate_vegetation_asset(r,oversized,error) && error.find("budget") != std::string::npos,
          "Too many leaves should fail with a budget diagnostic.");
}

void test_leaf_shape() {
    auto r = preset("arid_scrub_bush");
    const auto node = std::ranges::find(r.graph->nodes,custom_leaf_style,&GrowthNode::foliage_style);
    check(node != r.graph->nodes.end(),"Scrub should exercise the custom leaf outline.");
    std::string error;
    VegetationRecipe copy;
    check(deserialize_vegetation_recipe_json(serialize_vegetation_recipe_json(r),copy,error) &&
          copy.graph == r.graph, "Leaf outline did not survive recipe round trip.");
    const auto first = bake(r);
    for (float side : {-1.F,1.F}) {
        check(node->outline.half_width(0,side) == 0 && node->outline.half_width(1,side) == 0,
              "A custom leaf should close at both ends.");
    }
    node->outline.profile = {1.18F,.79F,.22F};
    node->outline.vein_pairs = 9;
    node->outline.lobe_depth = .64F;
    node->outline.serration = .13F;
    const auto second = bake(r);
    check(first->foliage_atlas.pixels != second->foliage_atlas.pixels &&
          first->foliage_normal.pixels != second->foliage_normal.pixels &&
          first->report.triangles[0] == second->report.triangles[0],
          "The leaf outline should affect the atlas and normal map without adding geometry.");
    node->leaf_curl = 0.F;
    const auto flat = bake(r);
    same_mesh(*second,*flat);
    check(flat->foliage_normal.pixels != second->foliage_normal.pixels,
          "Leaf curl did not reach the normal map.");
    node->vein_contrast = 2.F;
    const auto veins = bake(r);
    check(flat->foliage_atlas.pixels != veins->foliage_atlas.pixels,"No vein contrast response.");
    node->weathering = .91F;
    const auto dry = bake(r);
    same_mesh(*veins,*dry);
    check(veins->foliage_atlas.pixels != dry->foliage_atlas.pixels,"Weathering did not affect the pigment.");
    check(deserialize_vegetation_recipe_json(serialize_vegetation_recipe_json(r),copy,error) &&
          copy.graph == r.graph,"Leaf material controls were lost during serialization.");
    node->leaf_curl = 2.1F;
    check(!validate_plant_graph(r,error),"Unbounded leaf curl accepted.");
}

void test_fruit() {
    auto r = new_vegetation_recipe(VegetationArchetype::broadleaf_tree);
    r.atlas_resolution = 256;
    r.bark_resolution = 128;
    r.graph->nodes.front().guide = true;
    r.graph->nodes.push_back(make_growth_node(Kind::fruit,2,1));
    auto& organ = r.graph->nodes.back();
    organ.count = 3;
    std::set<std::vector<unsigned char>> surfaces;
    for (auto form : {FruitForm::berry,FruitForm::cone,FruitForm::coconut,FruitForm::catkin}) {
        organ.fruit = form;
        std::string error;
        VegetationRecipe copy;
        check(deserialize_vegetation_recipe_json(serialize_vegetation_recipe_json(r),copy,error) &&
              copy.graph == r.graph, "Fruit operator did not survive recipe round trip.");
        const auto asset = bake(copy);
        const auto& stats = asset->report.nodes.at(1);
        check(stats.id == 2 && stats.elements[0] == 3 &&
              stats.triangles[0] == 3*2*organ.sides*(organ.segments-1) &&
              stats.triangles.back() == 18 && stats.triangles == asset->report.triangles,
              "Unexpected pole fans or LOD counts on an isolated fruit node.");
        surfaces.insert(asset->foliage_atlas.pixels);
    }
    check(surfaces.size()==4,"Fruit atlas generators are indistinguishable.");
    organ.segments = 1;
    std::string error;
    check(!validate_plant_graph(r,error),"A one-segment fruit would have no ring.");

    auto palm = preset("tropical_coconut_palm");
    auto with = bake(palm);
    for (auto& node : palm.graph->nodes) if (node.kind == Kind::fruit) node.enabled = false;
    auto without = bake(palm);
    check(with->report.triangles[0] > without->report.triangles[0] &&
          with->report.submeshes == without->report.submeshes, "Coconuts must share the palm atlas and draw.");
    for (unsigned i=2; i<model_lod_count; ++i)
        check(with->report.triangles[i] == without->report.triangles[i], "Fruit displaced distant fronds.");
}

void test_legacy() {
    auto oak = preset("ancient_oak");
    oak.graph.reset();
    const auto json = serialize_vegetation_recipe_json(oak);
    check(json.at("version") == 1 && !json.contains("graph"),"V1 recipe silently converted.");
    std::string error;
    VegetationRecipe loaded;
    check(deserialize_vegetation_recipe_json(Json::parse(json.dump()),loaded,error) && loaded == oak,
          "V1 settings did not round trip.");
    check(bake(loaded)->report.has_foliage_submesh,"Legacy generator is no longer accessible.");
    loaded.graph = graph_from_recipe(loaded);
    const auto v2 = serialize_vegetation_recipe_json(loaded);
    check(v2.at("version") == 2 && v2.contains("graph"),"Upgrade did not create an editable document.");
    check(deserialize_vegetation_recipe_json(Json::parse(v2.dump()),oak,error) && loaded == oak,"V2 graph did not round trip.");
}

void test_evergreen_colour() {
    auto r = preset("alpine_spruce");
    auto& g = r.graph.value();
    for (auto& n : g.nodes) if (n.kind == Kind::fruit) n.enabled = false;
    g.season = Season::summer;
    const auto summer = bake(r);
    g.season = Season::autumn;
    const auto evergreen = bake(r);
    // Keep the same fitted needle geometry when the season changes pigment.
    for (unsigned i=0; i<model_lod_count; ++i) {
        const auto& a = summer->lod_models[i];
        const auto& b = evergreen->lod_models[i];
        check(a.indices.size() == b.indices.size(),"Unexpected autumn needle loss.");
        if (!summer->report.projection_triangles[i])
            for (std::size_t j=0; j<a.indices.size(); ++j)
                check(a.vertices.at(a.indices[j]).position == b.vertices.at(b.indices[j]).position,
                      "An evergreen shoot moved in autumn.");
    }
    auto pigment = [](const IconRgbaImage& image) {
        double red = 0, green = 0;
        for (std::size_t i=0; i<image.pixels.size(); i+=4) if (image.pixels[i+3] >= 128) {
            red += image.pixels[i];
            green += image.pixels[i+1];
        }
        return red/std::max(green,1.);
    };
    check(pigment(evergreen->foliage_atlas) < 1.0, "The autumn spruce lost its evergreen colour.");
    for (auto& n : g.nodes) if (n.kind == Kind::needles) n.autumn_response = 0;
    const auto neutral = bake(r);
    same_mesh(*summer,*neutral);
    check(neutral->foliage_atlas.pixels == summer->foliage_atlas.pixels,"Zero response did not retain summer needles.");
    for (auto& n : g.nodes) if (n.kind == Kind::needles) {
        n.autumn_response = 1;
        n.winter_keep = 0;
    }
    check(pigment(bake(r)->foliage_atlas) > 1.0, "A deciduous conifer did not turn gold.");
    g.season = Season::winter;
    check(!bake(r)->has_foliage_textures,"Deciduous needles did not fall in winter.");
}

void test_seasons() {
    auto oak = preset("winter_bare_oak");
    const auto winter = bake(oak);
    check(!winter->report.has_foliage_submesh && !winter->has_foliage_textures &&
          winter->report.wood_triangles.back() != 0, "Bare tree must retain branches without an empty canopy atlas.");
    // On a branch the UV seam is sheltered below, the middle is exposed.
    const auto& texture = winter->bark_albedo;
    const auto luminance = [&](float u) {
        unsigned sum = 0;
        for (unsigned v = 0; v < texture.height; ++v)
            sum += texture.pixels[(v*texture.width + unsigned(float(texture.width)*u))*4+1];
        return sum / texture.height;
    };
    check(luminance(.8125F) > luminance(.66F) + 64 && winter->lod_models[0].materials.size() == 1,
          "Snow should collect on top of exposed branches without a second draw.");
    oak.graph->snow = 0;
    check(bake(oak)->report.triangles == winter->report.triangles, "Snow changed the mesh budget.");
    oak.graph->season = Season::summer;
    oak.graph->snow = 0;
    const auto summer = bake(oak);
    check(summer->report.has_foliage_submesh && summer->report.projected_canopy,"Deciduous tree did not regrow leaves.");
    oak.graph->season = Season::autumn;
    const auto autumn = bake(oak);
    check(summer->foliage_atlas.pixels != autumn->foliage_atlas.pixels &&
          summer->bark_albedo.pixels == autumn->bark_albedo.pixels,"Foliage season should not recolour summer bark.");
    auto conifer = preset("winter_spruce");
    const auto snow = bake(conifer);
    conifer.graph->snow = 0;
    const auto clean = bake(conifer);
    check(snow->report.has_foliage_submesh && snow->foliage_atlas.pixels != clean->foliage_atlas.pixels &&
          snow->bark_albedo.pixels != clean->bark_albedo.pixels, "Snow or evergreen retention failed.");
    auto cherry = preset("spring_cherry");
    const auto flowers = bake(cherry);
    cherry.graph->season = Season::summer;
    const auto fruit = bake(cherry);
    check(flowers->report.triangles[0] != fruit->report.triangles[0] &&
          flowers->foliage_atlas.pixels != fruit->foliage_atlas.pixels,"Seasonal operators did not change the plant.");
}


using BladeSet = std::bitset<max_gpu_grass_blades_per_patch>;
BladeSet roots(const GeneratedVegetationAsset& asset, unsigned lod) {
    BladeSet result;
    for (const auto& v : asset.lod_models[lod].vertices) {
        const auto uv = decode_gpu_grass_uv(v.texcoord);
        check(uv.has_value(),"Invalid reference blade UV.");
        if (uv->corner != GpuGrassCorner::center_tip) continue;
        check(!result.test(uv->blade_index),"Duplicated blade.");
        result.set(uv->blade_index);
    }
    check(result.count() == asset.report.blade_counts[lod],"Incorrect active blade count.");
    return result;
}

void test_gpu_masks() {
    auto r = preset("meadow_fescue_gpu");
    auto& n = r.graph->nodes;
    const auto meadow = bake(r);
    const auto& m = meadow->report;
    check(m.meshlet_vertices[0] == m.vertices[0] &&
          m.meshlets[0] == (m.vertices[0]+63U)/64U,"Meadow blade packing split a strip across meshlets.");
    check(m.triangles[0] < 5U*m.blade_counts[0],"Adaptive grass budget regressed.");
    const auto initial = roots(*meadow,0);
    const auto& asset = meadow->lod_models.front();
    check(asset.submeshes.size() == 2 && asset.materials.size() == 2 &&
          asset.materials[0].relative_path != asset.materials[1].relative_path &&
          asset.materials[0].factors.base_color != asset.materials[1].factors.base_color,
          "The grass pigments should have distinct material slots.");
    auto plain = r;
    plain.color_variation = 0;
    const auto solid = bake(plain);
    check(solid->lod_models.front().submeshes.size() == 1 && solid->report.triangles == m.triangles &&
          roots(*solid,0) == initial,"Removing the second pigment should preserve blade geometry.");
    plain = r;
    plain.graph->nodes[1].twist = plain.graph->nodes[1].rounding = 0;
    const auto straight = bake(plain);
    const auto& other = straight->lod_models.front();
    check(asset.indices == other.indices && asset.vertices.size() == other.vertices.size(),
          "The grass fold should preserve topology.");
    unsigned changes = 0;
    for (std::size_t i=0; i<asset.vertices.size(); ++i) {
        check(asset.vertices[i].position == other.vertices[i].position &&
              asset.vertices[i].texcoord == other.vertices[i].texcoord,"Fold changed the reference wind pose.");
        changes += asset.vertices[i].normal != other.vertices[i].normal;
    }
    check(changes > m.blade_counts[0],"The grass fold did not reach the normals.");
    n[1].input = 3;
    n.push_back(make_growth_node(Kind::mask,3,1));
    n.back().mask = MaskField::height;
    n.back().start = .52F;
    n.back().patchiness = 1;
    const auto trimmed = bake(r);
    check(trimmed->report.nodes[0].elements[0] == initial.count() &&
          trimmed->report.nodes[2].elements[0] == trimmed->report.blade_counts[0] &&
          trimmed->report.nodes[1].triangles == trimmed->report.triangles,
          "Grass filters must report surviving roots in graph order.");
    auto parent = initial;
    for (unsigned i=0; i<model_lod_count; ++i) {
        const auto ids = roots(*trimmed,i);
        check(ids.any() && (ids & ~parent).none() && ids.count() < initial.count(),"A grass LOD moved or added roots.");
        for (unsigned id=0; id<ids.size(); ++id)
            if (ids.test(id)) check(gpu_grass_hash_unit(id*8U+2U) >= .52F,"Height mask selected a short blade.");
        parent = ids;
    }
    n.back().period = GrowthPeriod::winter;
    same_mesh(*bake(r),*meadow);
    r.graph->season = Season::winter;
    r.graph->snow = 1.F;
    const auto iced = bake(r);
    same_mesh(*iced,*trimmed);
    check(iced->grass_albedo.pixels != trimmed->grass_albedo.pixels,"Winter did not reach the blade texture.");
    n[1].segments = 1;
    const auto low = bake(r);
    check(low->report.triangles[0] == low->report.blade_counts[0] && roots(*low,0) == roots(*trimmed,0),
          "One-segment grass lost blade tips or roots.");
    n.back().probability = 0.F;
    std::string error;
    GeneratedVegetationAsset empty;
    check(!generate_vegetation_asset(r,empty,error) && !error.empty(),"Empty mask should not fabricate a root.");
    n.back().input = 2;
    check(!validate_plant_graph(r,error),"Mask cycle accepted.");
    n.back().input = 1;
    n.push_back(make_growth_node(Kind::patch,4,0));
    n.back().enabled = false;
    n.push_back(make_growth_node(Kind::blades,5,4));
    n.back().enabled = false;
    check(!validate_plant_graph(r,error),"Second disabled blade chain accepted.");
}

glm::vec3 position(const CookedModelVertex& v) {
    return {v.position[0],v.position[1],v.position[2]};
}

// Compare cutout coverage in an orthographic view at a distant-tree footprint.
// Triangle count or the enclosing AABB alone would miss a hollow or bare crown.
constexpr std::size_t edge = 96;
using Footprint = std::bitset<edge*edge>;

Footprint project(const GeneratedVegetationAsset& plant, unsigned lod, float yaw, float elevation) {
    const auto& m = plant.lod_models[lod];
    const auto& sub = m.submeshes.back();
    const auto& image = plant.foliage_atlas;
    const auto& b = plant.bounds;
    const auto half = glm::length(b.extent);
    const auto right = glm::vec3(std::cos(yaw),0.F,-std::sin(yaw));
    const auto up = glm::vec3(-std::sin(yaw)*std::sin(elevation),std::cos(elevation),-std::cos(yaw)*std::sin(elevation));
    const auto at = [&](const CookedModelVertex& v) {
        const auto p = position(v)-b.center;
        return glm::vec2(float(edge)*.5F) + (float(edge)*.5F-1.F)*glm::vec2(glm::dot(right,p),glm::dot(up,p)) / half;
    };
    const auto uv = [](const CookedModelVertex& v) { return glm::vec2(v.texcoord[0],1-v.texcoord[1]); };
    const auto cross = [](glm::vec2 a,glm::vec2 c) { return a.x*c.y - a.y*c.x; };
    Footprint seen;
    const auto first = plant.recipe.archetype == VegetationArchetype::grass_tuft ? 0ULL : sub.first_index;
    for (auto i=first; i<sub.first_index+sub.index_count; i+=3) {
        const auto& a = m.vertices.at(m.indices.at(i));
        const auto& f = m.vertices.at(m.indices.at(i+1));
        const auto& c = m.vertices.at(m.indices.at(i+2));
        const auto base = at(a), ab = at(f)-base, ac = at(c)-base;
        const float det = cross(ab,ac);
        if (std::abs(det) < .00001F) continue;
        const auto lo = glm::ivec2(glm::max(glm::vec2(0),glm::min(base,glm::min(at(f),at(c)))));
        const auto hi = glm::ivec2(glm::min(glm::vec2(float(edge-1)),glm::max(base,glm::max(at(f),at(c)))));
        for (int y=lo.y; y<=hi.y; ++y) for (int x=lo.x; x<=hi.x; ++x) {
            const auto d = glm::vec2(float(x)+.5F,float(y)+.5F)-base;
            const auto u = cross(d,ac)/det, v = cross(ab,d)/det;
            if (u<0 || v<0 || u+v>1) continue;
            if (i < sub.first_index || sub.name == "bark_wood") {
                seen.set(std::size_t(y)*edge+std::size_t(x));
                continue;
            }
            const auto tex = (1-u-v)*uv(a)+u*uv(f)+v*uv(c);
            const auto pixel = std::size_t(tex.y*float(image.height))*image.width + std::size_t(tex.x*float(image.width));
            if (float(image.pixels.at(pixel*4U+3U)) >= plant.recipe.alpha_cutoff*255.F)
                seen.set(unsigned(y)*edge+unsigned(x));
        }
    }
    return seen;
}

// For a repeated tile, compare the number of opaque pixels in every cell.
// Individual blades change as the subset shrinks, but removing all plants
// on one side and overfilling the other must still lower this score.
double tile_overlap(const Footprint& near_mask, const Footprint& far_mask) {
    unsigned common = 0, total = 0;
    constexpr std::size_t cell = edge / 8;
    for (std::size_t y=0; y<edge; y+=cell) for (std::size_t x=0; x<edge; x+=cell) {
        unsigned a = 0, b = 0;
        for (std::size_t row=y; row<y+cell; ++row) for (std::size_t col=x; col<x+cell; ++col) {
            a += near_mask.test(row*edge+col);
            b += far_mask.test(row*edge+col);
        }
        common += std::min(a,b);
        total += std::max(a,b);
    }
    return double(common) / std::max(1U,total);
}

void test_sprig_profile() {
    for (unsigned size : {256U, 512U, 2048U}) {
        IconRgbaImage atlas{size,size,{}};
        atlas.pixels.resize(std::size_t(size)*size*4);
        const auto uv = tile_uv_bounds(13,size,false);
        const auto x0 = unsigned(uv.u0*float(size));
        const auto y1 = unsigned((1.F-uv.v_base)*float(size));
        const auto n = unsigned(uv.u1*float(size))-x0;
        const auto alpha = [&](unsigned x, unsigned y) -> std::uint8_t& {
            return atlas.pixels.at((std::size_t(y1-1-y)*size+x0+x)*4+3);
        };
        // Asymmetric, tapering blade with two isolated teeth near strip joints.
        for (unsigned y=0; y<n; ++y) {
            const auto radius = (n-y)*3/8;
            for (auto x=n/2-radius; x<=n/2+radius/2; ++x) alpha(x,y)=255;
        }
        alpha(n/9,n/3)=87;
        alpha(n*4/5,n/2-1)=88;
        SprigProfile profile;
        profile.measure(atlas,13,.3F,32);
        check(profile.strip(33).empty(),"Invalid row count should leave the original card.");
        for (unsigned rows : {1U,2U,3U,7U,32U}) {
            const auto widths = profile.strip(rows);
            check(widths.size()==rows+1 && widths.front()[0]>widths.back()[0] &&
                  widths.back()[1]<.7F,"Sprig did not taper toward the tip.");
            for (unsigned y=0; y<n; ++y) {
                for (unsigned x=0; x<n; ++x) {
                    if (alpha(x,y)<77) continue;
                    const auto side = x<n/2 ? 0U : 1U;
                    const auto need = 1.F-2.F*float(side ? n-1-x : x)/float(n);
                    for (const auto boundary : {y,y+1}) {
                        const float t = float(boundary*rows)/float(n);
                        const auto j = std::min(unsigned(t),rows-1);
                        const auto reach = std::lerp(widths[j][side],widths[j+1][side],t-float(j));
                        if (reach<need-1.e-6F || reach>1.F || reach<=0.F)
                            throw std::runtime_error("A visible texel crosses the fitted edge.");
                    }
                }
            }
        }
        profile.measure(atlas,16,.3F,1);
        check(profile.strip(1).empty(),"A missing tile reused a previous contour.");
    }
}

void test_projected_edges() {
    auto r = preset("inlet_sword_fern");
    r.graph->edge_coverage = 0;
    const auto reference = bake(r);
    check(reference->report.projected_canopy,"Fern needs a projection for the filtering test.");
    const auto& src = reference->foliage_atlas.pixels;
    const auto side = reference->foliage_atlas.width / 4;
    const auto threshold = r.alpha_cutoff * 255.F;
    for (const float bias : {-1.F,1.F}) {
        r.graph->edge_coverage = bias;
        const auto altered = bake(r);
        same_mesh(*reference,*altered);
        const auto& dst = altered->foliage_atlas.pixels;
        std::size_t changes = 0;
        check(src.size() == dst.size(),"Atlas resized.");
        for (std::size_t i=0; i<src.size(); ++i) {
            if (src[i] == dst[i]) continue;
            const auto x = i/4 % (side*4);
            const auto y = i/4 / (side*4);
            check(i%4 == 3 && y/side*4 + x/side >= canopy_source_tiles,
                  "Edge bias affected pigment or a near foliage cell.");
            check((src[i] >= threshold) == (dst[i] >= threshold) &&
                  (dst[i] > src[i]) == (bias > 0),"Edge bias altered the unfiltered silhouette.");
            ++changes;
        }
        check(changes > 64,"No filtered alpha response.");
    }
}

void test_canopies() {
    for (auto id : {"alpine_spruce","nordic_pine","silver_birch","ancient_oak","autumn_maple","weeping_willow",
                    "winter_bare_oak", "arid_scrub_bush","forest_hazel_bush","wild_fern_tuft",
                    "inlet_asplenium","inlet_maidenhair","inlet_sword_fern","rainforest_alocasia","wetland_reed_clump",
                    "meadow_rush_tile"}) {
        auto r = preset(id);
        const auto tree = bake(r);
        const bool bare = r.asset_slug == "winter_bare_oak";
        const bool tuft = r.archetype == VegetationArchetype::grass_tuft;
        check(tree->report.projected_canopy == (!bare && !r.grass_tile.enabled),"Wrong projection mode for " + r.asset_slug);
        if (tuft && !r.grass_tile.enabled) {
            check(tree->report.projection_triangles == std::array{0U,0U,48U,36U,20U,12U} &&
                  tree->report.wood_triangles[2] == 0, "Expected compact canopy with baked petioles for " + r.asset_slug);
        }
        for (const auto view : {glm::vec2{0,0}, {.53F,0}, {.7854F,0}, {1.27F,0}, {1.5708F,0},
                                {.32F,.58F}, {1.06F,1.15F}, {0,1.5708F}}) {
            const auto first = project(*tree,0,view.x,view.y);
            check(first.count() > 150,"Empty reference crown for " + r.asset_slug);
            for (unsigned i=1; i<model_lod_count; ++i) {
                const auto far = project(*tree,i,view.x,view.y);
                const double ratio = double(far.count()) / double(first.count());
                const double iou = double((first&far).count()) / double((first|far).count());
                if (r.grass_tile.enabled) {
                    const double overlap = tile_overlap(first,far);
                    check(ratio > .78 && ratio < 1.22 && iou > .20 && overlap > .55,
                          r.asset_slug + " LOD" + std::to_string(i) + " tile distribution " +
                          std::to_string(overlap) + " coverage " + std::to_string(ratio));
                    continue;
                }
                // Fine twigs are often subpixel and their centres can shift as
                // the parent simplifies. Thin fern leaflets need a tighter
                // total area tolerance but allow for one-pixel alignment errors.
                const bool area_ok = tuft ? ratio >= .74 && ratio <= 1.24 : ratio >= (bare ? .73 : .65) && ratio <= 1.42;
                check(area_ok && iou >= (bare ? .26 : tuft ? .40 : .48), r.asset_slug + " LOD" +
                      std::to_string(i) + " yaw " + std::to_string(view.x) + " pitch " +
                      std::to_string(view.y) + " coverage " +
                      std::to_string(ratio) + " overlap " + std::to_string(iou));
            }
        }
        if (bare) continue;
        r.graph->project_canopy = false;
        const auto direct = bake(r);
        check(!direct->report.projected_canopy && direct->report.leaf_triangles.back(),
              "Opting out of projections removed the far crown.");
    }
    // Seven surviving leaves and sixteen petioles. Budgeting by leaf count
    // alone used to discard the petioles and strand two leaves on LOD3–5.
    auto sparse = preset("rainforest_alocasia");
    sparse.graph.value().season = Season::winter;
    sparse.seed = 87628868;
    const auto report = bake(sparse)->report;
    check(report.projected_canopy && report.projection_triangles[2] == 48 &&
          report.triangles[1] > report.triangles[2], "Winter petioles should count towards the projection budget.");
}

void test_geometry() {
    for (auto preset_info : vegetation_presets()) {
        auto& r = preset_info.recipe;
        r.atlas_resolution = 512;
        r.bark_resolution = 128;
        const auto asset = bake(r);
        const auto& top = asset->lod_models.front();
        if (r.archetype == VegetationArchetype::palm_tree) {
            // Sparse fans vary a lot with azimuth. Integrate eight directions
            // across the transition from individual pinnae to whole fronds.
            std::array<std::size_t, model_lod_count> area{};
            for (unsigned i = 0; i < area.size(); ++i)
                for (unsigned v = 0; v < 8; ++v)
                    area[i] += project(*asset,i,.785398F*float(v),.13F).count();
            check(area.front() > 0, "Empty frond fan on " + r.asset_slug);
            for (unsigned i = 1; i < area.size(); ++i) {
                const double ratio = double(area[i])/double(area.front());
                check(ratio > (i <= 3 ? .73 : .51) && ratio < 1.45,
                      r.asset_slug + " fan coverage at LOD" + std::to_string(i) + " is " + std::to_string(ratio));
            }
        }
        const auto& graph = r.graph.value().nodes;
        std::vector<unsigned> faces(graph.size());
        for (unsigned first=0; first<top.indices.size(); first+=3) {
            const auto id = asset->source_node(first);
            const auto n = std::ranges::find(graph,id,&GrowthNode::id);
            check(n != graph.end(),"Missing node on a pickable triangle.");
            ++faces.at(std::size_t(n-graph.begin()));
            check((first/3 < asset->report.wood_triangles.front()) == is_growth_axis(n->kind),
                  "Picked a leaf for a woody surface or vice versa.");
        }
        for (std::size_t j=0; j<faces.size(); ++j)
            check(faces[j] == asset->report.nodes[j].triangles[0],r.asset_slug + " surface ownership mismatch.");
        check(!asset->source_node(unsigned(top.indices.size())) && !asset->source_node(1),"Invalid face selected a node.");
        for (unsigned i=0; i<model_lod_count; ++i) {
            const auto& report = asset->report;
            const auto& model = asset->lod_models[i];
            auto counted = report.projection_triangles[i];
            for (const auto& node : report.nodes) counted += node.triangles[i];
            check(report.nodes.size() == r.graph->nodes.size() && counted == report.triangles[i],
                  r.asset_slug + " per-node triangle accounting mismatch.");
            check(report.meshlets[i] && report.meshlet_vertices[i] <= report.meshlets[i]*64U &&
                  report.triangles[i] == report.wood_triangles[i] + report.leaf_triangles[i],
                  r.asset_slug + " meshlet accounting mismatch.");
            for (const auto& v : model.vertices) {
                const auto p = position(v);
                const float len = glm::length(glm::vec3(v.normal[0],v.normal[1],v.normal[2]));
                check(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                      std::isfinite(v.texcoord[0]) && std::isfinite(v.texcoord[1]) &&
                      std::abs(len - 1.F) < .002F,"Non-finite position/UV or bad normal on " + r.asset_slug);
            }
            for (std::size_t t = 0; t<model.indices.size(); t+=3) {
                const auto a = position(model.vertices.at(model.indices[t]));
                const auto b = position(model.vertices.at(model.indices[t+1]));
                const auto c = position(model.vertices.at(model.indices[t+2]));
                check(glm::length(glm::cross(b-a,c-a)) > 1.e-10F,
                      r.asset_slug + " has a collapsed face on LOD" + std::to_string(i));
            }
        }
    }
}
} // namespace

int main() {
    try {
        test_from_scratch();
        test_controls();
        test_branch_joints();
        test_planting_origin();
        test_safety();
        test_leaf_shape();
        test_fruit();
        test_legacy();
        test_evergreen_colour();
        test_seasons();
        test_gpu_masks();
        test_geometry();
        test_sprig_profile();
        test_projected_edges();
        test_canopies();
        std::cout << "Plant graph checks passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "[FAIL] " << e.what() << '\n';
        return 1;
    }
}
