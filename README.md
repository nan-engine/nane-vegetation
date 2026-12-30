# nane Vegetation Studio (`nane_vegetation_studio.exe`)

Standalone procedural vegetation authoring, 3D foliage painting, LOD optimization, and engine asset publishing suite running on the engine's Vulkan 1.3 renderer.

## Workspace

The upper toolbar opens and saves recipes, switches presets, changes the seed and foliage, frames the plant and exports the result. **Growth Graph** and **Archetype & Growth** share the upper right dock. The inspector below switches between **Node** and **Paint & Export**. **Plant output and season** contains global controls. Use **Edit** for graph undo and redo and **Window → Reset layout** to restore the docks.

The lower toolbar switches arenas. **LOD & Perf** shares the large central dock with **Live 3D Viewport**. On SDKs with studio grid support, Hero, LOD and comparison arenas use a neutral backdrop. The **Grid** button toggles the ruler. Major divisions are 0.1 m below 1 m of plant height, 1 m through 8 m and 5 m for taller plants. Each major division has ten subdivisions. Turn off **View → Studio backdrop** to inspect the plant against the outdoor sky and physical ground. Grove, forest and meadow arenas always use outdoor rendering. In MCP, pass `studio` and `ground` to `veg.set_arena` and read `arena.grid_metres` (zero when hidden).

## Grow a plant

A recipe contains the editable growth graph, dimensions, materials, seed, paint and LOD settings.
Every built-in preset is a starting document. The same generator grows a blank document, a saved
graph and a preset in the viewport and in the headless exporter.

1. Choose **Growth Graph → New plant → Broadleaf tree**. The document starts with one stem.
   Set the scale and seed in **Archetype & Growth**. Set the stem's lean, taper, profile and local curve in **Node**.
2. Select the stem, choose **+ Node → Branches**, and choose **spiral** or **whorls**.
   Set **Start** and **End** to the part of the parent that grows branches. Drag the three
   **Length along input** points to make a spreading, columnar or conical crown.
3. Add a second **Branches** node to the first. Set **Length unit** to **parent** to grow
   proportional forks. Select the forks and add **Leaf sprays**. Pick a botanical cutout
   or a procedural source such as **Grow maple**. Change count, droop, pigment and leaflet size.
   **Shape a leaf** lets you draw the outline of each leaf, adjust its width, vein pairs,
   lobing and serrations. The outline preview follows the handles while the atlas bakes.
   Set **Leaves / spray** to 1 for an individual folded leaf. Increase the count to grow
   a leader, lateral twigs, petioles and leaf blades in a shared atlas tile. Use **Leaf curl**
   for the cross fold and tip roll in the normal map. **Vein contrast** and **Weathering**
   change the pigment without adding triangles. Keep **Leaf source** on a procedural blade
   and the plant-wide foliage override on **Auto** to see these controls.
4. Add **Roots** to the stem. Their directions shape the flare at ground level. Add another
   **Roots** node to the first for smaller lateral roots. Raise the **Lift** curve for
   exposed roots or lower it to bury them. For a second trunk use **New stem at ground**. Turn on
   **Guide only** to grow along a curve without emitting its wood. Add **Fruit & cones**
   for volumetric berries, cones, coconuts or catkins on shoots. **Round bends** softens
   turns on thick limbs. **Branch collar** controls the widening and normal blend at the
   parent surface. Extra rings are limited to the nearest mesh.
5. Select **Season** in the inspector. Set **Grow during** on individual nodes to control
   flowers, autumn foliage and extra winter twigs. **Autumn response** blends summer colour
   into the autumn palette. Evergreens keep most of their original colour. To grow a deciduous
   conifer, set **Autumn response** to 1 and **Winter retention** to 0 on the needle nodes.
   **Winter retention** sets the fraction of each foliage group that can remain in winter.
   Snow cover is independent. It changes
   foliage and grass maps, adds frost to bark and builds up on the upper side of exposed branches.
6. Use **View → Hero detail** and **Wireframe** to inspect each level. Check **Cost per LOD**
   for the selected node, then **LOD & Perf** for the complete plant. Use **Save recipe as...**
   for an editable document. Set a unique slug and use **Export** to cook a game asset.

