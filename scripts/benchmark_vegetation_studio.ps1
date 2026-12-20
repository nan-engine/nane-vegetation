# Fixed-camera, native Windows Studio measurements. Redirect the returned objects
# through ConvertTo-Json -Depth 16 for a full report. No output files by default.
param(
    [string]$ExePath = "build\windows-release\bin\nane_vegetation_studio.exe",
    [string[]]$Case = @('meadow','distant','spruce','oak','rushfar'),
    [ValidateSet('mesh','indexed','both')][string]$Backend = 'indexed',
    [string]$ReferenceAssets,
    [ValidateRange(3,30)][int]$Runs = 3,
    [ValidateRange(1,120)][int]$Seconds = 5,
    [ValidateSet('off','smaa','smaa_t2x')][string]$AntiAliasing = 'off',
    [switch]$FreezeWind
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\vegetation_studio_mcp_session.ps1"

# Preset, arena, eye, target, spacing. Tiled assets use the pitch in their recipe.
$views = [ordered]@{
    near      = @('meadow_fescue_gpu', 'grove_100', @(0,1.1,3.7), @(0,0.18,-0.3), 4.2)
    meadow    = @('meadow_fescue_gpu', 'meadow_10000', @(0,2.2,25), @(0,1,6), 4.2)
    distant   = @('meadow_fescue_gpu', 'meadow_10000', @(8,35,39), @(0,0,0), 4.2)
    dry       = @('steppe_dry_grass_gpu', 'meadow_10000', @(0,2.2,25), @(0,1,6), 4.2)
    rush      = @('meadow_rush_tile', 'grove_100', @(0,1.3,7), @(0,0.2,0), 4.2)
    rushhill  = @('meadow_rush_tile', 'forest_2500', @(6,13,25), @(0,0,3), 1)
    rushfar   = @('meadow_rush_tile', 'forest_2500', @(6,49,8), @(0,0,0), 1)
    spruce    = @('alpine_spruce', 'forest_2500', @(0,8,175), @(0,5,70), 10.5)
    pine      = @('nordic_pine', 'grove_100', @(0,6,47), @(0,6,25), 12)
    oak       = @('ancient_oak', 'grove_100', @(0,7,74), @(0,5,22), 22)
    maple     = @('autumn_maple', 'grove_100', @(0,5,81), @(0,4,18), 15)
    birch     = @('silver_birch', 'grove_100', @(0,3,54), @(0,4,8), 12)
    bare      = @('winter_bare_oak', 'grove_100', @(0,4,54), @(0,4,8), 13)
    palm      = @('tropical_coconut_palm', 'grove_100', @(0,8,78), @(0,6,12), 13)
    hazel     = @('forest_hazel_bush', 'grove_100', @(0,1.47,29), @(0,1,4), 5.8)
    date      = @('desert_date_palm', 'grove_100', @(0,5.5,68), @(0,5,8), 11)
    fern      = @('rainforest_tree_fern', 'grove_100', @(0,3.8,65), @(0,3.2,8), 11)
    sword     = @('inlet_sword_fern', 'grove_100', @(0,1.3,7), @(0,0.2,0), 4.2)
    reed      = @('wetland_reed_clump', 'grove_100', @(0,1.4,8), @(0,0.46,0), 4.8)
}

function Get-VegetationMedian {
    param([double[]]$Values)
    if ($Values.Length -eq 0) { throw 'Cannot take the median of an empty run.' }
    [array]::Sort($Values)
    $k = $Values.Length -shr 1
    if ($Values.Length % 2) { return $Values[$k] }
    return ($Values[$k-1] + $Values[$k]) * 0.5
}

$timings = @(
    'cpu_frame_ms', 'gpu_frame_ms', 'gpu_geometry_ms',
    'gpu_shadow_ms', 'gpu_visibility_ms', 'gpu_subsurface_ms', 'gpu_postprocess_ms',
    'gpu_depth_prepass_ms', 'command_record_ms', 'fence_wait_ms', 'acquire_ms',
    'queue_submit_ms', 'present_ms'
)
$names = if ($Case -contains 'all') { $views.Keys } else { $Case }
foreach ($name in $names) {
    if (!$views.Contains($name)) { throw "Unknown case $name. Choose all or $($views.Keys -join ', ')." }
}
if ($ReferenceAssets) { $ReferenceAssets = (Resolve-Path -LiteralPath $ReferenceAssets).Path }
$startup = if ($Backend -eq 'indexed') { 'off' } else { 'on' }
$paths = if ($Backend -eq 'both') { 'mesh','indexed' } else { $Backend }
$profiles = if ($ReferenceAssets) { 'reference','catalogue' } else { 'catalogue' }

Invoke-VegetationStudioSession -ExePath $ExePath -Width 1540 -Height 920 -Mesh $startup -Body {
    $request = 1000
    $extent = $null
    $present = $null
    foreach ($name in $names) {
        $preset, $arena, $eye, $target, $spacing = $views[$name]
        $referenceSeed = $null
        $referenceSpacing = $null
        foreach ($source in $profiles) {
            if ($source -eq 'reference') {
                $file = Join-Path $ReferenceAssets "models\vegetation\$preset\$preset.naneveg.json"
                $null = Call-Tool (++$request) 'veg.open_from_project' @{path=$file}
            } else {
                $null = Call-Tool (++$request) 'veg.apply_preset' @{preset_id=$preset}
            }
            $state = Wait-VegetationPreview (++$request)
            if ($state.preview.error) { throw $state.preview.error }
            if ($FreezeWind -and $state.recipe.PSObject.Properties['grass_wind']) {
                $null = Call-Tool (++$request) 'veg.set_recipe' @{grass_wind=@{speed_mps=0.0}}
                $state = Wait-VegetationPreview (++$request)
                if ($state.preview.error) { throw $state.preview.error }
            }
            $footprint = [math]::Max(1., 2. * [math]::Max($state.bounds.extent[0], $state.bounds.extent[2]))
            $effectiveSpacing = if ($state.arena.tile_pitch_meters -gt 0) {
                $state.arena.tile_pitch_meters
            } elseif ($arena -eq 'meadow_10000') {
                [math]::Max(0.75, 0.85*$footprint)
            } else {
                [math]::Max($spacing, 1.15*$footprint + 0.8)
            }
            if ($source -eq 'reference') {
                $referenceSeed = $state.recipe.seed
                $referenceSpacing = $effectiveSpacing
            } elseif ($ReferenceAssets -and ($state.recipe.seed -ne $referenceSeed -or
                      [math]::Abs($effectiveSpacing-$referenceSpacing) -gt 0.0001)) {
                throw "Reference seed or effective spacing differs for $name. Match seed, pitch and spacing first."
            }
            $triangles = $null
            foreach ($path in $paths) {
                $wantMesh = $path -eq 'mesh'
                $settings = Call-Tool (++$request) 'veg.set_arena' @{
                    mode=$arena; spacing=$spacing; mesh_shaders=$wantMesh; aa=$AntiAliasing.ToLowerInvariant()
                }
                $activeAA = ($settings.content[0].text | ConvertFrom-Json).state.arena.aa
                if ($activeAA -ne $AntiAliasing) { throw "Unexpected anti-aliasing mode $activeAA for $name." }
                # The visibility pass retains LOD history. Approach from a distant view
                # of the entire grid so both paths start on the same side of each threshold.
                $null = Call-Tool (++$request) 'veg.set_camera' @{position=@(0,2200,500); target=@(0,0,0); fov_degrees=52.0}
                Start-Sleep -Milliseconds 300
                $null = Call-Tool (++$request) 'veg.set_camera' @{position=$eye; target=$target; fov_degrees=52.0}
                # Pause only the external sampler. The renderer keeps running uncapped.
                Start-Sleep -Milliseconds 3350
                $trials = for ($j=0; $j -lt $Runs; ++$j) {
                    $null = Call-Tool (++$request) 'render.reset_metrics' @{}
                    $watch = [Diagnostics.Stopwatch]::StartNew()
                    Start-Sleep -Seconds $Seconds
                    $m = (Call-Tool (++$request) 'render.get_metrics' @{}).content[0].text | ConvertFrom-Json
                    $watch.Stop()
                    $secondsTaken = $watch.Elapsed.TotalSeconds
                    $fps = $m.interval.average_fps
                    if ($fps -le 0 -or $m.visibility.triangles -lt 3) { throw "Missing workload for $name." }
                    if ($null -ne $triangles -and $m.visibility.triangles -ne $triangles) {
                        throw "Visible triangle count changed for $name $source ($triangles to $($m.visibility.triangles))."
                    }
                    $triangles = $m.visibility.triangles
                    $measured = $m.interval.timed_frames * $m.interval.cpu_frame_ms * 0.001
                    if ($measured -lt 0.9*$Seconds -or $measured -gt $secondsTaken + 0.5) {
                        throw "Incomplete interval for $name. Keep the window size and scene stable during the run."
                    }
                    if ($m.mesh_shaders.enabled -ne $wantMesh -or ($m.mesh_shaders.draw_commands -gt 0) -ne $wantMesh) {
                        throw "Cannot verify $path drawing on this device for $name. Use -Backend indexed for fallback."
                    }
                    if (!$extent) {
                        $extent = $m.render_extent -join 'x'
                        $present = $m.present_mode
                    }
                    if (($m.render_extent -join 'x') -ne $extent -or $m.present_mode -ne $present) {
                        throw 'Render extent or presentation mode changed during the run.'
                    }
                    $measurements = [ordered]@{
                        fps = [math]::Round($fps,2)
                        seconds = $measured
                        frames = $m.interval.timed_frames
                        percentile_samples = $m.interval.percentile_samples
                        one_percent_low_fps = [math]::Round($m.one_percent_low_fps,2)
                    }
                    foreach ($key in $timings) {
                        $measurements[$key] = [math]::Round($m.interval.$key,5)
                    }
                    $measurements.visibility = $m.visibility
                    $measurements.gpu_resources = $m.gpu_resources
                    $measurements.mesh_draws = $m.mesh_shaders.draw_commands
                    [pscustomobject]$measurements
                }
                $median = Get-VegetationMedian $trials.fps
                Write-Verbose "$name $source $path $median FPS ($extent $present)"
                [pscustomobject][ordered]@{
                    case = $name
                    source = $source
                    backend = $path
                    fps = $median
                    low = Get-VegetationMedian $trials.one_percent_low_fps
                    cpu_ms = Get-VegetationMedian $trials.cpu_frame_ms
                    gpu_ms = Get-VegetationMedian $trials.gpu_frame_ms
                    resolution = $extent
                    present = $present
                    aa = $activeAA
                    visibility = $m.visibility_backend
                    preset = $preset
                    seed = $state.recipe.seed
                    version = $state.recipe.version
                    lod_triangles = $state.report.triangles
                    arena = $arena
                    spacing = $spacing
                    effective_spacing_m = $effectiveSpacing
                    fov_degrees = 52.0
                    eye = $eye
                    target = $target
                    trials = $trials
                }
            }
        }
    }
}
