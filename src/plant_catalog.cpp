#include "vegetation_generator.hpp"

#include <utility>

namespace nane {
namespace {
using Species = BotanicalSpecies;

// The catalog stores growth programs and material defaults. The botanical
// source is explicit and remains independent of the editable asset name.
[[nodiscard]] std::vector<VegetationPresetInfo> create_preset_catalog() {
    std::vector<VegetationPresetInfo> list;

    auto push = [&](const std::string_view id, const std::string_view label, const std::string_view category,
                    Species source, VegetationRecipe r) {
        r.asset_slug = std::string(id);
        r.display_name = std::string(label);
        if (r.archetype == VegetationArchetype::broadleaf_tree || r.archetype == VegetationArchetype::bush ||
            r.archetype == VegetationArchetype::conifer_tree)
            r.atlas_resolution = 2048;
        if (source == Species::silver_birch) {
            r.bark_resolution = 1024;
            r.color_variation = .44F;
        }
        if (r.archetype == VegetationArchetype::grass_tuft) r.lod_keep_ratios = {.73F,.49F,.32F};
        if (r.archetype == VegetationArchetype::grass_tuft || r.archetype == VegetationArchetype::bush)
            r.lod_geometric_errors = compact_plant_lod_errors;
        if (r.archetype == VegetationArchetype::palm_tree) r.lod_keep_ratios = {.85F,.70F,.50F};
        if (source == Species::alpine_spruce) r.lod_geometric_errors = {.025F,.061F,.135F};
        if (source == Species::arid_scrub) {
            // Switch before the narrow leaves disappear into the mip chain.
            // Fewer, wider sprays keep their silhouette through LOD1.
            r.lod_keep_ratios = {.45F,.28F,.12F};
            r.lod_geometric_errors = {.010F,.020F,.058F};
        }
        if (!r.graph) r.graph = make_plant_graph(r, source);
        list.push_back(VegetationPresetInfo{
            .id = std::string(id),
            .label = std::string(label),
            .category = std::string(category),
            .recipe = sanitize_vegetation_recipe(std::move(r)),
        });
    };

    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::grass_patch_gpu;
        r.seed = 101U;
        r.height_meters = 0.55F;
        r.canopy_radius_meters = 1.65F;
        r.grass_blade_count = 768U;
        r.grass_tile.enabled = true;
        r.grass_wind.enabled = true;
        r.grass_wind.sheen = .235F;
        r.color_variation = .46F;
        r.grass_wind.wavelength = 7.2F;
        r.leaf_base_srgb = {0.14F, 0.32F, 0.076F};
        r.leaf_tip_srgb = {0.459F, 0.74F, 0.231F};
        r.autumn_amount = 0.F;
        r.dryness_amount = .065F;
        r.foliage_gloss = 0.22F;
        r.lod_keep_ratios = {.86F,.68F,.49F};
        r.lod_geometric_errors = {.009F,.022F,.066F};
        r.collision_kind = VegetationCollisionKind::none;
        push("meadow_fescue_gpu", "Meadow Fescue (GPU Grass)", "Grass", Species::fescue_grass, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::grass_patch_gpu;
        r.seed = 202U;
        r.height_meters = 0.62F;
        r.canopy_radius_meters = 1.65F;
        r.grass_blade_count = 512U;
        r.grass_tile.enabled = true;
        r.grass_wind.enabled = true;
        r.grass_wind.sheen = .195F;
        r.grass_wind.wavelength = 8.7F;
        r.leaf_base_srgb = {0.40F, 0.36F, 0.15F};
        r.leaf_tip_srgb = {0.68F, 0.56F, 0.24F};
        r.dryness_amount = 0.55F;
        r.foliage_gloss = 0.10F;
        r.lod_keep_ratios = {.87F,.70F,.50F};
        r.lod_geometric_errors = {.012F,.028F,.072F};
        r.collision_kind = VegetationCollisionKind::none;
        push("steppe_dry_grass_gpu", "Steppe Dry Grass (GPU)", "Grass", Species::steppe_grass, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::grass_tuft;
        r.seed = 303U;
        r.height_meters = 0.92F;
        r.canopy_radius_meters = 0.72F;
        r.grass_blade_count = 34U;
        r.leaf_base_srgb = {0.11F, 0.32F, 0.09F};
        r.leaf_tip_srgb = {0.30F, 0.60F, 0.18F};
        r.crown_ao = 0.48F;
        r.foliage_gloss = 0.24F;
        r.atlas_resolution = 1024U;
        r.collision_kind = VegetationCollisionKind::none;
        push("wild_fern_tuft", "Wild Fern Clump", "Tuft", Species::woodland_fern, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::grass_tuft;
        r.seed = 404U;
        r.height_meters = 1.45F;
        r.canopy_radius_meters = 0.80F;
        r.bark_color_srgb = {0.26F, 0.16F, 0.09F};
        r.grass_blade_count = 44U;
        r.leaf_base_srgb = {0.18F, 0.36F, 0.13F};
        r.leaf_tip_srgb = {0.54F, 0.52F, 0.20F};
        r.dryness_amount = 0.20F;
        r.foliage_gloss = 0.20F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::none;
        push("wetland_reed_clump", "Wetland Reed Clump", "Tuft", Species::wetland_reed, r);
        r.grass_tile.enabled = true;
        r.grass_wind.enabled = true;
        r.grass_wind.sheen = .22F;
        r.height_meters = 0.50F;
        r.canopy_radius_meters = 0.36F;
        r.grass_blade_count = 20U;
        r.cluster_scale = 0.65F;
        r.dryness_amount = 0.09F;
        r.leaf_base_srgb = {.157F,.283F,.084F};
        r.leaf_tip_srgb = {.48F,.655F,.21F};
        r.atlas_resolution = 1024U;
        r.bark_resolution = 256U;
        push("meadow_rush_tile", "Meadow Rush (Mesh Tile)", "Grass", Species::wetland_reed, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::bush;
        r.seed = 505U;
        r.height_meters = 1.65F;
        r.canopy_radius_meters = 1.30F;
        r.trunk_radius_meters = 0.055F;
        r.bark_color_srgb = {0.26F, 0.20F, 0.14F};
        r.primary_branches = 8U;
        r.branch_spread = 0.92F;
        r.cluster_scale = 1.04F;
        r.leaf_base_srgb = {0.13F, 0.32F, 0.10F};
        r.leaf_tip_srgb = {0.34F, 0.58F, 0.16F};
        r.crown_ao = 0.52F;
        r.foliage_gloss = 0.18F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::bounds_box;
        push("forest_hazel_bush", "Forest Hazel Bush", "Bush", Species::hazel_shrub, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::bush;
        r.seed = 606U;
        r.height_meters = 1.12F;
        r.canopy_radius_meters = 1.08F;
        r.trunk_radius_meters = 0.050F;
        r.bark_color_srgb = {0.36F, 0.31F, 0.25F};
        r.primary_branches = 7U;
        r.branch_spread = 0.98F;
        r.foliage_mode = VegetationFoliageMode::sparse;
        r.foliage_density = 1.18F;
        r.leaf_base_srgb = {0.25F, 0.34F, 0.18F};
        r.leaf_tip_srgb = {0.46F, 0.48F, 0.28F};
        r.dryness_amount = 0.40F;
        r.crown_ao = 0.44F;
        r.foliage_gloss = 0.10F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::bounds_box;
        push("arid_scrub_bush", "Arid Scrub Bush", "Bush", Species::arid_scrub, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::broadleaf_tree;
        r.seed = 1337U;
        r.height_meters = 8.8F;
        r.canopy_radius_meters = 2.51F;
        r.trunk_radius_meters = 0.149F;
        r.bark_color_srgb = {0.82F, 0.80F, 0.76F};
        r.primary_branches = 10U;
        r.fork_asymmetry = .28F;
        r.trunk_curve = .36F;
        r.trunk_lean = .315F;
        r.branch_levels = 3U;
        r.branch_spread = 0.82F;
        r.branch_droop = 0.28F;
        r.leaf_base_srgb = {0.18F, 0.44F, 0.13F};
        r.leaf_tip_srgb = {0.42F, 0.68F, 0.20F};
        r.foliage_gloss = 0.20F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("silver_birch", "Silver Birch", "Broadleaf", Species::silver_birch, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::broadleaf_tree;
        r.seed = 2401U;
        r.height_meters = 10.8F;
        r.canopy_radius_meters = 4.4F;
        r.trunk_radius_meters = 0.46F;
        r.trunk_flare = 0.56F;
        r.bark_color_srgb = {0.26F, 0.21F, 0.16F};
        r.primary_branches = 8U;
        r.branch_levels = 3U;
        r.branch_spread = 0.98F;
        r.leaf_base_srgb = {0.10F, 0.29F, 0.09F};
        r.leaf_tip_srgb = {0.28F, 0.50F, 0.15F};
        r.crown_ao = 0.58F;
        r.foliage_gloss = 0.18F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("ancient_oak", "Ancient Oak", "Broadleaf", Species::ancient_oak, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::broadleaf_tree;
        r.seed = 3107U;
        r.height_meters = 7.8F;
        r.canopy_radius_meters = 3.2F;
        r.trunk_radius_meters = 0.24F;
        r.bark_color_srgb = {0.32F, 0.26F, 0.22F};
        r.primary_branches = 6U;
        r.branch_levels = 3U;
        r.branch_spread = 0.82F;
        r.leaf_base_srgb = {0.15F, 0.34F, 0.08F};
        r.leaf_tip_srgb = {0.40F, 0.65F, 0.14F};
        r.leaf_autumn_srgb = {0.84F, 0.16F, 0.07F};
        r.autumn_amount = 0.78F;
        r.crown_ao = 0.48F;
        r.foliage_gloss = 0.20F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("autumn_maple", "Autumn Sugar Maple", "Broadleaf", Species::sugar_maple, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::broadleaf_tree;
        r.seed = 4096U;
        r.height_meters = 9.0F;
        r.canopy_radius_meters = 3.5F;
        r.trunk_radius_meters = 0.36F;
        r.trunk_flare = 0.48F;
        r.bark_color_srgb = {0.24F, 0.21F, 0.19F};
        r.primary_branches = 7U;
        r.branch_levels = 4U;
        r.branch_spread = 0.92F;
        r.graph = make_plant_graph(r,BotanicalSpecies::ancient_oak);
        r.graph->season = Season::winter;
        r.graph->snow = .31F;
        r.lod_geometric_errors = {.024F,.057F,.114F};
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("winter_bare_oak", "Winter Bare Oak (Leafless)", "Broadleaf", Species::ancient_oak, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::conifer_tree;
        r.seed = 5150U;
        r.height_meters = 11.6F;
        r.canopy_radius_meters = 2.65F;
        r.trunk_radius_meters = 0.24F;
        r.bark_color_srgb = {0.42F, 0.25F, 0.16F};
        r.whorl_count = 8U;
        r.branch_droop = 0.18F;
        r.leaf_base_srgb = {0.09F, 0.24F, 0.10F};
        r.leaf_tip_srgb = {0.18F, 0.38F, 0.16F};
        r.crown_ao = 0.50F;
        r.foliage_gloss = 0.22F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("nordic_pine", "Nordic Scots Pine", "Conifer", Species::nordic_pine, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::conifer_tree;
        r.seed = 6022U;
        r.height_meters = 12.8F;
        r.canopy_radius_meters = 2.2F;
        r.trunk_radius_meters = 0.26F;
        r.bark_color_srgb = {0.24F, 0.18F, 0.14F};
        r.whorl_count = 15U;
        r.branch_droop = 0.48F;
        r.leaf_base_srgb = {0.07F, 0.20F, 0.13F};
        r.leaf_tip_srgb = {0.16F, 0.34F, 0.22F};
        r.crown_ao = 0.54F;
        r.foliage_gloss = 0.20F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("alpine_spruce", "Alpine Blue Spruce", "Conifer", Species::alpine_spruce, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::palm_tree;
        r.seed = 7777U;
        r.height_meters = 9.2F;
        r.canopy_radius_meters = 3.35F;
        r.trunk_radius_meters = 0.21F;
        r.trunk_lean = 0.42F;
        r.trunk_curve = 0.62F;
        r.bark_color_srgb = {0.46F, 0.39F, 0.31F};
        r.frond_count = 30U;
        r.frond_arch = 0.58F;
        r.dry_skirt_ratio = 0.18F;
        r.leaf_base_srgb = {0.14F, 0.40F, 0.11F};
        r.leaf_tip_srgb = {0.38F, 0.64F, 0.17F};
        r.crown_ao = 0.46F;
        r.foliage_gloss = 0.42F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("tropical_coconut_palm", "Tropical Coconut Palm", "Palm", Species::coconut_palm, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::palm_tree;
        r.seed = 8888U;
        r.height_meters = 7.6F;
        r.canopy_radius_meters = 2.95F;
        r.trunk_radius_meters = 0.27F;
        r.trunk_lean = 0.18F;
        r.trunk_curve = 0.28F;
        r.bark_color_srgb = {0.37F, 0.28F, 0.20F};
        r.frond_count = 36U;
        r.frond_arch = 0.46F;
        r.dry_skirt_ratio = 0.28F;
        r.leaf_base_srgb = {0.19F, 0.39F, 0.16F};
        r.leaf_tip_srgb = {0.42F, 0.56F, 0.24F};
        r.dryness_amount = 0.18F;
        r.crown_ao = 0.48F;
        r.foliage_gloss = 0.32F;
        r.atlas_resolution = 1024U;
        r.bark_resolution = 512U;
        r.collision_kind = VegetationCollisionKind::trunk_cylinder;
        push("desert_date_palm", "Desert Date Palm", "Palm", Species::date_palm, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::broadleaf_tree;
        r.seed = 913U;
        r.height_meters = 14.5F;
        r.canopy_radius_meters = 5.9F;
        r.trunk_radius_meters = 0.69F;
        r.buttress_reach_meters = 3.2F;
        r.trunk_flare = 0.60F;
        r.primary_branches = 9;
        r.branch_levels = 3;
        r.branch_spread = 1.02F;
        r.fork_asymmetry = .80F;
        r.bark_style = 6;
        r.foliage_style = 10;
        r.bark_color_srgb = {0.43F, 0.38F, 0.30F};
        r.leaf_base_srgb = {0.20F, 0.32F, 0.105F};
        r.leaf_tip_srgb = {0.48F, 0.55F, 0.22F};
        r.autumn_amount = 0;
        r.foliage_density = 1.22F;
        r.cluster_scale = 1.02F;
        r.bark_resolution = 1024;
        r.graph = make_plant_graph(r, Species::ancient_oak);
        r.foliage_style = 0; // Use the generated fig blades until the artist selects a photo.
        push("rainforest_fig", "Buttressed Rainforest Fig", "Tree", Species::ancient_oak, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::palm_tree;
        r.seed = 614U;
        r.height_meters = 4.4F;
        r.canopy_radius_meters = 3.0F;
        r.trunk_radius_meters = 0.15F;
        r.frond_count = 19;
        r.frond_arch = 0.92F;
        r.dry_skirt_ratio = 0.08F;
        r.bark_style = 5;
        r.foliage_style = 6;
        r.atlas_resolution = 2048;
        r.bark_color_srgb = {0.29F, 0.23F, 0.17F};
        r.leaf_base_srgb = {0.22F, 0.37F, 0.12F};
        r.leaf_tip_srgb = {0.54F, 0.62F, 0.25F};
        r.autumn_amount = 0;
        push("rainforest_tree_fern", "Cyathea Tree Fern", "Palm", Species::coconut_palm, std::move(r));
    }
    {
        VegetationRecipe r{};
        r.archetype = VegetationArchetype::grass_tuft;
        r.seed = 791U;
        r.height_meters = 1.75F;
        r.canopy_radius_meters = 1.28F;
        r.grass_blade_count = 12;
        r.cluster_scale = 1.04F;
        r.bark_color_srgb = {0.28F, 0.37F, 0.13F};
        r.foliage_style = 7;
        r.leaf_base_srgb = {0.18F, 0.31F, 0.13F};
        r.leaf_tip_srgb = {0.43F, 0.54F, 0.22F};
        r.autumn_amount = 0;
        r.foliage_gloss = 0.25F;
        r.collision_kind = VegetationCollisionKind::none;
        push("rainforest_alocasia", "Elephant Ear", "Tuft", Species::woodland_fern, std::move(r));
    }

    for (const auto style : {8U, 9U, 11U}) {
        VegetationRecipe r{};
        const bool sword = style == 8U;
        const bool nest = style == 11U;
        r.archetype = VegetationArchetype::grass_tuft;
        r.foliage_style = style;
        r.seed = 1709U * style;
        r.height_meters = nest ? 1.17F : sword ? 0.93F : 0.62F;
        r.canopy_radius_meters = nest ? 0.80F : sword ? 0.78F : 0.64F;
        r.frond_count = nest ? 17U : sword ? 29U : 33U;
        r.frond_arch = nest ? 0.65F : sword ? 0.80F : 0.42F;
        r.foliage_gloss = nest ? 0.60F : sword ? 0.32F : 0.16F;
        r.bark_style = 5U;
        r.bark_color_srgb = nest ? glm::vec3(.36F,.29F,.13F) : glm::vec3(.24F,.17F,.08F);
        r.leaf_base_srgb = nest ? glm::vec3(.36F,.46F,.15F) : sword ? glm::vec3(.23F,.39F,.14F) : glm::vec3(.31F,.44F,.22F);
        r.leaf_tip_srgb = {.52F,.61F,.25F};
        r.autumn_amount = 0.0F;
        r.color_variation = .48F;
        r.collision_kind = VegetationCollisionKind::none;
        push(nest ? "inlet_asplenium" : sword ? "inlet_sword_fern" : "inlet_maidenhair",
             nest ? "Bird's Nest Fern" : sword ? "Creeping Sword Fern" : "Delta Maidenhair", "Tuft", Species::woodland_fern, std::move(r));
    }
    {
        auto r = new_vegetation_recipe(VegetationArchetype::broadleaf_tree);
        r.seed = 3718; r.height_meters = 8.9F; r.canopy_radius_meters = 4.35F;
        r.trunk_radius_meters = .46F; r.primary_branches = 8; r.branch_spread = .96F;
        r.trunk_lean = .32F; r.trunk_flare = .57F;
        r.bark_color_srgb = {.28F,.25F,.18F}; r.leaf_base_srgb = {.23F,.36F,.105F};
        r.leaf_tip_srgb = {.60F,.73F,.245F}; r.color_variation = .41F;
        r.graph = make_plant_graph(r,Species::weeping_willow);
        push("weeping_willow","Weeping Willow","Broadleaf",Species::weeping_willow,std::move(r));
    }
    {
        auto r = new_vegetation_recipe(VegetationArchetype::broadleaf_tree);
        r.seed = 861; r.height_meters = 5.1F; r.canopy_radius_meters = 3.27F;
        r.trunk_radius_meters = .245F; r.primary_branches = 7; r.branch_spread = 1.1F;
        r.trunk_flare = .41F; r.bark_color_srgb = {.32F,.20F,.17F};
        r.leaf_base_srgb = {.24F,.295F,.103F}; r.leaf_tip_srgb = {.42F,.64F,.238F};
        r.leaf_autumn_srgb = {.92F,.231F,.069F}; r.atlas_resolution = 2048U;
        // Small petals leave gaps between the depth slices. Keep some of
        // the branching inflorescences through the third transition.
        r.lod_keep_ratios[2] = .164F;
        r.graph = make_plant_graph(r,Species::flowering_cherry);
        push("spring_cherry","Flowering Cherry","Broadleaf",Species::flowering_cherry,std::move(r));
    }
    {
        auto r = new_vegetation_recipe(VegetationArchetype::conifer_tree);
        r.seed = 6022; r.height_meters = 10.84F; r.canopy_radius_meters = 2.6F;
        r.whorl_count = 14; r.branch_droop = .56F;
        r.bark_color_srgb = {.31F,.245F,.17F}; r.leaf_base_srgb = {.08F,.24F,.17F};
        r.leaf_tip_srgb = {.26F,.45F,.35F};
        r.graph = make_plant_graph(r,Species::alpine_spruce);
        r.graph->snow = .78F; r.graph->season = Season::winter;
        push("winter_spruce","Snow-laden Spruce","Conifer",Species::alpine_spruce,std::move(r));
    }
    {
        auto r = new_vegetation_recipe(VegetationArchetype::conifer_tree);
        r.seed = 5746; r.height_meters = 7.65F; r.canopy_radius_meters = 3.55F;
        r.whorl_count = 7; r.trunk_radius_meters = .285F; r.trunk_curve = .86F;
        r.bark_color_srgb = {.48F,.28F,.19F}; r.leaf_base_srgb = {.129F,.256F,.095F};
        r.leaf_tip_srgb = {.31F,.44F,.20F};
        r.graph = make_plant_graph(r,Species::nordic_pine);
        for (auto& n : r.graph->nodes) {
            if (n.kind == GrowthKind::stem) {
                n.tropism = {.34F,0,.19F}; n.noise = .031F;
                n.curve_side = {-.103F,.164F}; n.curve_lift = {.07F,-.095F};
                n.pitch = 76; n.bend = .092F; n.yaw = 35;
            } else if (n.kind == GrowthKind::branches) {
                n.tropism = {.52F,-.075F,.25F};
                if (n.layout == Phyllotaxis::whorls) {
                    n.width = .43F; n.taper = .29F;
                    n.pitch = 21; n.start = .56F; n.end = .996F; n.tip_pitch = 12;
                    n.attachment_bias = .21F; n.width_profile = {1.23F,1.F,.78F};
                    n.profile = {.96F,1.F,.65F};
                } else if (n.input != r.graph->nodes.front().id) {
                    n.taper = .39F;
                }
            }
        }
        push("windswept_pine","Windswept Pine","Conifer",Species::nordic_pine,std::move(r));
    }
    return list;
}

} // namespace

const std::vector<VegetationPresetInfo>& vegetation_presets() {
    static const std::vector<VegetationPresetInfo> kCatalog = create_preset_catalog();
    return kCatalog;
}

} // namespace nane