In a narrow dock, growth flows from top to bottom. Widen the graph to work left to right.
Drag a node's output to another node's input, or choose **Input** in the
inspector. One parent can feed multiple children. Ground is input 0. Drag the background to pan,
use the wheel to zoom, and use **Arrange** or **Fit** to see the whole graph. Right-click a node
to duplicate or remove a branch with its descendants. **Copy branch** and **Paste branch here**
transfer a group to another document in the same Studio session. The group retains its parameters
and gets fresh IDs. Plant-level count sources follow the destination plant. With the mouse over
the graph use **Ctrl+C** and **Ctrl+V**. Ordinary **Delete** reconnects a node's children to
its parent. Muting an axis suspends its descendants. Graph undo and redo store up to 32 edits.
Choose **Paint & Export** for the independent brush history. Save before starting another document.

**View** also controls the ground, sun, sky, voxel GI and mesh drawing. The viewport
starts with SMAA 1x. Choose **Anti-aliasing → Off** to inspect the raw mask or **SMAA T2x**
to inspect temporal filtering. A game keeps its own rendering settings.
In Hero, drag with the left mouse button to orbit. Use the right mouse button to look around,
the wheel to dolly and **F** to frame. Switch to an automatic LOD or LOD0 for painting.
With the brush off, hold **Ctrl** over a surface in Hero to see the generating node and
**Ctrl+click** to select it in the graph and inspector. Picking follows the displayed wind,
respects cutouts and uses the LOD0 surface. Choose **Hero detail → LOD0** for precise picks
if automatic distance selection has already simplified the plant.

### Compare variants

Use **Compare → Four seasons** to grow spring, summer, autumn and winter in the same light
at LOD0. The seed stays fixed. Set **Snow cover** to control winter snow. The other three
slots clear it. **Compare → Four seeds** keeps the authored season and shows the current
seed followed by the next three seeds used by the batch exporter. The lineups are built on
demand. Open **Compare** again to see the LOD0 cost of each slot and choose a plant to edit
in Hero. A slot with no active output is marked empty and the menu explains why. Export
uses the current document. Choose a slot first or use the batch command below for a set.

## How recipes become game assets

- Version 2 stores node IDs, connections, local seeds, inspector values and layout. The skeleton
  is generated once. Moving a node, reordering its record or renaming the asset keeps the same
  plant. Forks attach at remapped points on the reduced parent at each LOD.
- The authoring limits are 48 nodes, depth 12, 6,144 axes, 24,576 foliage groups, 250,000
  candidate buds and a conservative construction budget of 450,000 vertices. Counts multiply
  along paths. A cycle, incompatible link or exceeded limit yields a diagnostic. A valid graph
  with no visible output needs at least one active source before it can be cooked.
- Trunks and branches are sampled by centreline and radius error. Straight twigs can end in a
  single tip. A bare tree retains paths to spatially distributed outer shoots. Foliage uses
  nested, spatially distributed subsets. Dense broadleaf, conifer and bush crowns can reserve
  six atlas tiles for depth-adjusted projections of the actual LOD0 cutout geometry. The mix
  of shoots and slices depends on density. Sparse shrubs and individual mesh tufts use a
  smaller grid of 48, 36, 20 and 12 triangles at LOD2–5. Tufts bake the petioles together
  with the fronds. Tiles keep their distributed geometry for seamless repetition.
  Projection requires an atlas of at least 512 pixels,
  sufficient shoots and at most ten distinct sources. Disable **Project distant canopy** to
  inspect the direct geometry at all six levels. **Distant edges** adjusts the filtered
  coverage of these six projections. Use a positive value to keep fine detail visible or
  a negative one to reduce excessive coverage. Check the effect from a distance.
- A sprig atlas holds up to 16 sources, a palm atlas up to eight. Fruit uses the same material
  and atlas as foliage. In a mixed crown only LOD0 and LOD1 carry individual fruit. The foliage
  atlas, bark and blades include normal and packed occlusion/roughness maps. The included
  botanical images and procedurally drawn twigs can be mixed on the same plant.
