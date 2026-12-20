#include "vegetation_generator.hpp"

#include <algorithm>
#include <utility>

namespace nane {
namespace {
using Kind = GrowthKind;
using Basis = LengthBasis;
using Layout = Phyllotaxis;
using Species = BotanicalSpecies;
}

GrowthNode make_growth_node(GrowthKind kind, std::uint32_t id, std::uint32_t input) {
    GrowthNode n{};
    n.id = id;
    n.input = input;
    n.kind = kind;
    n.label = std::string(growth_names.at(std::to_underlying(kind)));
    n.position = {input ? 200.F : 0.F, 0.F};
    switch (kind) {
    case Kind::stem:
        n.variation = .02F; n.jitter = 0; n.noise = .012F;
        n.segments = 16; n.sides = 14;
        break;
    case Kind::branches:
        n.count = 5; n.start = .34F; n.end = .98F;
        n.basis = Basis::parent; n.length = .46F; n.width = .43F;
        n.pitch = 22; n.tip_pitch = 52; n.layout = Layout::alternate;
        n.sweep = 115; n.jitter = .48F; n.bend = -.055F;
        n.segments = 4; n.sides = 5; n.taper = .15F;
        break;
    case Kind::roots:
        n.count = 7; n.start = .015F; n.end = .048F; n.layout = Layout::radial;
        n.basis = Basis::canopy; n.length = .33F; n.width = .6F;
        n.pitch = -9; n.tip_pitch = -18; n.segments = 5; n.sides = 6;
        n.taper = .035F; n.jitter = .55F; n.noise = .065F;
        break;
    case Kind::leaves:
    case Kind::needles:
        n.start = .18F; n.count = 7; n.basis = Basis::canopy;
        n.length = .21F; n.width = .88F; n.pitch = 10; n.tip_pitch = 38;
        n.layout = Layout::alternate; n.sweep = 142; n.jitter = .75F;
        n.gravity = .19F; n.bend = .07F; n.twist = 1.14F;
        n.segments = 2; n.sides = 3;
        if (kind == Kind::needles) {
            n.foliage_style = 4;
            n.autumn_response = .04F; n.winter_keep = 1; n.width = .62F; n.gravity = .12F;
            n.twist = .72F; n.pitch = -24; n.tip_pitch = 19;
        }
        break;
    case Kind::fronds:
        n.count = 24; n.start = .985F; n.basis = Basis::canopy;
        n.length = 1.F; n.width = .25F; n.pitch = 7; n.tip_pitch = 77;
        n.gravity = 1; n.twist = .68F; n.jitter = .36F;
        n.segments = 9; n.autumn_response = .06F; n.winter_keep = 1;
        break;
    case Kind::ribbons:
        n.count = 24; n.basis = Basis::height; n.length = 1.13F; n.width = .29F;
        n.pitch = 30; n.tip_pitch = 83; n.bend = .16F; n.gravity = .33F;
        n.offset = .055F; n.segments = 6; n.jitter = .55F; n.twist = .54F;
        n.winter_keep = .62F;
        break;
    case Kind::fruit:
        n.autumn_response = 0;
        n.count = 4; n.start = .54F; n.end = .94F;
        n.basis = Basis::metres; n.length = .095F; n.width = .92F;
        n.pitch = -62; n.tip_pitch = -52; n.layout = Layout::spiral;
        n.segments = 4; n.sides = 6; n.variation = .23F;
        n.pigment = {.82F,.15F,.063F}; n.pigment_mix = .98F;
        break;
    case Kind::patch:
        n.label = "Root distribution";
        break;
    case Kind::blades:
        n.label = "Adaptive blades"; n.segments = 3;
        break;
    case Kind::mask:
        n.label = "Density mask"; n.patchiness = .65F; n.start = .35F;
        break;
    }
    return n;
}

PlantGraph make_empty_plant(const VegetationRecipe& r) {
    PlantGraph graph;
    if (r.archetype == VegetationArchetype::grass_patch_gpu) {
        graph.botany = BotanicalSpecies::fescue_grass;
        graph.nodes = {make_growth_node(Kind::patch, 1, 0), make_growth_node(Kind::blades, 2, 1)};
    } else if (r.archetype == VegetationArchetype::grass_tuft) {
        graph.botany = Species::woodland_fern;
        graph.nodes = {make_growth_node(Kind::ribbons, 1, 0)};
    } else {
        if (r.archetype == VegetationArchetype::palm_tree) graph.botany = Species::coconut_palm;
        if (r.archetype == VegetationArchetype::conifer_tree) graph.botany = Species::alpine_spruce;
        if (r.archetype == VegetationArchetype::bush) graph.botany = Species::hazel_shrub;
        graph.nodes = {make_growth_node(Kind::stem, 1, 0)};
    }
    return graph;
}

VegetationRecipe new_vegetation_recipe(VegetationArchetype archetype) {
    VegetationRecipe r;
    r.archetype = archetype;
    r.asset_slug = "new_" + std::string(to_token(archetype));
    r.bark_color_srgb = {.38F,.28F,.205F};
    r.autumn_amount = 0.F;
    r.dryness_amount = 0.F;
    switch (archetype) {
    case VegetationArchetype::grass_patch_gpu:
        r.display_name = "New grass tile";
        r.lod_keep_ratios = {.86F,.68F,.49F};
        r.lod_geometric_errors = {.009F,.022F,.066F};
        r.height_meters = .55F;
        r.canopy_radius_meters = 1.65F;
        r.grass_tile.enabled = r.grass_wind.enabled = true;
        r.collision_kind = VegetationCollisionKind::none;
        break;
    case VegetationArchetype::grass_tuft:
        r.display_name = "New herb";
        r.lod_geometric_errors = compact_plant_lod_errors;
        r.lod_keep_ratios = {.73F,.49F,.32F};
        r.height_meters = r.canopy_radius_meters = .64F;
        r.trunk_radius_meters = .02F;
        r.grass_blade_count = 20;
        r.collision_kind = VegetationCollisionKind::none;
        break;
    case VegetationArchetype::bush:
        r.display_name = "New shrub";
        r.lod_geometric_errors = compact_plant_lod_errors;
        r.height_meters = 1.5F;
        r.canopy_radius_meters = .93F;
        r.trunk_radius_meters = .048F;
        r.collision_kind = VegetationCollisionKind::none;
        break;
    case VegetationArchetype::broadleaf_tree:
        r.display_name = "New tree";
        break;
    case VegetationArchetype::conifer_tree:
        r.display_name = "New conifer";
        r.height_meters = 12.F;
        r.trunk_lean = .025F;
        r.trunk_curve = .06F;
        r.whorl_count = 12;
        r.leaf_base_srgb = {.10F,.25F,.13F};
        r.leaf_tip_srgb = {.32F,.54F,.26F};
        break;
    case VegetationArchetype::palm_tree:
        r.lod_keep_ratios = {.85F,.70F,.50F};
        r.display_name = "New palm";
        r.height_meters = 6.8F;
        r.trunk_radius_meters = .17F;
        r.trunk_flare = .19F;
        break;
    }
    r.graph = make_empty_plant(r);
    r.graph->season = Season::summer;
    if (archetype == VegetationArchetype::palm_tree) r.graph->nodes.front().taper = .78F;
    return sanitize_vegetation_recipe(std::move(r));
}

// These are editable starting documents. Only the graph evaluator creates
// geometry. No preset id or species is consulted when growing an axis.
PlantGraph make_plant_graph(const VegetationRecipe& r, BotanicalSpecies species) {
    PlantGraph g;
    g.botany = species;
    g.nodes.reserve(max_growth_nodes);
    const auto add = [&](Kind kind, unsigned input, const char* label) -> GrowthNode& {
        auto& n = g.nodes.emplace_back(make_growth_node(kind, unsigned(g.nodes.size()) + 1U, input));
        n.label = label;
        return n;
    };

    if (r.archetype == VegetationArchetype::grass_patch_gpu) {
        auto& patch = add(Kind::patch, 0, "Root distribution");
        patch.patch_scale = species == Species::steppe_grass ? 3.F : 5.F;
        unsigned input = patch.id;
        if (species == Species::steppe_grass) {
            auto& mask = add(Kind::mask, input, "Dry patches");
            mask.patch_scale = 3.F; mask.patchiness = .49F;
            input = mask.id;
        }
        auto& blades = add(Kind::blades, input, "Adaptive blades");
        blades.blade_error_mm = species == Species::steppe_grass ? 15.F : 13.F;
        blades.twist = species == Species::steppe_grass ? 1.13F : .93F;
        blades.rounding = .84F;
    } else if (r.archetype == VegetationArchetype::grass_tuft) {
        const bool reed = species == Species::wetland_reed;
        const bool broad = r.foliage_style == 7;
        const bool nest = r.foliage_style == 11;
        const bool lace = r.foliage_style == 9;
        unsigned petioles = 0;
        const bool stalk = broad || lace || r.foliage_style == 8 || nest;
        if (reed && !r.grass_tile.enabled) g.edge_coverage = -.16F;
        if (r.foliage_style == 8) g.edge_coverage = .98F;
        if (stalk) {
            auto& stems = add(Kind::stem, 0, "Petioles");
            stems.source = broad ? CountSource::clump : CountSource::fronds;
            stems.pitch = broad ? 26.F : 15.F; stems.tip_pitch = 83.F;
            stems.length = broad ? .59F : lace ? .38F : nest ? .12F : .25F;
            stems.width = broad ? .056F : .018F;
            stems.segments = 2; stems.sides = 3;
            stems.offset = nest ? .07F : .13F; stems.bend = -.045F;
            stems.noise = .04F; stems.taper = .46F; stems.variation = .3F;
            stems.jitter = .55F;
            petioles = stems.id;
        }
        auto& leaves = add(Kind::ribbons, petioles, reed ? "Arching rushes" : "Rosette");
        if (stalk) {
            leaves.start = 1; leaves.count = 1; leaves.offset = 0;
            leaves.pitch = broad ? 6.F : lace ? 4.F : 19.F;
            leaves.tip_pitch = nest ? 85.F : 63.F;
            leaves.layout = Layout::fan; leaves.sweep = 0;
            leaves.length = broad ? .78F : lace ? .8F : nest ? 1.11F : 1.04F;
            leaves.width = broad ? .76F : nest ? .42F : lace ? .5F : .235F;
            leaves.bend = broad ? .13F : .22F; leaves.gravity = broad ? .21F : .4F;
            leaves.segments = nest ? 6 : 5;
        } else {
            leaves.source = CountSource::clump;
            leaves.width = reed ? (r.grass_tile.enabled ? .082F : .135F) : .32F;
            leaves.pitch = reed ? 54.F : 19.F; leaves.tip_pitch = 85;
            leaves.bend = reed ? .05F : .21F; leaves.gravity = reed ? .12F : .35F;
            leaves.offset = reed ? .36F : .09F; leaves.twist = reed ? .58F : .7F;
            leaves.segments = 4; leaves.variation = .25F;
        }
        if (reed) {
            leaves.segments = 6;
            if (r.grass_tile.enabled) {
                leaves.pitch = 30.F; leaves.tip_pitch = 81.F;
                leaves.gravity = .23F; leaves.bend = .109F; leaves.noise = .092F;
                leaves.twist = .99F; leaves.variation = .31F; leaves.width = .106F;
                leaves.jitter = .71F;
            } else {
                leaves.pitch = 38.F; leaves.gravity = .19F; leaves.twist = .92F;
                leaves.bend = .092F; leaves.width = .089F;
            }
            auto& tips = add(Kind::ribbons, 0, "New shoots");
            tips.count = r.grass_tile.enabled ? 3 : 9;
            tips.width = r.grass_tile.enabled ? .064F : .09F; tips.pitch = 76; tips.tip_pitch = 89;
            tips.length = 1.28F; tips.offset = .23F; tips.gravity = .06F;
            tips.bend = .04F; tips.segments = 3; tips.tint = .34F;
            auto& spikes = add(Kind::ribbons, 0, "Seed spikes");
            spikes.pigment_mix = 1.F; spikes.start = .2F; spikes.offset = .315F;
            spikes.twist = .93F; spikes.winter_keep = .91F;
            if (!r.grass_tile.enabled) {
                spikes.foliage_style = cattail_style;
                spikes.pigment = {.43F,.248F,.106F}; spikes.count = 9;
                spikes.width = .071F; spikes.length = 1.37F; spikes.leaflets = 28;
                spikes.pitch = 80; spikes.tip_pitch = 88; spikes.jitter = .265F;
                spikes.noise = .028F; spikes.variation = .13F;
                spikes.bend = 0; spikes.gravity = .018F; spikes.sides = 5; spikes.segments = 2;
            } else {
                spikes.foliage_style = 21; spikes.segments = 3;
                spikes.pigment = {.71F,.53F,.22F};
                spikes.count = 3; spikes.width = .092F;
                spikes.pitch = 64.F; spikes.tip_pitch = 83.F; spikes.jitter = .59F;
                spikes.bend = .066F; spikes.gravity = .13F; spikes.length = 1.61F;
                spikes.noise = .081F; spikes.leaflets = 18; spikes.variation = .28F;
            }
        }
    } else if (r.archetype == VegetationArchetype::palm_tree) {
        auto& stem = add(Kind::stem, 0, "Ringed trunk");
        const bool fern = r.foliage_style == 6;
        // Height includes the crown. Leave headroom for upright new spears
        // and keep the frond fan close to the authored canopy diameter.
        stem.length = fern ? .83F : .862F;
        stem.taper = .78F; stem.segments = 22; stem.noise = .004F;
        auto& fronds = add(Kind::fronds, stem.id, "Frond spiral");
        fronds.source = CountSource::fronds;
        fronds.width = species == Species::date_palm ? .357F : .321F;
        fronds.length = species == Species::date_palm ? 1.135F : 1.064F;
        fronds.profile = {.89F, 1.034F, .67F};
        fronds.pitch = -5; fronds.tip_pitch = 62; fronds.segments = 8;
        fronds.gravity = 1.35F; fronds.twist = .89F;
        if (r.foliage_style == 0) {
            auto& young = add(Kind::fronds,stem.id,"Unfurling spears");
            young.count = 4; young.width = .195F; young.start = .996F;
            young.length = .591F; young.pitch = 71; young.tip_pitch = 86;
            young.gravity = .49F; young.tint = .29F; young.segments = 5;
            young.yaw = -77; young.variation = .29F;
            const bool date = species == Species::date_palm;
            auto& stems = add(Kind::branches,stem.id,"Fruit stalks");
            stems.basis = Basis::metres; stems.length = date ? .91F : .48F;
            stems.pitch = date ? -27.F : -14.F; stems.tip_pitch = -11;
            stems.start = .97F; stems.end = .993F; stems.count = date ? 4 : 3;
            stems.segments = 3; stems.sides = 4; stems.width = .21F;
            stems.bend = .13F; stems.taper = .34F; stems.layout = Layout::radial;
            auto& fruit = add(Kind::fruit,stems.id,date ? "Date clusters" : "Coconuts");
            fruit.fruit = date ? FruitForm::catkin : FruitForm::coconut;
            fruit.count = date ? 3 : 4; fruit.length = date ? .37F : .294F;
            fruit.width = date ? .36F : .79F; fruit.winter_keep = .67F;
            fruit.pitch = -54.F; fruit.tip_pitch = -73; fruit.jitter = .48F;
            fruit.pigment = date ? std::array{.84F,.46F,.115F} : std::array{.52F,.48F,.132F};
            fruit.segments = 4; fruit.sides = date ? 6 : 8;
        }
    } else if (r.archetype == VegetationArchetype::conifer_tree) {
        const bool pine = species == Species::nordic_pine;
        auto& stem = add(Kind::stem, 0, "Leader");
        stem.noise = pine ? .009F : .003F; stem.taper = .021F;
        stem.segments = 18; stem.sides = 13;
        auto& whorl = add(Kind::branches, stem.id, pine ? "Irregular whorls" : "Sweeping boughs");
        whorl.source = CountSource::whorls; whorl.layout = Layout::whorls; whorl.per_whorl = pine ? 5 : 6;
        whorl.start = pine ? .39F : .075F; whorl.end = .985F;
        whorl.length = pine ? 1.08F : 1.12F; whorl.width = pine ? .39F : .21F;
        whorl.basis = Basis::canopy; whorl.jitter = pine ? .88F : .58F;
        whorl.pitch = pine ? 4.F : -6.F; whorl.tip_pitch = pine ? 54.F : 29.F;
        whorl.profile = pine ? std::array{.68F, 1.F, .38F} : std::array{1.F, .63F, .052F};
        whorl.bend = pine ? -.076F : -.047F; whorl.gravity = .09F; whorl.taper = .065F;
        whorl.variation = pine ? .35F : .16F; whorl.segments = 6; whorl.sides = 5;
        whorl.noise = pine ? .028F : .016F; whorl.rounding = .85F;
        whorl.curve_lift = pine ? std::array{-.11F,.05F} : std::array{-.171F,-.102F};
        whorl.width_profile = {1.F,.91F,.38F};
        auto& sprays = add(Kind::needles, whorl.id, pine ? "Needle fans" : "Pendent sprays");
        sprays.foliage_style = pine ? 17U : 18U;
        sprays.leaflets = pine ? 38 : 39;
        sprays.leaflet_scale = pine ? 1.14F : .84F;
        sprays.start = pine ? .38F : .15F;
        sprays.count = pine ? 8 : 7;
        sprays.pitch = pine ? 4.F : -37.F; sprays.tip_pitch = pine ? 33.F : 9.F;
        sprays.length = pine ? .374F : .46F; sprays.width = pine ? .85F : .72F;
        sprays.sweep = 135; sprays.gravity = pine ? .075F : .22F;
        sprays.profile = {1.F, 1.05F, .73F}; sprays.jitter = .81F;
        sprays.twist = pine ? 1.11F : .94F;
        if (!pine) {
            sprays.length = .49F; sprays.start = .10F;
            sprays.pitch = -41; sprays.tip_pitch = 2;
            sprays.bend = .043F;
        }
        auto& ends = add(Kind::needles, whorl.id, "Lit tips");
        ends.start = .67F; ends.count = 3; ends.pitch = 9; ends.tip_pitch = 39; ends.segments = 1;
        ends.length = pine ? .30F : .29F; ends.width = .81F; ends.sweep = 106;
        ends.foliage_style = pine ? 17 : 18; ends.leaflets = pine ? 32 : 42;
        ends.tint = .21F; ends.gravity = .075F;
        auto& leader = add(Kind::needles, stem.id, "Crown spike");
        leader.start = .91F; leader.count = 21; leader.pitch = 34; leader.tip_pitch = 83;
        leader.layout = Layout::spiral; leader.length = .24F; leader.profile = {1.F,.87F,.64F};
        leader.foliage_style = ends.foliage_style; leader.leaflets = ends.leaflets;
        auto& stubs = add(Kind::branches, stem.id, "Old snags");
        stubs.start = .07F; stubs.end = whorl.start + .12F; stubs.count = pine ? 12 : 5;
        stubs.basis = Basis::canopy; stubs.length = .133F; stubs.width = .18F;
        stubs.pitch = -18; stubs.tip_pitch = 21; stubs.layout = Layout::spiral;
        stubs.variation = .65F; stubs.segments = 2; stubs.sides = 4;
        stubs.taper = .52F; stubs.bend = .12F; stubs.noise = .078F;
        auto& tips = add(Kind::branches, whorl.id, pine ? "Ascending forks" : "Lateral combs");
        tips.count = pine ? 4 : 2; tips.width = pine ? .47F : .44F; tips.length = pine ? .38F : .28F;
        tips.pitch = pine ? 21.F : -18.F; tips.tip_pitch = pine ? 67.F : 4.F;
        // The fine forks sit inside the sprays. Spend the bend segments on the exposed fans.
        tips.jitter = .71F; tips.segments = 2; tips.sides = 3;
        tips.taper = .081F;
        tips.start = pine ? .31F : .32F; tips.bend = -.071F; tips.sweep = 147;
        if (pine) tips.end = .92F;
        auto& buds = add(Kind::needles,tips.id,pine ? "New candles" : "Lower needles");
        buds.count = pine ? 4 : 3; buds.start = pine ? .09F : .22F; buds.gravity = pine ? .03F : .32F;
        buds.pitch = pine ? 19.F : -39.F; buds.tip_pitch = pine ? 69.F : -15.F;
        buds.length = pine ? .381F : .43F; buds.width = pine ? .91F : .82F;
        buds.alignment = pine ? .47F : .11F; buds.sweep = 137; buds.tint = pine ? .115F : -.115F;
        buds.foliage_style = pine ? 17U : 18U;
        buds.leaflets = pine ? 34 : 35;
        buds.segments = 1;
        if (pine) {
            buds.end = .86F;
            buds.leaflet_scale = 1.12F;
            buds.width_profile = {.90F,1.05F,.68F};
            buds.twist = 1.03F;
        } else {
            auto& shade = add(Kind::needles,whorl.id,"Inner drooping combs");
            shade.foliage_style = 18; shade.leaflets = 39;
            shade.leaflet_scale = .84F;
            shade.count = 5; shade.start = .066F; shade.end = .66F;
            shade.yaw = 67; shade.pitch = -61; shade.tip_pitch = -27;
            shade.layout = Layout::spiral; shade.alignment = .16F;
            shade.length = .352F; shade.width = .83F; shade.variation = .27F;
            shade.gravity = .17F; shade.tint = -.048F; shade.twist = 1.24F;
            shade.segments = 1;
        }
        auto& buttress = add(Kind::roots, stem.id, "Root flare");
        buttress.length = .36F; buttress.width = .56F;
        buttress.start = .008F; buttress.end = .023F;
        buttress.variation = .51F; buttress.jitter = .84F;
        buttress.noise = .107F; buttress.twist = -.61F;
        buttress.count = 6; buttress.segments = 5; buttress.sides = 5;
        auto& cones = add(Kind::fruit,whorl.id,"Seed cones");
        cones.fruit = FruitForm::cone; cones.pigment = {.46F,.28F,.14F};
        cones.count = 2; cones.probability = pine ? .18F : .13F;
        cones.pitch = -77; cones.tip_pitch = -84; cones.winter_keep = .63F;
        cones.length = pine ? .112F : .172F; cones.width = pine ? .59F : .38F;
        cones.segments = 3; cones.sides = 5;
    } else if (species == Species::weeping_willow) {
        g.season = Season::summer;
        auto& trunk = add(Kind::stem,0,"Pollard trunk");
        trunk.length = .525F; trunk.taper = .48F; trunk.noise = .054F;
        auto& roots = add(Kind::roots,trunk.id,"Root plate");
        roots.length = .46F; roots.variation = .43F; roots.width = .76F;
        auto& limbs = add(Kind::branches,trunk.id,"Crown leaders");
        limbs.source = CountSource::primary; limbs.layout = Layout::spiral;
        limbs.start = .56F; limbs.pitch = 34; limbs.tip_pitch = 74;
        limbs.basis = Basis::canopy; limbs.length = .765F; limbs.width = .70F;
        limbs.profile = {.93F,1.F,.82F};
        limbs.segments = 7; limbs.sides = 7; limbs.bend = .059F;
        auto& arches = add(Kind::branches,limbs.id,"Arches");
        arches.count = 7; arches.length = .951F; arches.width = .5F;
        arches.start = .32F; arches.pitch = 8; arches.tip_pitch = 29;
        arches.jitter = .85F; arches.variation = .36F; arches.bend = .17F;
        arches.sweep = 194; arches.gravity = .24F; arches.segments = 5;
        auto& canes = add(Kind::branches,arches.id,"Pendent switches");
        canes.basis = Basis::height; canes.length = .348F; canes.width = .26F;
        canes.count = 6; canes.variation = .39F; canes.start = .33F; canes.end = 1;
        canes.probability = .82F; canes.profile = {.5F,.69F,1.24F};
        canes.pitch = -81; canes.tip_pitch = -76; canes.jitter = .22F;
        canes.bend = -.031F; canes.noise = .013F; canes.tropism = {.078F,0,.01F};
        canes.segments = 3; canes.sides = 3;
        auto& curtain = add(Kind::leaves,canes.id,"Hanging leaves");
        curtain.foliage_style = 19; curtain.leaflets = 18;
        curtain.start = 0; curtain.count = 11; curtain.pitch = -48; curtain.tip_pitch = -82;
        curtain.length = .176F; curtain.width = .56F; curtain.layout = Layout::spiral;
        curtain.segments = 1; curtain.gravity = .08F; curtain.jitter = .34F;
        auto& top = add(Kind::leaves,arches.id,"Sun leaves");
        top.foliage_style = 19; top.leaflets = 23; top.length = .256F;
        top.count = 21; top.start = .037F; top.pitch = 21; top.tip_pitch = -37;
        top.layout = Layout::spiral; top.tint = .18F; top.gravity = .31F;
    } else if (species == Species::flowering_cherry) {
        g.season = Season::spring;
        auto& trunk = add(Kind::stem,0,"Twisted trunk");
        trunk.length = .526F; trunk.taper = .291F; trunk.noise = .061F; trunk.segments = 13;
        trunk.tropism = {-.14F,0,.07F};
        add(Kind::roots,trunk.id,"Surface roots");
        auto& main = add(Kind::branches,trunk.id,"Open vase");
        main.layout = Layout::spiral; main.source = CountSource::primary; main.width = .73F;
        main.basis = Basis::canopy; main.length = .774F; main.pitch = 24; main.tip_pitch = 73;
        main.start = .55F; main.taper = .18F; main.sweep = 175; main.profile = {1.03F,1,.838F};
        main.bend = -.062F; main.noise = .056F; main.segments = 8; main.sides = 8;
        auto& forks = add(Kind::branches,main.id,"Canopy forks");
        forks.length = .696F; forks.width = .52F; forks.count = 7; forks.sweep = 174;
        forks.taper = .21F; forks.pitch = 16; forks.tip_pitch = 42; forks.profile = {1,1,.779F};
        forks.bend = .024F; forks.variation = .287F; forks.jitter = .85F;
        auto& spurs = add(Kind::branches,forks.id,"Flowering spurs");
        spurs.length = .444F; spurs.width = .45F; spurs.count = 5; spurs.variation = .29F;
        spurs.pitch = -19; spurs.tip_pitch = 44; spurs.segments = 2; spurs.sides = 3;
        spurs.jitter = .83F; spurs.layout = Layout::spiral;
        auto& blossom = add(Kind::leaves,spurs.id,"Spring bloom");
        blossom.foliage_style = 20; blossom.period = GrowthPeriod::spring;
        blossom.layout = Layout::spiral; blossom.jitter = .93F;
        blossom.pigment = {1.F,.661F,.74F}; blossom.pigment_mix = .94F;
        blossom.count = 7; blossom.length = .234F; blossom.width = .95F;
        blossom.pitch = -34; blossom.tip_pitch = 69; blossom.leaflets = 22;
        blossom.leaflet_scale = 1.415F; blossom.gravity = .12F;
        auto& buds = add(Kind::leaves,forks.id,"Early blossom");
        buds.foliage_style = 20; buds.period = GrowthPeriod::spring;
        buds.pigment = {.93F,.34F,.46F}; buds.pigment_mix = .90F;
        buds.count = 12; buds.leaflets = 24; buds.length = .253F; buds.pitch = -12;
        buds.leaflet_scale = 1.31F;
        auto& leaf = add(Kind::leaves,spurs.id,"Summer sprays");
        leaf.foliage_style = custom_leaf_style; leaf.period = GrowthPeriod::summer;
        leaf.count = 9; leaf.leaflets = 14; leaf.length = .19F; leaf.layout = Layout::spiral;
        leaf.outline = {{.69F,.97F,.53F},.58F,.03F,.083F,8};
        auto& golden = add(Kind::leaves,spurs.id,"Autumn sprays");
        const auto id = golden.id;
        golden = leaf; golden.id = id; golden.label = "Autumn sprays";
        golden.period = GrowthPeriod::autumn;
        auto& shoots = add(Kind::leaves,forks.id,"Leaf buds");
        shoots.foliage_style = 14; shoots.period = GrowthPeriod::in_leaf;
        shoots.count = 10; shoots.leaflets = 12; shoots.length = .16F;
        auto& cherries = add(Kind::fruit,forks.id,"Summer cherries");
        cherries.count = 2; cherries.period = GrowthPeriod::summer;
        cherries.probability = .48F; cherries.length = .038F;
        cherries.pigment = {.73F,.037F,.056F}; cherries.segments = 3; cherries.sides = 5;
    } else {
        const bool bush = r.archetype == VegetationArchetype::bush;
        const bool birch = species == Species::silver_birch;
        const bool maple = species == Species::sugar_maple;
        const bool fig = r.foliage_style == 10;
        const bool dry = species == Species::arid_scrub;
        // A sparse shrub seen from above needs gaps between the projected
        // shoots, even when the texture is minified.
        if (dry) g.edge_coverage = -.45F;
        auto& trunk = add(Kind::stem, 0, bush ? "Basal shoots" : "Trunk");
        trunk.length = bush ? .79F : birch ? .95F : maple ? .67F : .60F;
        trunk.noise = bush ? .058F : birch ? .023F : .036F;
        if (birch) {
            trunk.curve_lift = {.021F,-.076F};
            trunk.curve_side = {.004F,-.039F};
        }
        trunk.taper = bush ? .071F : birch ? .045F : .16F;
        trunk.segments = bush ? 8 : 17; trunk.sides = bush ? 6 : 15;
        if (bush) {
            trunk.source = CountSource::primary;
            trunk.width = dry ? .42F : .62F;
            trunk.noise = dry ? .042F : .031F;
            trunk.width_profile = {.78F,1.F,.59F};
            trunk.curve_lift = {-.16F,.042F};
            trunk.pitch = dry ? 24.F : 44.F; trunk.tip_pitch = 82; trunk.offset = dry ? .1F : .075F;
            trunk.variation = .25F; trunk.bend = -.1F; trunk.jitter = .56F;
        } else {
            auto& roots = add(Kind::roots, trunk.id, "Surface roots");
            roots.length = birch ? .22F : .37F; roots.width = fig ? .89F : .58F;
            roots.variation = .44F; roots.jitter = .78F;
            roots.end = fig ? .19F : .052F;
        }
        auto& limbs = add(Kind::branches, trunk.id, bush ? "Side shoots" : "Scaffold");
        limbs.basis = Basis::canopy; limbs.layout = bush ? Layout::alternate : Layout::spiral;
        limbs.source = bush ? CountSource::local : CountSource::primary;
        limbs.count = dry ? 4 : 5;
        limbs.end = .995F; limbs.taper = .24F;
        limbs.segments = bush ? 3 : 7; limbs.sides = bush ? 4 : 8;
        if (birch) {
            // Rising limbs carry arching forks. Only their fine flexible
            // ends hang below horizontal.
            limbs.length = .911F; limbs.width = .467F; limbs.start = .29F;
            limbs.pitch = 36; limbs.tip_pitch = 64; limbs.profile = {.85F,1.F,.48F};
            limbs.bend = .008F; limbs.noise = .039F; limbs.variation = .214F;
        } else if (fig) {
            limbs.length = .976F; limbs.width = .657F; limbs.start = .331F;
            limbs.pitch = 26; limbs.tip_pitch = 51; limbs.profile = {.856F,1,.84F};
            limbs.bend = -.039F; limbs.noise = .071F;
        } else {
            limbs.length = bush ? (dry ? .42F : .36F) : maple ? .85F : .965F;
            limbs.width = bush ? .47F : .59F; limbs.start = bush ? .27F : .285F;
            limbs.pitch = maple ? 24.F : 14.F; limbs.tip_pitch = bush ? 49.F : 53.F;
            limbs.profile = {1.F, 1.F, .77F};
            limbs.bend = -.061F; limbs.noise = bush ? .062F : .071F;
        }
        unsigned twigs = limbs.id;
        if (!bush) {
            auto& forks = add(Kind::branches, limbs.id, "Forks");
            forks.count = birch ? 4 : 5; forks.sweep = 167;
            forks.start = birch ? .35F : .23F; forks.pitch = birch ? 17.F : 9.F;
            forks.tip_pitch = birch ? 46.F : 49.F; forks.length = birch ? .515F : .57F;
            forks.width = .57F; forks.alignment = birch ? .195F : .13F;
            if (birch) { forks.profile = {.87F,.97F,1.09F}; forks.bend = .071F; }
            forks.noise = .074F; forks.segments = 5; forks.sides = 5;
            forks.jitter = .74F; forks.variation = .33F;
            if (fig) {
                forks.length = .56F; forks.pitch = 24; forks.tip_pitch = 44;
                forks.profile = {.94F,1.F,.829F}; forks.variation = .283F;
            }
            auto& tips = add(Kind::branches, forks.id, birch ? "Hanging twigs" : "Twigs");
            tips.width = .55F; tips.sides = 3; tips.jitter = .81F;
            if (birch) {
                tips.count = 3; tips.length = .96F; tips.segments = 3;
                tips.pitch = -39; tips.tip_pitch = -11; tips.start = .29F; tips.end = 1;
                tips.gravity = .46F; tips.sweep = 121; tips.bend = .131F;
                tips.noise = .047F; tips.alignment = .21F; tips.variation = .353F;
            } else {
                tips.count = 4; tips.length = .596F; tips.segments = 2;
                tips.pitch = 14; tips.tip_pitch = 52; tips.gravity = .08F; tips.sweep = 127;
                tips.noise = .085F; tips.alignment = .15F;
            }
            twigs = tips.id;
            if (fig) {
                tips.count = 3; tips.length = .53F; tips.pitch = 4; tips.tip_pitch = 29;
                tips.gravity = .05F;
                auto& aerial = add(Kind::branches, limbs.id, "Aerial roots");
                aerial.count = 2; aerial.pitch = -87; aerial.tip_pitch = -88; aerial.gravity = .1F;
                aerial.basis = Basis::height; aerial.length = .284F; aerial.width = .123F;
                aerial.variation = .53F; aerial.segments = 3; aerial.sides = 3; aerial.bend = 0;
                aerial.jitter = .15F; aerial.noise = .023F;
            }
            auto& inner = add(Kind::leaves, forks.id, "Inner foliage");
            inner.count = birch ? 5 : 7; inner.length = birch ? .21F : .25F; inner.tint = -.18F;
            inner.gravity = birch ? .24F : .15F;
            if (birch) { inner.start = .26F; inner.width = .91F; inner.variation = .275F; }
            if (fig) { inner.length = .314F; inner.width = .97F; }
            inner.layout = Layout::spiral; inner.jitter = .94F; inner.segments = 1;
            if (!fig) {
                inner.foliage_style = birch ? 14 : maple ? 16 : 15;
                inner.leaflets = birch ? 20 : maple ? 14 : 19;
            }
            auto& secondary = add(Kind::branches, trunk.id, "Crown fill");
            secondary.basis = Basis::canopy; secondary.count = birch ? 13 : 11;
            secondary.start = birch ? .35F : .47F; secondary.end = 1;
            secondary.pitch = birch ? 17.F : 12.F; secondary.tip_pitch = birch ? 61.F : 69.F;
            secondary.layout = Layout::spiral; secondary.yaw = 83; secondary.segments = 4;
            secondary.width = .34F; secondary.length = birch ? .82F : .94F;
            secondary.profile = birch ? std::array{.87F,1.F,.39F} : std::array{.89F,1.F,.72F};
            if (birch) { secondary.bend = .065F; secondary.variation = .25F; }
            if (fig) {
                secondary.count = 14; secondary.pitch = 24; secondary.tip_pitch = 67;
                secondary.length = .913F; secondary.start = .52F; secondary.profile = {.78F,1,.75F};
            }
            auto& laterals = add(Kind::branches, secondary.id, "Laterals");
            laterals.count = 4; laterals.pitch = birch ? -19.F : 19.F;
            laterals.tip_pitch = birch ? 5.F : 55.F; laterals.length = birch ? .73F : .55F;
            laterals.gravity = birch ? .29F : .035F; laterals.segments = 2; laterals.sides = 3;
            if (birch) { laterals.bend = .078F; laterals.variation = .37F; }
            auto& fill = add(Kind::leaves, laterals.id, "Side sprays");
            fill.count = birch ? 6 : 7; fill.length = birch ? .262F : .28F; fill.width = birch ? .84F : .92F;
            fill.layout = Layout::spiral; fill.jitter = .9F;
            if (!fig) { fill.foliage_style = birch ? 14 : maple ? 16 : 15; fill.leaflets = 16; }
            fill.pitch = birch ? -53.F : 22.F; fill.gravity = birch ? .41F : .13F;
            if (birch) fill.tip_pitch = -1;
            auto& top = add(Kind::leaves, trunk.id, "Leader leaves");
            top.layout = Layout::spiral; top.start = birch ? .81F : .79F; top.count = birch ? 28 : 41;
            top.length = birch ? .266F : .37F;
            if (birch) top.profile = {1.F,.94F,.54F};
            top.pitch = 24.F; top.tip_pitch = 78.F;
            if (!fig) {
                top.foliage_style = birch ? 14 : maple ? 16 : 15;
                top.leaflets = birch ? 18 : maple ? 19 : 23;
            }
            if (!fig && !birch) {
                auto& ends = add(Kind::branches, tips.id, "Short shoots");
                ends.period = GrowthPeriod::dormant;
                ends.start = .39F; ends.count = 3; ends.probability = .575F;
                ends.variation = .39F; ends.jitter = .88F; ends.sweep = 152;
                ends.width = .48F; ends.length = .54F; ends.alignment = .20F;
                ends.pitch = -4; ends.tip_pitch = 62; ends.segments = 2; ends.sides = 3;
                ends.noise = .055F; ends.bend = -.019F;
            }
        }
        auto& leaves = add(Kind::leaves, twigs, "Terminal sprays");
        leaves.start = .14F; leaves.count = dry ? 10 : bush ? 11 : 7;
        leaves.length = bush ? (dry ? .36F : .332F) : birch ? .29F : .22F;
        leaves.width = birch ? .73F : .92F;
        leaves.gravity = birch ? .37F : .14F;
        leaves.pitch = 8.F; leaves.tip_pitch = 51.F;
        leaves.variation = birch ? .306F : .29F; leaves.twist = 1.2F;
        if (bush && !dry) {
            leaves.foliage_style = custom_leaf_style;
            leaves.leaflets = 14;
            leaves.leaflet_scale = 1.12F;
            leaves.outline = {{1.19F,.96F,.28F},.93F,.025F,.057F,9};
        }
        if (dry) {
            leaves.foliage_style = custom_leaf_style;
            leaves.leaflets = 24;
            leaves.leaflet_scale = 1.13F;
            leaves.outline = {{.56F,.94F,1.09F},.49F,.04F,.029F,5};
            leaves.width = .73F;
            leaves.segments = 1;
            leaves.length = .378F;
        }
        if (!bush && !fig) {
            leaves.foliage_style = birch ? 14 : maple ? 16 : 15;
            leaves.leaflets = birch ? 21 : maple ? 10 : 15;
            leaves.layout = Layout::spiral;
            leaves.pitch = birch ? -67.F : -15.F; leaves.tip_pitch = birch ? -17.F : 46.F;
            leaves.alignment = birch ? .15F : .056F;
            if (birch) leaves.bend = .04F;
            leaves.jitter = .98F; leaves.twist = 1.46F;
        }
        if (fig) {
            for (auto& n : g.nodes) if (n.kind == Kind::leaves) {
                n.foliage_style = custom_leaf_style;
                n.outline = {{.91F,.96F,.42F},.59F,.014F,.008F,8};
                n.leaflets = n.id == leaves.id ? 16 : 21;
                n.leaflet_scale = 1.13F;
            }
            leaves.length = .208F;
            leaves.width = .95F;
        }
        if (bush) {
            auto& caps = add(Kind::leaves,trunk.id,"Terminal buds");
            const auto id = caps.id;
            caps = leaves;
            caps.id = id; caps.input = trunk.id; caps.label = "Terminal buds";
            caps.layout = Layout::spiral;
            caps.count = dry ? 8 : 6; caps.start = .72F; caps.end = 1.F;
            caps.pitch = 28.F; caps.tip_pitch = 74.F; caps.length = dry ? .22F : .249F;
            caps.tint = .17F; caps.jitter = .7F; caps.gravity = .09F;
        }
        {
            auto& blade = add(Kind::leaves,twigs,"Individual leaves");
            blade.foliage_style = leaves.foliage_style;
            blade.outline = leaves.outline;
            blade.leaflets = 1;
            blade.basis = Basis::metres;
            blade.length = dry ? .082F : bush ? .124F : birch ? .108F : maple ? .204F : fig ? .247F : .185F;
            blade.width = .94F; blade.count = dry ? 4 : bush ? 6 : fig ? 3 : 5;
            blade.layout = Layout::spiral; blade.start = .09F; blade.end = 1.F;
            blade.pitch = birch ? -32.F : -8.F; blade.tip_pitch = birch ? 11.F : 33.F;
            blade.gravity = .22F; blade.bend = .11F; blade.twist = 1.05F;
            blade.variation = .24F; blade.jitter = .93F; blade.segments = 1;
        }
        if (birch || species == Species::hazel_shrub) {
            auto& catkins = add(Kind::fruit, twigs, "Spring catkins");
            catkins.fruit = FruitForm::catkin; catkins.period = GrowthPeriod::spring;
            catkins.pigment = {.79F,.58F,.24F}; catkins.count = 2;
            catkins.length = .082F; catkins.width = .18F; catkins.probability = .22F;
            catkins.pitch = -72; catkins.tip_pitch = -86;
            catkins.segments = 3; catkins.sides = 4;
        }
        if (maple) g.season = Season::autumn;
        if (fig) for (auto& n : g.nodes) if (n.kind == Kind::leaves) {
            n.autumn_response = .07F;
            n.winter_keep = .97F;
        }
        if (r.foliage_mode == VegetationFoliageMode::bare) g.season = Season::winter;
    }
    // Assign these after the crown so adding a lateral root does not reseed
    // any branches. Use the same Roots operator for the smaller secondaries.
    if (species == Species::ancient_oak || species == Species::nordic_pine ||
        species == Species::weeping_willow) {
        const auto root = std::ranges::find(g.nodes,Kind::roots,&GrowthNode::kind);
        if (root != g.nodes.end()) {
            auto& lateral = add(Kind::roots,root->id,"Lateral roots");
            lateral.basis = Basis::parent; lateral.layout = Layout::alternate;
            lateral.start = .25F; lateral.end = .48F;
            lateral.length = .42F; lateral.width = .64F; lateral.bend = .023F;
            lateral.count = 2; lateral.probability = .59F; lateral.sweep = 88.F;
            lateral.pitch = -2.F; lateral.tip_pitch = -8.F; lateral.variation = .29F;
            lateral.noise = .09F; lateral.segments = 3; lateral.sides = 4;
        }
    }
    arrange_plant_graph(g);
    return g;
}
} // namespace nane
