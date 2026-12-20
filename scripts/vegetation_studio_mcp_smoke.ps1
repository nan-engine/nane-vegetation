param(
    [string]$ExePath = "build\windows-debug\bin\nane_vegetation_studio.exe",
    [switch]$Validation
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

. "$PSScriptRoot\vegetation_studio_mcp_session.ps1"

Invoke-VegetationStudioSession -ExePath $ExePath -Validation:$Validation -Body {
    param([string]$tempRoot)
    $tempProject = Join-Path $tempRoot "sample_project"
    $screenshotPath = Join-Path $tempRoot "veg_lod_lineup.png"
    New-Item -ItemType Directory -Path (Join-Path $tempProject "assets") | Out-Null

    # 2. tools/list
    $toolsRes = Invoke-Mcp -Id 2 -Method "tools/list" -Params @{}
    $expectedTools = @(
        "veg.list_presets",
        "veg.get_state",
        "veg.apply_preset",
        "veg.set_recipe",
        "veg.edit_graph",
        "veg.save_recipe",
        "veg.randomize_seed",
        "veg.paint_foliage",
        "veg.clear_paint",
        "veg.undo_paint",
        "veg.redo_paint",
        "veg.set_arena",
        "veg.set_camera",
        "veg.export_to_project",
        "veg.open_from_project",
        "veg.list_project_vegetation",
        "render.get_metrics",
        "render.reset_metrics",
        "capture.screenshot",
        "engine.quit"
    )
    $actualNames = @($toolsRes.tools | ForEach-Object { $_.name })
    foreach ($tool in $expectedTools) {
        if ($actualNames -notcontains $tool) {
            throw "Missing MCP tool in tools/list: $tool"
        }
    }
    if ($actualNames.Count -ne $expectedTools.Count) {
        throw "Unexpected number of tools: $($actualNames.Count)"
    }

    # 3. veg.list_presets
    $presetsCall = Call-Tool -Id 3 -Name "veg.list_presets" -Arguments @{}
    $presetsJson = $presetsCall.content[0].text | ConvertFrom-Json
    if ($presetsJson.presets.Count -lt 25) {
        throw "Expected at least 25 presets, got $($presetsJson.presets.Count)"
    }

    # Author a tree without a preset. Consecutive edits invalidate in-flight
    # bakes, and a cycle must never reach the worker or the undo stack.
    $edits = @(
        @{ action = "new"; archetype = "broadleaf_tree" }
        @{ action = "add"; kind = "branches"; input = 1; parameters = @{
            count = 8; width_profile = @(1.2, 0.8, 0.32); attachment_bias = 0.3; curve_side = @(-0.25,0.15)
            collar = 0.5; rounding = 0.75
        } }
        @{ action = "add"; kind = "leaves"; input = 2; parameters = @{ count = 9; foliage_style = 16 } }
        @{ action = "duplicate"; id = 3 }
        @{ action = "connect"; id = 4; input = 1 }
        @{ action = "undo" }
        @{ action = "redo" }
        @{ action = "output"; parameters = @{ season = "autumn" } }
    )
    $editId = 301
    foreach ($edit in $edits) {
        $edit.background = $true
        $null = Call-Tool -Id $editId -Name "veg.edit_graph" -Arguments $edit
        $editId++
    }
    $cycle = Invoke-Mcp -Id 311 -Method "tools/call" -Params @{
        name = "veg.edit_graph"
        arguments = @{ action = "connect"; input = 2; id = 1 }
    }
    if (!$cycle.isError) { throw "Graph accepted a cycle." }
    $copy = (Call-Tool -Id 320 -Name "veg.edit_graph" -Arguments @{
        action = "duplicate_branch"; id = 2; background = $true
    }).content[0].text | ConvertFrom-Json
    $copyNodes = $copy.state.recipe.graph.nodes
    if ($copyNodes.Count -ne 6 -or $copyNodes[4].input -ne 1 -or
        $copyNodes[5].input -ne $copyNodes[4].id -or $copyNodes[5].kind -ne "leaves") {
        throw "Branch copy did not remap the descendant links."
    }
    $null = Call-Tool -Id 321 -Name "veg.edit_graph" -Arguments @{
        action = "delete_branch"; id = $copyNodes[4].id; background = $true
    }
    $recipe = Join-Path $tempRoot "tree.naneveg.json"
    $null = Call-Tool -Id 312 -Name "veg.save_recipe" -Arguments @{ path = $recipe }
    $noOverwrite = Invoke-Mcp -Id 313 -Method "tools/call" -Params @{
        name = "veg.save_recipe"
        arguments = @{ path = $recipe }
    }
    if (!$noOverwrite.isError) { throw "Saving a recipe unexpectedly replaced an existing file." }
    $snapshot = Wait-VegetationPreview -Id 314
    if ($snapshot.arena.aa -ne "smaa") { throw "The Studio should start with SMAA 1x." }
    if ($snapshot.preview.pending -or $snapshot.preview.error -or $snapshot.recipe.graph.nodes.Count -ne 4 -or
        $snapshot.recipe.graph.nodes[3].input -ne 1 -or $snapshot.recipe.graph.season -ne "autumn" -or
        !$snapshot.report.has_foliage_submesh -or $snapshot.report.meshlets[0] -lt 1) {
        throw "Growth graph did not reach a complete autumn preview. $($snapshot.preview.error)"
    }
    if ($snapshot.report.nodes.Count -ne 4 -or $snapshot.report.nodes[1].triangles[0] -lt 1) {
        throw "The preview did not report individual node costs."
    }
    $null = Call-Tool -Id 322 -Name "veg.edit_graph" -Arguments @{ action = "copy_branch"; id = 2 }
    $null = Call-Tool -Id 323 -Name "veg.edit_graph" -Arguments @{
        action = "new"; archetype = "bush"; background = $true
    }
    $null = Call-Tool -Id 324 -Name "veg.edit_graph" -Arguments @{
        action = "add"; kind = "roots"; input = 1; background = $true
    }
    $paste = (Call-Tool -Id 325 -Name "veg.edit_graph" -Arguments @{
        action = "paste_branch"; input = 1; background = $true
    }).content[0].text | ConvertFrom-Json
    $pasted = $paste.state.recipe.graph.nodes
    if ($paste.state.graph_editor.copied_nodes -ne 2 -or $pasted.Count -ne 4 -or
        $pasted[2].kind -ne "branches" -or $pasted[2].input -ne 1 -or $pasted[3].input -ne $pasted[2].id -or
        $pasted[2].curve_side[0] -ne -0.25 -or $pasted[3].foliage_style -ne 16) {
        throw "A copied branch lost its profile or internal links in another document."
    }
    $null = Call-Tool -Id 315 -Name "veg.edit_graph" -Arguments @{ action = "clear"; background = $true }
    $null = Call-Tool -Id 316 -Name "veg.open_from_project" -Arguments @{ path = $recipe }
    $restored = (Call-Tool -Id 317 -Name "veg.get_state" -Arguments @{}).content[0].text | ConvertFrom-Json
    if ($restored.recipe.graph.nodes.Count -ne 4 -or $restored.recipe.graph.nodes[3].input -ne 1 -or
        $restored.recipe.graph.nodes[1].curve_side[0] -ne -0.25 -or
        $restored.recipe.graph.nodes[1].collar -ne 0.5 -or $restored.recipe.graph.nodes[1].rounding -ne 0.75 -or
        ($restored.report.triangles -join ',') -ne ($snapshot.report.triangles -join ',')) {
        throw "The saved tree did not reproduce the worker preview."
    }
    # Keep the last complete preview while all outputs are muted. Undo must
    # recover the same plant, including when the worker finishes out of date.
    $null = Call-Tool -Id 330 -Name "veg.edit_graph" -Arguments @{ action = "toggle"; id = 1; background = $true }
    $muted = Wait-VegetationPreview -Id 331
    if (!$muted.preview.error -or ($muted.report.triangles -join ',') -ne ($restored.report.triangles -join ',')) {
        throw "An empty plant replaced the working preview."
    }
    $null = Call-Tool -Id 332 -Name "veg.edit_graph" -Arguments @{ action = "undo"; background = $true }
    $fixed = Wait-VegetationPreview -Id 333
    if ($fixed.preview.error -or !$fixed.recipe.graph.nodes[0].enabled) { throw "Preview did not recover on undo." }
    foreach ($mode in @("seasons", "variants")) {
        $null = Call-Tool -Id 334 -Name "veg.set_arena" -Arguments @{ mode = $mode }
        $lineup = Wait-VegetationPreview -Id 335
        $entries = $lineup.arena.comparison
        if ($lineup.preview.error -or $entries.Count -ne 4 -or $lineup.arena.submitted_instances -ne 4 -or
            @($entries | Where-Object { $_.error -or $_.triangles -eq 0 }).Count -ne 0) {
            throw "Failed to generate four comparison models in $mode."
        }
        if ($mode -eq "seasons" -and ($entries.season -join ',') -ne "spring,summer,autumn,winter") {
            throw "Comparison lost seasonal order."
        }
        if ($mode -eq "variants" -and @($entries.seed | Sort-Object -Unique).Count -ne 4) {
            throw "Comparison repeated a seed."
        }
        $null = Call-Tool -Id 336 -Name "veg.edit_graph" -Arguments @{ action = "choose_variant"; index = 1; background = $true }
        $picked = Wait-VegetationPreview -Id 337
        if ($picked.preview.error -or $picked.arena.mode -ne "hero_single" -or
            $picked.recipe.seed -ne $entries[1].seed -or $picked.recipe.graph.season -ne $entries[1].season -or
            $picked.report.triangles[0] -ne $entries[1].triangles) { throw "Slot 2 did not reopen in Hero." }
    }
    # 4. veg.apply_preset
    $null = Call-Tool -Id 4 -Name "veg.apply_preset" -Arguments @{
        preset_id = "tropical_coconut_palm"
        seed = 4242
    }
    # The hit is on opaque bark near the base of the leaning trunk.
    $null = Call-Tool -Id 340 -Name "veg.set_arena" -Arguments @{ mode = "hero_single"; lod = 0 }
    $null = Call-Tool -Id 341 -Name "veg.set_camera" -Arguments @{
        position = @(0.0,0.2,3.0); target = @(0.0,0.2,0.0); fov_degrees = 48.0
    }
    $null = Call-Tool -Id 342 -Name "veg.edit_graph" -Arguments @{ action = "select"; id = 2 }
    $null = Wait-VegetationPreview -Id 343
    $picked = (Call-Tool -Id 344 -Name "veg.edit_graph" -Arguments @{
        action = "pick"; x = 0.5; y = 0.5
    }).content[0].text | ConvertFrom-Json
    if ($picked.state.graph_editor.selected -ne 1 -or $picked.state.graph_editor.can_undo) {
        throw "Surface pick should select the stem without editing the graph."
    }

    # 5. veg.paint_foliage
    $null = Call-Tool -Id 5 -Name "veg.paint_foliage" -Arguments @{
        mode = "autumn"
        center = @(0.0, 5.5, 0.0)
        radius = 2.0
        strength = 0.9
    }

    $clear = (Call-Tool -Id 51 -Name "veg.clear_paint" -Arguments @{}).content[0].text | ConvertFrom-Json
    $undo = (Call-Tool -Id 52 -Name "veg.undo_paint" -Arguments @{}).content[0].text | ConvertFrom-Json
    $redo = (Call-Tool -Id 53 -Name "veg.redo_paint" -Arguments @{}).content[0].text | ConvertFrom-Json
    $restore = (Call-Tool -Id 54 -Name "veg.undo_paint" -Arguments @{}).content[0].text | ConvertFrom-Json
    if (!$clear.changed -or $clear.state.paint_brush.stroke_count -ne 0 -or
        !$undo.state.paint_brush.can_redo -or $undo.state.paint_brush.stroke_count -ne 1 -or
        $redo.state.paint_brush.stroke_count -ne 0 -or $restore.state.paint_brush.stroke_count -ne 1) {
        throw "Clear/Undo/Redo did not restore the painted crown."
    }
    $oversized = Invoke-Mcp -Id 55 -Method "tools/call" -Params @{
        name = "veg.set_recipe"
        arguments = @{ paint_strokes = (@(@{}) * 257) }
    }
    if (!$oversized.isError -or $oversized.content[0].text -notmatch '256') {
        throw "An oversized crown paint layer must be rejected before changing the recipe."
    }

    # 6. veg.set_arena
    $hero = (Call-Tool -Id 322 -Name "veg.set_arena" -Arguments @{
        mode = "hero_single"; lod = 4; ground = $false; sun_hour = 15.5; sky_intensity = 2.2; aa = "smaa_t2x"
    }).content[0].text | ConvertFrom-Json
    if ($hero.state.arena.lod -ne 4 -or $hero.state.arena.ground -or
        $hero.state.lighting.sun_hour -ne 15.5 -or $hero.state.arena.aa -ne "smaa_t2x") {
        throw "Hero view settings did not reach the preview."
    }
    $invalidPick = Invoke-Mcp -Id 345 -Method "tools/call" -Params @{
        name = "veg.edit_graph"; arguments = @{ action = "pick"; x = 0.5; y = 0.5 }
    }
    if (!$invalidPick.isError) { throw "A forced distant mesh should not pick a near growth node." }
    foreach ($bad in @(@{ lod = 6 }, @{ aa = "unknown" }, @{ ground = 3 })) {
        $bad.mode = "hero_single"
        $rejected = Invoke-Mcp -Id 323 -Method "tools/call" -Params @{ name = "veg.set_arena"; arguments = $bad }
        if (!$rejected.isError) { throw "Accepted invalid view settings." }
    }
    $null = Call-Tool -Id 6 -Name "veg.set_arena" -Arguments @{
        mode = "lod_lineup"
        ground = $true
        aa = "off"
        lod = -1
        spacing = 5.0
    }

    # 7. veg.get_state
    $stateCall = Call-Tool -Id 7 -Name "veg.get_state" -Arguments @{}
    $state = $stateCall.content[0].text | ConvertFrom-Json
    if ($state.arena.mode -ne "lod_lineup" -or $state.arena.aa -ne "off") {
        throw "Expected arena.mode == 'lod_lineup', got '$($state.arena.mode)'"
    }
    if ([int]$state.arena.submitted_instances -ne 6 -or $state.report.triangles.Count -ne 6) {
        throw "Expected six preview models and six LOD budgets."
    }
    if ([int]$state.paint_brush.stroke_count -ne 1) {
        throw "Expected stroke_count == 1, got $($state.paint_brush.stroke_count)"
    }

    # 8. veg.export_to_project
    $exportCall = Call-Tool -Id 8 -Name "veg.export_to_project" -Arguments @{
        project_dir = $tempProject
        category_subdir = "models/vegetation"
        asset_slug = "smoke_coconut_palm"
    }
    $exportPayload = $exportCall.content[0].text | ConvertFrom-Json
    if (-not (Test-Path -LiteralPath $exportPayload.lod0_model_file)) {
        throw "Missing exported .naneasset.json: $($exportPayload.lod0_model_file)"
    }
    $model = Get-Content -Raw -LiteralPath $exportPayload.lod0_model_file | ConvertFrom-Json
    if ($model.lods.Count -ne 5 -or $model.detail_aa -ne 'coverage') {
        throw "Exported asset requires five LOD references and filtered coverage."
    }
    if (-not (Test-Path -LiteralPath $exportPayload.recipe_file)) {
        throw "Missing exported .naneveg.json: $($exportPayload.recipe_file)"
    }
    $meshFiles = Get-ChildItem -LiteralPath $exportPayload.package_directory -Filter "*.nanemesh"
    if ($meshFiles.Count -lt 4) {
        throw "Expected at least 4 .nanemesh files in $($exportPayload.package_directory)"
    }

    # 9. veg.list_project_vegetation
    $listCall = Call-Tool -Id 9 -Name "veg.list_project_vegetation" -Arguments @{
        project_dir = $tempProject
    }
    $listJson = $listCall.content[0].text | ConvertFrom-Json
    $listedSlugs = @($listJson.assets | ForEach-Object { $_.asset_slug })
    if ($listedSlugs -notcontains "smoke_coconut_palm") {
        throw "Expected 'smoke_coconut_palm' in project vegetation listing."
    }

    # 10. render.get_metrics (allow brief wait for steady-state frames & arena submission)
    $reset = (Call-Tool -Id 99 -Name "render.reset_metrics" -Arguments @{}).content[0].text | ConvertFrom-Json
    if (!$reset.reset) { throw 'Renderer did not start a new measurement interval.' }
    $metricsJson = $null
    for ($attempt = 0; $attempt -lt 60; $attempt++) {
        $metricsCall = Call-Tool -Id (100 + $attempt) -Name "render.get_metrics" -Arguments @{}
        $metricsJson = $metricsCall.content[0].text | ConvertFrom-Json
        if ([int]$metricsJson.frames_rendered -ge 2 -and
            [double]$metricsJson.one_second_average_fps -gt 0.0 -and
            [double]$metricsJson.cpu_frame_ms -gt 0.0 -and
            [int]$metricsJson.visibility.submitted -ge 6) {
            break
        }
        Start-Sleep -Milliseconds 50
    }
    if ([int]$metricsJson.frames_rendered -lt 2 -or
        [double]$metricsJson.one_second_average_fps -le 0.0 -or
        [double]$metricsJson.cpu_frame_ms -le 0.0 -or
        [int]$metricsJson.visibility.submitted -lt 6 -or
        $metricsJson.interval.timed_frames -ne $metricsJson.frames_rendered -or
        $metricsJson.interval.percentile_samples -ne [Math]::Min(2000,[int]$metricsJson.interval.timed_frames) -or
        $metricsJson.interval.average_fps -le 0 -or $metricsJson.interval.cpu_frame_ms -le 0) {
        throw "Unexpected metrics after arena update: frames=$($metricsJson.frames_rendered) fps=$($metricsJson.one_second_average_fps) cpu_ms=$($metricsJson.cpu_frame_ms) submitted=$($metricsJson.visibility.submitted)"
    }

    # 11. capture.screenshot
    $shotCall = Call-Tool -Id 200 -Name "capture.screenshot" -Arguments @{
        output_path = $screenshotPath
    }
    $imageBlock = $shotCall.content | Where-Object { $_.type -eq "image" } | Select-Object -First 1
    if ($null -eq $imageBlock -or $imageBlock.mimeType -ne "image/png" -or $imageBlock.data.Length -lt 100) {
        throw "capture.screenshot did not return inline image/png MCP block."
    }
    if (-not (Test-Path -LiteralPath $screenshotPath)) {
        throw "Screenshot file not created: $screenshotPath"
    }
    $bytes = [System.IO.File]::ReadAllBytes($screenshotPath)
    if ($bytes.Length -lt 8 -or $bytes[0] -ne 0x89 -or $bytes[1] -ne 0x50 -or $bytes[2] -ne 0x4E -or $bytes[3] -ne 0x47) {
        throw "Saved screenshot does not start with valid PNG header (89 50 4E 47)."
    }

    Write-Output "vegetation_studio_mcp_smoke.ps1 PASSED ($($actualNames.Count) tools, fps=$([math]::Round([double]$metricsJson.one_second_average_fps, 1)), LOD lineup submitted=$($metricsJson.visibility.submitted), PNG $($bytes.Length) bytes, exit 0)."
}