- Broadleaf, shrub and conifer graphs fit strip edges to the baked alpha mask. Each
  side follows a separate outline with room for texture filtering. The vertex and UV
  coordinates move together, retaining the scale of the shoot and the triangle count.
  Spring and autumn hues use a summer reference for tile selection so recolouring an
  evergreen keeps the same shoot positions.
- The stock broadleaf, shrub and conifer graphs bake 2048 × 2048 foliage maps. Three
  unpacked RGBA8 maps take 48 MiB per plant before mips, bark and model data. Set
  **Atlas Res** to 1024 to reduce that to 12 MiB while experimenting with the graph.
  Use 2048 for close inspections of secondary veins, petioles, leaf teeth and needles.
- On wetland ribbons **Grow cattail** wraps the stalk and head around a curved axis.
  **Ring sides** sets the radial resolution. **Grow seed spikes** on a meadow tile draws
  separate spikelets. A sedge uses one strip across its width so additional **Segments**
  follow the bending blade along its length.
- Version 1 recipes keep their previous generator until **Convert to graph** is used. Conversion
  creates editable starting nodes and can change the silhouette. Save a new document to keep
  the original. A seasonal CLI override on a legacy file also creates a graph for that export.
  The game reads the standard cooked model, mesh, material and texture files. It never needs to
  run the graph evaluator.

## Catalogue

| Archetype | Editable presets |
| --- | --- |
| `grass_patch_gpu` | `meadow_fescue_gpu`, `steppe_dry_grass_gpu` |
| `grass_tuft` | `wild_fern_tuft`, `wetland_reed_clump`, `meadow_rush_tile`, `rainforest_alocasia`, `inlet_sword_fern`, `inlet_maidenhair`, `inlet_asplenium` |
| `bush` | `forest_hazel_bush`, `arid_scrub_bush` |
| `broadleaf_tree` | `silver_birch`, `ancient_oak`, `autumn_maple`, `winter_bare_oak`, `rainforest_fig`, `weeping_willow`, `spring_cherry` |
| `conifer_tree` | `nordic_pine`, `alpine_spruce`, `winter_spruce`, `windswept_pine` |
| `palm_tree` | `tropical_coconut_palm`, `desert_date_palm`, `rainforest_tree_fern` |

For a high pine crown, raise the start of the whorls, spread the tiers and angle the tips up.
For a spruce, grow low sweeping boughs with short upper whorls and hanging needle sprays.
Use **Growth bias** to push the trunk and branches toward a common direction. The willow uses
a separate level of long hanging branches. The cherry has different operators for blossoms,
fruit, summer leaves and autumn leaves.

## Continuous grass cover

In **Grass coverage**, enable **Seamless grass tile** for a GPU patch or a mesh tuft. The two GPU grass presets and **Meadow Rush (Mesh Tile)** open with it enabled. Previously saved recipes open with their original layout. **Preview 10 x 10 tiles** shows how neighboring tiles meet.

- **Center density** and **Edge density** set the fraction of candidate roots kept at the center and perimeter. Use 1 and 1 for a uniform meadow. Try 1 and 0.25 for dense centers, or swap them for dense edges.
- **Transition softness** widens the gradient between the two densities. Zero gives a sharp change halfway from center to edge. One spreads the transition across that entire distance.
- **Tile overlap** sets the shared fraction of the tile width, up to 0.45. Adjacent tiles gradually hand off density in that strip and at four-way corners. The displayed **Tile pitch** gives the resulting center-to-center spacing.
- **Tufts per tile** sets the mesh plant budget. Each tuft keeps its attached stems and leaves. GPU tiles use **Blade / Clump Count** as their blade budget. Both budgets apply before density and overlap.

Export the tile, select its main model in the level editor, and choose **Vegetation scatter → Placement → Tiled surface**. Set the area and click **Create vegetation layer**. The editor reads the pitch from the model and fits whole rows and columns to the rectangle. The layer inspector supports pitch, density-mask painting and import. Heightfield layers follow the local terrain triangle. The same layer loads in Play and in the standalone game. Via MCP, use `editor.landscape.scatter_model` with `procedural: true` and the exported `tile_pitch` in metres.

The **Grass Tile Meadow** project in the shared projects directory opens a 32 × 20 m hillside with three GPU density profiles and a mesh rush bed. In Play, press **1** for the view from the meadow, **2** for the overview, or **3** to look down on waves crossing the blades. Use **WASD** and the mouse to move around.

### Wind waves

Enable **Wind waves** on a GPU grass or mesh tuft recipe. **Direction** sets the direction of travel in the world's XZ plane (0° points along +X). **Wavelength** sets the distance in metres between crests, and **Wave speed** controls how quickly they cross the ground. At zero speed, the wave holds its position. **Blade bend** controls the lean. **Wind sheen** controls how strongly the blades catch the light as a crest passes. Roots stay anchored. Neighbouring assets with the same direction, wavelength and speed share one wave, including across rotated tiles and LOD changes.

Use **Preview 10 x 10 tiles** to see the wave travel. **Cook & Export** saves the controls in the recipe and writes them into the cooked grass materials. The level editor and standalone game use those materials directly. Existing recipes can enable the effect in the same panel. With voxel GI, moving blades receive indirect light and cast animated raster shadows. Static terrain and plants still supply the voxel occlusion.

## GPU grass and mesh budgets

GPU patches start with **Patch → Blades**. Add masks to keep candidate roots by seamless noise,
height, width, natural bend, radius or bands. A mask's range is normalized to the reference
distribution. Strength controls how many roots outside the range are rejected. Muting a mask
bypasses it. The patch inspector reports surviving roots after each enabled filter.

**Bend error** is a target in millimetres for piecewise linear approximation of each blade.
The generator accounts for natural curvature and the wind envelope. **Max segments** and the
coarser level caps take precedence. The same accepted root population supplies all levels.
The generator prioritizes coverage at tile boundaries and packs complete strips near each
other for the runtime's 64-vertex, 96-triangle meshlets. Blade IDs, encoded UVs, rest positions
and animated brush picking use the existing GPU grass contract. The reference shape range is
fixed by the engine. A mesh tuft with a ribbon graph gives independent dimensions.

With wind enabled, **Blade fold** and **Tip roll** vary the normals across each blade.
The rest pose and wind identifiers stay intact. **Color Variation** introduces a second
pigment on sufficiently dense patches at LOD0–2. This can add a second material group
and draw command. Set the value to zero for a single material at every distance.
The indexed fallback uses the same authored mesh and materials as the mesh shader path.

Use **Hero**, **LOD x6**, **Grove**, **2.5K** or **10K** for one asset, six forced levels,
100, 2,500 or 10,000 instances respectively. **LOD & Perf** shows triangle and submesh counts,
meshlet fill, packed vertex and texture cost, FPS, 1% low and CPU/GPU timings. The overdraw
value is an area estimate. Use GPU timings and actual visible triangles to compare workloads.
The **View** toggle switches between mesh and indexed drawing where supported. Check the mesh
draw count to verify the active path. `--mesh-shaders off` skips meshlet preparation in the
renderer. The authoring report still estimates the meshlets an enabled renderer would build.

In Hero, **Paint & Export** lets you tint, dry, prune or apply autumn colour to the crown.
Paint picks the visible alpha-tested surface. Opaque bark blocks the brush. For grass the hit is
stored in the resting pose of the wind-deformed blade. A pruning stroke removes roots. The
shared blade material uses the patch's average tint.

## Cooked Package Output Format

Exporting `<slug>` to `<project_dir>/assets/<category_subdir>/<slug>/` (or via `--out-asset-root <dir>`) produces:

- `<slug>.naneveg.json` — lossless procedural recipe + paint strokes sidecar (`schema: nane.vegetation_recipe`)
- `<slug>.naneasset.json`, `<slug>_lod1.naneasset.json`, `<slug>_lod2.naneasset.json`, `<slug>_lod3.naneasset.json`, `<slug>_lod4.naneasset.json`, `<slug>_lod5.naneasset.json`
- `<slug>.nanemesh`, `<slug>_lod1.nanemesh`, `<slug>_lod2.nanemesh`, `<slug>_lod3.nanemesh`, `<slug>_lod4.nanemesh`, `<slug>_lod5.nanemesh`
- `materials/bark.nanematerial.json`, `materials/foliage.nanematerial.json` (and/or `materials/grass_blade.nanematerial.json`) with `occlusion_in_metallic_roughness: true`
- `textures/*.nanetexture.json` + `.png` PBR texture sets (`bark_albedo/normal/orm`, `foliage_atlas/normal/orm`, `grass_albedo/normal/orm`)

Both `nane_vegetation_studio` and `nane_editor` open `.naneasset.json` / `.naneveg.json` natively via `load_cooked_model_asset`, `load_cooked_texture_asset`, `open_vegetation_package`, and `list_project_vegetation_assets`.

Export stages the recipe, materials, textures and all six LODs beside the asset root. It loads each model and texture through the engine before updating the project. Existing scene references keep their paths. A failed replacement restores the previous outputs and preserves other files in the package folder. If a studio process exits during publication, the next export to the same package recovers the interrupted update. Other instances can export different packages at the same time. If rebuilding the preview fails, the viewport keeps its last model. `veg.get_state` exposes `preview.pending` and `preview.error`. Export uses the current recipe even when the viewport still shows the previous one.

## CLI & Agent Usage

```powershell
# Launch interactive studio with validation
scripts\run_vegetation_studio_windows.cmd

# Headless generation + cook straight into a project or explicit asset root
build\windows-release\bin\nane_vegetation_studio.exe --cli-generate --preset tropical_coconut_palm --project C:\path\to\project
build\windows-release\bin\nane_vegetation_studio.exe --cli-generate --preset forest_hazel_bush --out-asset-root C:\path\to\assets

# Two seed variants, each with all four seasons and snow in winter
build\windows-release\bin\nane_vegetation_studio.exe --cli-generate --preset ancient_oak --seed 12345 --variants 2 --season all --snow 0.72 --out-asset-root C:\path\to\assets

# Inspect a saved document using mesh shaders on a supported GPU
build\windows-release\bin\nane_vegetation_studio.exe --open C:\plants\oak.naneveg.json --mesh-shaders on

# GUI + Vulkan validation smoke run
build\windows-debug\bin\nane_vegetation_studio.exe --smoke-frames 20 --validation

# Dedicated MCP stdio server (JSON-RPC 2.0, protocolVersion 2025-11-25)
build\windows-debug\bin\nane_vegetation_studio.exe --mcp-stdio --validation
```

Use `--variants 1..64` and `--season spring|summer|autumn|winter|custom|all`. Only
`--cli-generate` supports multiple outputs. A batch gives every member a distinct slug, such as
`ancient_oak_v1_autumn`. Its JSON result contains an `assets` array of paths, seeds, seasons
and per-asset reports. Each package is validated and published independently. A batch stops
at the first error and leaves earlier packages in place. With `--season all`, snow applies
only in winter. `--foliage bare` explicitly strips woody foliage regardless of season.

The crown brush groups one drag into one undo step. Use `Ctrl+Z` to undo and
`Ctrl+Y` or `Ctrl+Shift+Z` to redo. Clear Paint can be undone. The studio keeps
32 recent gestures. Samples from a reopened recipe can be undone individually.
At the 256-sample limit the current painting stays intact.

Gold dots mark recent crown picks while the studio generates the six LODs and textures in the background. The viewport updates during long drags and finishes the last edits on release. Export uses the current recipe, including dabs whose preview is still baking. `veg.get_state` reports the bake status in `preview.pending` and `preview.error`.

### Export a growth skeleton

Run from the Studio repository or use the full path to the executable.

```powershell
$studio = '.\build\windows-release\bin\nane_vegetation_studio.exe'
& $studio --export-skeleton oak.json --preset ancient_oak --season winter --seed 12345
& $studio --export-skeleton pine.json --preset nordic_pine --season winter --seed 12345
& $studio --export-skeleton spruce.json --preset winter_spruce --seed 12345
& $studio --export-skeleton custom.json --open C:\plants\my_tree.naneveg.json --season winter
```

`--export-skeleton` grows one variant without opening a window, starting Vulkan, generating
meshes or textures, or publishing a package. Success writes only the requested UTF-8 JSON file
and exits with code 0. The writer creates missing parent directories and replaces the destination
atomically. Use a separate filename from any recipe or model. Failure returns a nonzero code
and a diagnostic on stderr. Do not combine this mode with `--cli-generate`, project destinations,
`--mcp-stdio`, `--season all` or multiple variants.

Choose either `--preset` (default `silver_birch`) or `--open`. Omitted seed, season and foliage
settings come from the document. The same overrides as in Hero apply. Use a version 2 graph
for an exact match. A season override on a legacy recipe converts it to a graph for this run.
GPU blade patches, unconverted legacy recipes and runs with no axes or sprays return an error.

**JSON contract v1** uses `schema = "nane.vegetation_skeleton"`, `version = 1`, `units = "m"`
and `up = "Y"`. Coordinates are absolute in the plant's local rest space. The ground is the XZ
plane at Y = 0. The file includes `slug`, `seed`, `archetype`, `season`, `foliage_mode`,
`axes` and `sprays`. The same inputs and Studio build give deterministic growth order.

- Both arrays use `node` for the recipe's stable numeric node ID. Each record has its own
  `seed`, growth `order` within the group, selection `rank`, and nominal growth `length`.
  `parent` is a zero-based index into `axes` or `null` for a planting site. Parents precede
  their children. Ignore `parent_t` when the parent is null.
- An axis has `kind` of `stem`, `branches` or `roots`. `points` lists Hero (LOD0) ring centres
  as `[x,y,z,radius]` from base to tip. The matching `t` array increases from 0 to 1 and
  follows the original growth parameter through simplification, rounding and collar insertion.
  Interpolate at `parent_t` using these knots. Spacing can vary. The first point already
  includes the parent adjustment and any authored offset.
- `raw_points` uses the same four components for **every** original growth sample, before
  simplification, rounding, radius floors and fork support. Its knots are `i / (count - 1)`.
  Use this array with `raw_base` when fitting your own curves. To retain intentional offsets,
  move the whole child by the difference between the new and original sockets at `parent_t`.
- `guide` marks an axis used only to place descendants. `azimuth` is the growth heading in
  radians from +X towards +Z. `sides` is the Hero radial resolution. When `cone_tip` is true,
  Hero replaces the last ring with a single tip at its centre. Radii describe the tube before
  surface shaping such as fluting, base burial and local widening. Where active, `collar`
  contains `parent_tangent`, `parent_radius` and `strength`.
- A spray has `kind` of `leaves`, `needles`, `fronds`, `ribbons` or `fruit`. `base` is its Hero
  attachment at the **start** of the shoot. `raw_base` is its original growth attachment.
  `direction` is a unit vector and `roll` is in radians. `length` and `width` are full growth
  dimensions before mesh bending, ground clearance or atlas fitting. The midpoint of the
  straight shoot is `base + direction * length * 0.5`. `dry` marks a dry frond. Skip
  `pruned` records to match the brush. Seasonal retention and node activation already apply,
  so a bare winter tree may have an empty `sprays` array.

This Python helper evaluates a parent centre and radius at an attachment.

```python
from bisect import bisect_left

def socket(axis, t):
    knots, points = axis["t"], axis["points"]
    j = bisect_left(knots, t, lo=1)
    u = (t - knots[j - 1]) / (knots[j] - knots[j - 1])
    return [a + (b - a) * u for a, b in zip(points[j - 1], points[j])]
```

## Graph editing via MCP

Send each object below as the arguments of one `veg.edit_graph` call, in order. This creates
a tree without picking a preset. IDs are assigned on insertion. After an edit, read
`state.graph_editor.selected` to reference the new node.

```jsonl
{"action":"new","archetype":"broadleaf_tree"}
{"action":"add","kind":"branches","input":1,"parameters":{"count":8,"width_profile":[1.2,0.8,0.32],"attachment_bias":0.3,"curve_side":[-0.25,0.15]}}
{"action":"add","kind":"leaves","input":2,"parameters":{"count":9,"foliage_style":16}}
{"action":"output","parameters":{"season":"autumn"}}
```

- Use `update` with `id` and `parameters` to edit a single node. Use `output` for
  `season`, `snow`, `botany`, `detail`, `project_canopy` or `edge_coverage` (−1 to 1).
  Use `autumn_response` and `winter_keep` (0 to 1) on individual foliage nodes.
  Use `connect` with `id` and
  `input` to reparent a node. A supplied `count` selects the local count unless a
  `source` is also provided. Query `recipe.graph.nodes` for the complete parameters.
- For a custom leaf use `foliage_style: 22` with `leaf_profile` (three widths), `leaf_width`
  (width relative to length), `vein_pairs`, `lobe_depth` and `serration`. Fruit nodes have
  a separate `fruit` enum with `berry`, `cone`, `coconut` and `catkin` options.
- Other actions are `clear`, `convert`, `select`, `toggle`, `duplicate`, `duplicate_branch`, `copy_branch`, `paste_branch`,
  `delete`, `delete_branch`, `arrange`, `undo`, `redo` and `view`. Pass `visible` and
  `inspector` booleans to `view`. The `new` action resets the document. The `clear`
  action retains the dimensions and materials.
- Set `background` to true to coalesce graph edits. Read `veg.get_state` until
  `preview.pending` is false and check `preview.error` before inspecting the result.
  The report describes the last successful preview. `report.nodes` contains element and
  triangle counts for each ID and LOD. Add `report.projection_triangles` once per LOD
  when summing node costs. GPU masks list the count before level selection.
- For a fixed view use `veg.set_arena` with `mode`, optional `spacing`, `mesh_shaders`,
  `ground`, `wireframe`, `voxel_gi`, `sun_hour`, `sky_intensity`, `aa` (`off`, `smaa`,
  `smaa_t2x`) and Hero `lod` (-1 for automatic, 0 through 5 for a fixed level).
- To select the node under a point in a ready Hero view at Auto or LOD0, pass
  `{"action":"pick","x":0.5,"y":0.5}` to `veg.edit_graph`. Coordinates span 0 to 1
  from the upper left of the 3D image. Read `state.graph_editor.selected` for the ID.
- Compare with `veg.set_arena` and `mode` set to `seasons` or `variants`. Wait for
  `preview.pending` to clear, then inspect `arena.comparison` for the seed, season,
  snow, triangle count and error of each slot. Pass `{"action":"choose_variant","index":2}`
  to `veg.edit_graph` to open the third slot in Hero.

## MCP tools

1. `veg.list_presets` — List all 25 built-in presets across the 6 archetypes.
2. `veg.get_state` — Return active `recipe`, `bounds`, `report`, `arena`, `camera`, `lighting`, `paint_brush`, and `metrics`.
3. `veg.apply_preset` — Switch active preset by `preset_id` with optional `seed`.
4. `veg.set_recipe` — Merge partial or full recipe JSON changes and regenerate LODs.
5. `veg.randomize_seed` — Assign a new deterministic seed and rebuild.
6. `veg.paint_foliage` — Apply a 3D spherical stroke (`tint`, `autumn`, `dry`, `prune_bare`).
7. `veg.clear_paint` — Remove all paint/pruning strokes.
8. `veg.set_arena` — Switch between `hero_single`, `lod_lineup`, `seasons`, `variants`, `grove_100`, `forest_2500`, `meadow_10000`.
9. `veg.set_camera` — Position/target camera, set vertical FOV, or auto-frame arena bounds.
10. `veg.export_to_project` — Export cooked engine assets + `.naneveg.json` sidecar to a project.
11. `veg.open_from_project` — Load an existing `.naneveg.json` or `.naneasset.json` package cleanly.
12. `veg.list_project_vegetation` — Scan a project's assets directory for `.naneveg.json` packages.
13. `render.get_metrics` — Live FPS, 1% low, CPU/GPU timings, culling statistics, and resident VRAM.
14. `capture.screenshot` — Capture the Vulkan frame as inline PNG `ImageContent` and optional PNG file.
15. `engine.quit` — Cleanly shut down the studio.
16. `veg.undo_paint` — Undo a brush gesture or restore a cleared crown.
17. `veg.redo_paint` — Reapply the last undone brush edit.
18. `veg.edit_graph` — Build, inspect and edit the growth graph.
19. `veg.save_recipe` — Write an editable document to `path`. Set `overwrite` to true to replace an existing file.
20. `render.reset_metrics` — Start a new FPS, timing and 1% low interval after warmup.

## Measure a recipe

From PowerShell in the repository root, use the Release build with validation disabled.
The script opens its own Studio session. Keep the window size and display scale constant.

```powershell
$runs = .\scripts\benchmark_vegetation_studio.ps1 -Case meadow,distant,spruce,oak -Backend both
$runs | Format-Table case,source,backend,fps,low,cpu_ms,gpu_ms,resolution,present
$runs[0].trials | ConvertTo-Json -Depth 16
```

Use `-Case all` for 19 fixed views. Measurements default to indexed drawing with AA off.
Use `-AntiAliasing smaa` to match the viewport default or `-AntiAliasing smaa_t2x` to
include temporal filtering. Each result records the active AA mode. Use `-Backend both`
on a mesh-capable device to test each path with GPU visibility. Add `-ReferenceAssets C:\old\assets`
to open the matching `models/vegetation/<slug>/<slug>.naneveg.json` before each current preset.
The script checks seed and effective spacing across recipes. Tree spacing is at least the model
footprint multiplied by 1.15 plus 0.8 m. Use `-FreezeWind` for static grass. A distant view
initializes LOD history before each path. The script checks that the visible triangle count
for one recipe stays constant across runs and drawing paths. Each path warms up for
3.35 seconds and runs three five-second intervals by default. Each interval resets the
renderer counters before measuring. `render.get_metrics.interval` contains mean FPS and
mean CPU and GPU timings over measured frames. The 1% low uses the last 2,000 timed
frames or the whole interval if shorter. The script reports medians across intervals.
Results include per-trial visibility, LOD, resident model and texture bytes.
The visibility counters count render parts including the ground. A tree instance can
contribute both bark and foliage.

## Build and distribution

Build on Windows x64 with Visual Studio 2022 Desktop development with C++, CMake and the Release [NaneTools SDK](https://github.com/nan-engine/nane/blob/main/docs/ENGINE_MODULES.md). Run `scripts\build_windows.cmd` from this repository. The application and its private runtime are in `build\windows-release\bin`. Open the studio directly or select it in Nain Launcher.

For local development the build script uses an explicit `NaneTools_DIR` first, then a local `%LOCALAPPDATA%\nane\SDK\0.1.17\windows-release\cmake` installation if present. Older SDKs retain the outdoor preview. Keep the current `nane-ui-kit` checkout next to the studio or provide `NaneUiKit_DIR` when configuring.

CTest runs the authoring/export suite and the plant graph tests. The latter exercise topology,
determinism, graph validation, seasonal output, masked blade IDs, per-node cost, meshlet budgets
and alpha-tested crown coverage from eight directions. Use a matching NaneTools configuration for
Debug or RelWithDebInfo with `-DNANE_ENABLE_ASAN=ON`. Run the ASan tests from an x64 Native
Tools prompt. To exercise the interactive preview and all 20 MCP tools, use
`scripts\vegetation_studio_mcp_smoke.ps1 -ExePath <path-to-studio> -Validation`.

To distribute a tagged build, put the application EXE, DLLs, resource directories and licenses at the root of `nane-vegetation-windows-x64.zip` and attach it to the matching GitHub Release.

## Preview providers

Build with the Nane Tools 0.1.8 Release SDK. The studio uses the official Vegetation and Scatter
1.0.0 DLLs in its private preview directory. CMake verifies the package SHA-256. For an offline
build set NANE_SCATTER_PACKAGE to the downloaded Scatter release ZIP before invoking the build script.
The studio never loads DLLs from the game being edited.
