#include "vegetation_studio_application.hpp"

#include "camera_projection.hpp"
#include "png_encoder.hpp"
#include "runtime_assets.hpp"
#include "runtime_scene.hpp"
#include "scene_visibility.hpp"
#include "vegetation_layer.hpp"
#include "project_plugin_host.hpp"
#include "gameplay_session.hpp"
#include "input_actions.hpp"
#include "studio_brush_controls.hpp"
#include "fatal.hpp"
#include "window_icon_sdl.hpp"

#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

namespace nane {
namespace {

using Json = nlohmann::json;

[[nodiscard]] Json node_costs(const VegetationOptimizationReport& report) {
    auto nodes = Json::array();
    for (const auto& cost : report.nodes)
        nodes.push_back({{"id",cost.id},{"elements",cost.elements},{"triangles",cost.triangles}});
    return nodes;
}

[[nodiscard]] std::string path_to_utf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

[[nodiscard]] std::filesystem::path path_from_utf8(const std::string_view text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

void copy_to_buffer(const std::span<char> dst, const std::string_view src) noexcept {
    if (dst.empty()) {
        return;
    }
    const std::size_t n = std::min(dst.size() - 1U, src.size());
    if (n > 0U) {
        std::memcpy(dst.data(), src.data(), n);
    }
    dst[n] = '\0';
}

[[nodiscard]] glm::vec4 matrix_row(const glm::mat4& m, const int row) noexcept {
    return glm::vec4(m[0][row], m[1][row], m[2][row], m[3][row]);
}

[[nodiscard]] bool is_comparison(VegArenaMode mode) noexcept {
    return mode == VegArenaMode::seasons || mode == VegArenaMode::variants;
}

// The previous Tools SDK can still preview the outdoor arenas.
template<class R>
constexpr bool supports_studio = requires(R& renderer) { renderer.set_studio_grid(1.F, 0.F); };

bool studio_arena(VegArenaMode mode) noexcept {
    return mode == VegArenaMode::hero_single || mode == VegArenaMode::lod_lineup || is_comparison(mode);
}

float grid_step(const Bounds& bounds) noexcept {
    const float height = bounds.extent.y * 2.F;
    return height < 1.F ? .1F : height > 8.F ? 5.F : 1.F;
}

template<class R>
void apply_backdrop(R& renderer, bool studio, bool floor, VegArenaMode mode, const Bounds& bounds) {
    if constexpr (supports_studio<R>) {
        const float radius = mode == VegArenaMode::hero_single && floor
            ? std::min(bounds.extent.y, std::max(bounds.extent.x, bounds.extent.z)) * .5F : 0.F;
        renderer.set_studio_grid(studio ? (floor ? grid_step(bounds) : -1.F) : 0.F, studio ? radius : 0.F);
    }
}

[[nodiscard]] std::uint32_t next_plant_seed(std::uint32_t seed) noexcept {
    const auto next = seed * 1664525U + 1013904223U;
    return next ? next : 1337U;
}

// A comparison, the seed button and a batch export traverse the same plants.
// Snow authored on the source is retained only in the winter slot.
[[nodiscard]] VegetationRecipe plant_variant(const VegetationRecipe& source, unsigned seed_offset,
                                              std::optional<Season> season) {
    auto result = source;
    for (unsigned i = 0; i < seed_offset; ++i) result.seed = next_plant_seed(result.seed);
    if (season) {
        if (!result.graph) result.graph = graph_from_recipe(result);
        result.graph->season = *season;
        if (*season != Season::winter) result.graph->snow = 0.F;
    }
    return result;
}

[[nodiscard]] std::string_view arena_mode_token(const VegArenaMode mode) noexcept {
    switch (mode) {
    case VegArenaMode::hero_single:
        return "hero_single";
    case VegArenaMode::lod_lineup:
        return "lod_lineup";
    case VegArenaMode::grove_100:
        return "grove_100";
    case VegArenaMode::forest_2500:
        return "forest_2500";
    case VegArenaMode::meadow_10000:
        return "meadow_10000";
    case VegArenaMode::seasons: return "seasons";
    case VegArenaMode::variants: return "variants";
    }
    return "hero_single";
}

[[nodiscard]] std::string_view arena_mode_label(const VegArenaMode mode) noexcept {
    switch (mode) {
    case VegArenaMode::hero_single:
        return "Hero x1";
    case VegArenaMode::lod_lineup:
        return "LOD x6";
    case VegArenaMode::grove_100:
        return "Grove 100";
    case VegArenaMode::forest_2500:
        return "Forest 2.5K";
    case VegArenaMode::meadow_10000:
        return "Meadow 10K";
    case VegArenaMode::seasons: return "Four seasons";
    case VegArenaMode::variants: return "Seed variants";
    }
    return "Hero x1";
}

[[nodiscard]] std::optional<VegArenaMode> parse_arena_mode(
    const std::string_view token) noexcept {
    if (token == "hero_single") {
        return VegArenaMode::hero_single;
    }
    if (token == "lod_lineup") {
        return VegArenaMode::lod_lineup;
    }
    if (token == "grove_100") {
        return VegArenaMode::grove_100;
    }
    if (token == "forest_2500") {
        return VegArenaMode::forest_2500;
    }
    if (token == "meadow_10000") {
        return VegArenaMode::meadow_10000;
    }
    if (token == "seasons") return VegArenaMode::seasons;
    if (token == "variants") return VegArenaMode::variants;
    return std::nullopt;
}

[[nodiscard]] std::uint32_t arena_target_instance_count(const VegArenaMode mode) noexcept {
    switch (mode) {
    case VegArenaMode::hero_single:
        return 1U;
    case VegArenaMode::lod_lineup:
        return model_lod_count;
    case VegArenaMode::grove_100:
        return 100U;
    case VegArenaMode::forest_2500:
        return 2'500U;
    case VegArenaMode::meadow_10000:
        return 10'000U;
    case VegArenaMode::seasons:
    case VegArenaMode::variants:
        return 4U;
    }
    return 1U;
}

[[nodiscard]] float hash_unit_01(const std::uint32_t x, const std::uint32_t seed) noexcept {
    std::uint32_t h = x * 747796405U + seed * 2891336453U + 277803737U;
    h = ((h >> ((h >> 28U) + 4U)) ^ h) * 277803737U;
    h = (h >> 22U) ^ h;
    return static_cast<float>(h & 0x00FFFFFFU) / static_cast<float>(0x01000000U);
}

[[nodiscard]] bool write_binary_file_local(
    const std::filesystem::path& target,
    const std::span<const std::uint8_t> bytes,
    std::string& error) {
    error.clear();
    std::error_code ec;
    if (!target.parent_path().empty()) {
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) {
            error = "Unable to create directory '" +
                path_to_utf8(target.parent_path()) + "': " + ec.message();
            return false;
        }
    }
    std::ofstream out(target, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "Unable to open output file '" + path_to_utf8(target) + "'.";
        return false;
    }
    if (!bytes.empty()) {
        out.write(
            reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    }
    out.flush();
    if (!out) {
        error = "Write failed for '" + path_to_utf8(target) + "'.";
        return false;
    }
    return true;
}

[[nodiscard]] std::filesystem::path resolve_project_assets_root(
    const std::filesystem::path& project_or_assets_dir) {
    if (project_or_assets_dir.empty()) {
        return {};
    }
    if (project_or_assets_dir.filename() == "assets") {
        return project_or_assets_dir;
    }
    return project_or_assets_dir / "assets";
}

[[nodiscard]] std::filesystem::path default_workspace_root() {
    if (const char* documents = SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS)) {
        const std::string_view utf8(documents);
        const auto workspace = std::filesystem::path(std::u8string(utf8.begin(), utf8.end())) / "nane" / "Vegetation Studio";
        std::filesystem::create_directories(workspace);
        return workspace;
    }
    std::error_code ec;
    return std::filesystem::current_path(ec);
}

[[nodiscard]] glm::vec3 compute_viewport_ray(
    const FlyCamera& camera,
    const float fov_degrees,
    const ImVec2 mouse_pos,
    const ImVec2 img_min,
    const ImVec2 img_max, const float aspect) noexcept {
    const float width = (std::max)(1.0F, img_max.x - img_min.x);
    const float height = (std::max)(1.0F, img_max.y - img_min.y);
    const float u = std::clamp((mouse_pos.x - img_min.x) / width, 0.0F, 1.0F);
    const float v = std::clamp((mouse_pos.y - img_min.y) / height, 0.0F, 1.0F);
    const float ndc_x = u * 2.0F - 1.0F;
    const float ndc_y_up = 1.0F - v * 2.0F;
    const float half_tan = std::tan(glm::radians(fov_degrees) * 0.5F);
    const glm::vec3 dir =
        camera.forward() +
        camera.right() * (ndc_x * half_tan * aspect) +
        camera.up() * (ndc_y_up * half_tan);
    const float len = glm::length(dir);
    return len > 1.0e-5F ? (dir / len) : camera.forward();
}

[[nodiscard]] std::optional<ImVec2> project_world_to_screen(
    const FlyCamera& camera,
    const float fov_degrees,
    const glm::vec3 world_pos,
    const ImVec2 img_min,
    const ImVec2 img_max, const float aspect) noexcept {
    const float width = (std::max)(1.0F, img_max.x - img_min.x);
    const float height = (std::max)(1.0F, img_max.y - img_min.y);
    const float half_tan = std::tan(glm::radians(fov_degrees) * 0.5F);
    if (half_tan <= 1.0e-5F || aspect <= 1.0e-5F) {
        return std::nullopt;
    }

    const glm::vec3 rel = world_pos - camera.position();
    const float z_cam = glm::dot(rel, camera.forward());
    if (z_cam <= camera_near + 0.02F) {
        return std::nullopt;
    }
    const float x_cam = glm::dot(rel, camera.right());
    const float y_cam = glm::dot(rel, camera.up());
    const float u = 0.5F + 0.5F * (x_cam / (z_cam * half_tan * aspect));
    const float v = 0.5F - 0.5F * (y_cam / (z_cam * half_tan));
    if (u < -0.15F || u > 1.15F || v < -0.15F || v > 1.15F) {
        return std::nullopt;
    }
    return ImVec2(img_min.x + u * width, img_min.y + v * height);
}

[[nodiscard]] FlyCamera make_look_at_camera(
    const glm::vec3 eye,
    const glm::vec3 target) noexcept {
    glm::vec3 dir = target - eye;
    const float len = glm::length(dir);
    if (len < 1.0e-4F) {
        return FlyCamera(eye);
    }
    dir /= len;
    const float yaw = std::atan2(dir.z, dir.x);
    const float pitch = std::asin(std::clamp(dir.y, -0.985F, 0.985F));
    return FlyCamera(eye, yaw, pitch);
}

[[nodiscard]] EditorTone tone_for_budget_grade(const std::string_view grade) noexcept {
    if (grade == "A") {
        return EditorTone::success;
    }
    if (grade == "B") {
        return EditorTone::info;
    }
    if (grade == "C") {
        return EditorTone::warning;
    }
    return EditorTone::danger;
}

[[nodiscard]] bool parse_uint32_arg(const std::string_view text, std::uint32_t& out) noexcept {
    if (text.empty()) {
        return false;
    }
    std::uint64_t acc = 0U;
    for (const char ch : text) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        acc = acc * 10U + static_cast<std::uint64_t>(ch - '0');
        if (acc > (std::numeric_limits<std::uint32_t>::max)()) {
            return false;
        }
    }
    out = static_cast<std::uint32_t>(acc);
    return true;
}

[[nodiscard]] bool parse_vec3_json(const Json& arr, glm::vec3& out) {
    if (!arr.is_array() || arr.size() != 3U) {
        return false;
    }
    for (std::size_t i = 0U; i < 3U; ++i) {
        if (!arr[i].is_number()) {
            return false;
        }
    }
    const float x = arr[0U].get<float>();
    const float y = arr[1U].get<float>();
    const float z = arr[2U].get<float>();
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    out = glm::vec3(x, y, z);
    return true;
}

void apply_recipe_options(VegetationRecipe& r, const VegetationStudioCliOptions& options) {
    if (options.seed_override) r.seed = *options.seed_override;
    if (options.foliage_override) r.foliage_mode = *options.foliage_override;
    if (options.season_override || options.snow_override || options.all_seasons) {
        if (!r.graph) r.graph = graph_from_recipe(r);
        if (options.season_override) r.graph->season = *options.season_override;
        if (options.snow_override) r.graph->snow = *options.snow_override;
        else if (options.season_override && r.graph->season != Season::winter) r.graph->snow = 0;
    }
    if (!options.slug_override.empty()) r.asset_slug = options.slug_override;
    r = sanitize_vegetation_recipe(std::move(r));
}

void print_usage() {
    std::cout <<
        "nane Vegetation Studio — Procedural Vegetation Creation & Optimization Suite\n"
        "Usage: nane_vegetation_studio [options]\n\n"
        "Options:\n"
        "  --help, -h                Show this help and exit\n"
        "  --cli-generate            Generate and cook vegetation headlessly (no window)\n"
        "  --export-skeleton <file>  Write one graph skeleton as JSON headlessly, without cooking\n"
        "  --preset <id>             Built-in preset ID (default: silver_birch)\n"
        "  --seed <uint32>           Override deterministic seed\n"
        "  --season <value>          custom, spring, summer, autumn, winter or all (CLI only for all)\n"
        "  --snow <0..1>             Snow cover. With --season all this applies only to winter.\n"
        "  --variants <1..64>        CLI only. Generate a family of deterministic seed variants.\n"
        "  --foliage <full|sparse|bare> Override foliage density state\n"
        "  --slug <slug>             Override exported asset slug\n"
        "  --open <path>             Open existing *.naneveg.json or *.naneasset.json\n"
        "  --project <dir>           Target project root directory (<dir>/assets)\n"
        "  --out-asset-root <dir>    Explicit cooked asset root directory for CLI export\n"
        "  --category-subdir <rel>   Category subdir (default: models/vegetation)\n"
        "  --mcp-stdio               Enable JSON-RPC 2.0 MCP control on stdin/stdout\n"
        "  --mesh-shaders <on|off>   Force mesh drawing if supported or skip meshlet preparation.\n"
        "                            By default start indexed and allow switching in the viewport.\n"
        "  --validation              Enable Vulkan validation layers\n"
        "  --no-validation           Disable Vulkan validation layers\n"
        "  --width <px>              Initial window width (default: 1540)\n"
        "  --height <px>             Initial window height (default: 920)\n"
        "  --smoke-frames <n>        Render N frames and exit cleanly\n";
}

} // namespace

void VegStudioWindowDeleter::operator()(SDL_Window* const window) const noexcept {
    if (window != nullptr) {
        SDL_DestroyWindow(window);
    }
}

ScopedTempPreviewDir::ScopedTempPreviewDir(ScopedTempPreviewDir&& other) noexcept
    : root_(std::move(other.root_)),
      assets_dir_(std::move(other.assets_dir_)) {
    other.root_.clear();
    other.assets_dir_.clear();
}

ScopedTempPreviewDir& ScopedTempPreviewDir::operator=(
    ScopedTempPreviewDir&& other) noexcept {
    if (this != &other) {
        reset();
        root_ = std::move(other.root_);
        assets_dir_ = std::move(other.assets_dir_);
        other.root_.clear();
        other.assets_dir_.clear();
    }
    return *this;
}

bool ScopedTempPreviewDir::create(std::string& error) {
    reset();
    static std::atomic<std::uint64_t> counter{1U};
    std::error_code ec;
    const std::filesystem::path base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        error = "Unable to query temporary directory.";
        return false;
    }
    const auto ticks = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const std::uint64_t seq = counter.fetch_add(1U, std::memory_order_relaxed);
    root_ = base / ("nane_veg_studio_" + std::to_string(ticks) + "_" + std::to_string(seq));
    assets_dir_ = root_ / "assets";
    std::filesystem::create_directories(assets_dir_, ec);
    if (ec) {
        error = "Unable to create temporary preview directory '" +
            path_to_utf8(assets_dir_) + "': " + ec.message();
        root_.clear();
        assets_dir_.clear();
        return false;
    }
    return true;
}

void ScopedTempPreviewDir::reset() noexcept {
    if (!root_.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(root_, ec);
        root_.clear();
    }
    assets_dir_.clear();
}

struct VegetationStudioApplication::PreviewProviders {
    SceneDocument scene;
    GameplaySession gameplay;
    InputActionSystem input;
    FramePluginServices services{scene, gameplay, input};
    ProjectPluginHost host;
    const NaneScatterV1* scatter{}; // observer, valid for the host lifetime

    PreviewProviders() {
        const auto directory = executable_directory();
        if (!directory) throw std::runtime_error("Unable to locate the Studio executable directory.");
        host.load(*directory / "preview-providers", services, true);
        scatter = nane_service<NaneScatterV1>(host.services(), "nane.vegetation.scatter");
        if (!scatter || !scatter->place) throw std::runtime_error("Missing Scatter preview provider");
    }
};

VegetationStudioApplication::VegetationStudioApplication() = default;

VegetationStudioApplication::~VegetationStudioApplication() noexcept {
    shutdown();
}

int VegetationStudioApplication::run(const int argc, char** const argv) {
    std::string error;
    if (!parse_cli(argc, argv, options_, error)) {
        std::cerr << "Error: " << error << "\n\n";
        print_usage();
        return 1;
    }
    if (options_.show_help) {
        print_usage();
        return 0;
    }
    if (options_.cli_generate || !options_.skeleton_path.empty()) {
        return run_cli_generate(options_);
    }

    if (options_.mcp_stdio) {
        original_stdout_buffer_ = std::ref(*std::cout.rdbuf(std::cerr.rdbuf()));
    }

    initialize_gui(options_);
    if (options_.mcp_stdio) {
        mcp_server_.start();
    }
    main_loop();
    shutdown();
    return 0;
}

bool VegetationStudioApplication::parse_cli(
    const int argc,
    char** const argv,
    VegetationStudioCliOptions& out,
    std::string& error) const {
    error.clear();
    out = VegetationStudioCliOptions{};
    bool explicit_preset = false;
    const std::span args(argv,static_cast<std::size_t>(argc));

    auto require_value = [&](std::size_t& index, const std::string_view flag, std::string& dst) -> bool {
        const std::string_view value = index+1 < args.size() && args[index+1] ? args[index+1] : "";
        if (value.empty() || value.starts_with("--")) {
            error = std::string(flag) + " requires a value.";
            return false;
        }
        dst = value;
        ++index;
        return true;
    };

    for (std::size_t i = 1; i < args.size(); ++i) {
        if (args[i] == nullptr) {
            continue;
        }
        const std::string_view arg(args[i]);
        if (arg == "--help" || arg == "-h") {
            out.show_help = true;
            return true;
        }
        if (arg == "--cli-generate") {
            out.cli_generate = true;
            continue;
        }
        if (arg == "--export-skeleton") {
            if (!out.skeleton_path.empty()) {
                error = "Only one --export-skeleton destination is supported.";
                return false;
            }
            if (!require_value(i, arg, out.skeleton_path)) return false;
            continue;
        }
        if (arg == "--mcp-stdio") {
            out.mcp_stdio = true;
            continue;
        }
        if (arg == "--validation") {
            out.validation = true;
            continue;
        }
        if (arg == "--no-validation") {
            out.validation = false;
            continue;
        }
        if (arg == "--mesh-shaders") {
            std::string mode;
            if (!require_value(i, arg, mode) || (mode != "on" && mode != "off")) {
                error = "--mesh-shaders requires on or off.";
                return false;
            }
            out.mesh_shaders = mode == "on";
            out.prepare_mesh_shaders = out.mesh_shaders;
            continue;
        }
        if (arg == "--preset") {
            if (!require_value(i, arg, out.preset_id)) {
                return false;
            }
            explicit_preset = true;
            continue;
        }
        if (arg == "--seed") {
            std::string val;
            if (!require_value(i, arg, val)) {
                return false;
            }
            std::uint32_t seed_val = 0U;
            if (!parse_uint32_arg(val, seed_val)) {
                error = "--seed must be an unsigned 32-bit integer.";
                return false;
            }
            out.seed_override = seed_val;
            continue;
        }
        if (arg == "--season") {
            std::string value;
            if (!require_value(i, arg, value)) return false;
            out.all_seasons = value == "all";
            out.season_override.reset();
            if (!out.all_seasons) {
                auto it = std::ranges::find(season_names, value);
                if (it == season_names.end()) {
                    error = "Expected custom, spring, summer, autumn, winter or all.";
                    return false;
                }
                out.season_override = static_cast<Season>(it - season_names.begin());
            }
            continue;
        }
        if (arg == "--snow") {
            std::string value;
            if (!require_value(i, arg, value)) return false;
            float cover = 0;
            auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), cover);
            if (ec != std::errc{} || end != value.data()+value.size() ||
                !std::isfinite(cover) || cover < 0.F || cover > 1.F) {
                error = "--snow must be between 0 and 1.";
                return false;
            }
            out.snow_override = cover;
            continue;
        }
        if (arg == "--variants") {
            std::string value;
            if (!require_value(i, arg, value)) return false;
            if (!parse_uint32_arg(value, out.variants) || !out.variants || out.variants > 64) {
                error = "--variants must be an integer from 1 to 64.";
                return false;
            }
            continue;
        }
        if (arg == "--foliage") {
            std::string val;
            if (!require_value(i, arg, val)) {
                return false;
            }
            const auto parsed = parse_vegetation_foliage_mode(val);
            if (!parsed) {
                error = "--foliage must be full, sparse, or bare.";
                return false;
            }
            out.foliage_override = *parsed;
            continue;
        }
        if (arg == "--slug") {
            if (!require_value(i, arg, out.slug_override)) {
                return false;
            }
            continue;
        }
        if (arg == "--open") {
            if (!require_value(i, arg, out.open_path)) {
                return false;
            }
            continue;
        }
        if (arg == "--project") {
            if (!require_value(i, arg, out.project_dir)) {
                return false;
            }
            continue;
        }
        if (arg == "--out-asset-root") {
            if (!require_value(i, arg, out.out_asset_root)) {
                return false;
            }
            continue;
        }
        if (arg == "--category-subdir") {
            if (!require_value(i, arg, out.category_subdir)) {
                return false;
            }
            continue;
        }
        if (arg == "--width") {
            std::string val;
            if (!require_value(i, arg, val)) {
                return false;
            }
            std::uint32_t w = 0U;
            if (!parse_uint32_arg(val, w) || w < 320U || w > 7680U) {
                error = "--width must be in [320, 7680].";
                return false;
            }
            out.width = w;
            continue;
        }
        if (arg == "--height") {
            std::string val;
            if (!require_value(i, arg, val)) {
                return false;
            }
            std::uint32_t h = 0U;
            if (!parse_uint32_arg(val, h) || h < 240U || h > 4320U) {
                error = "--height must be in [240, 4320].";
                return false;
            }
            out.height = h;
            continue;
        }
        if (arg == "--smoke-frames") {
            std::string val;
            if (!require_value(i, arg, val)) {
                return false;
            }
            std::uint32_t frames = 0U;
            if (!parse_uint32_arg(val, frames)) {
                error = "--smoke-frames must be a non-negative integer.";
                return false;
            }
            out.smoke_frames = frames;
            continue;
        }

        error = "Unknown argument: " + std::string(arg);
        return false;
    }

    if (!out.skeleton_path.empty()) {
        if (out.cli_generate || out.mcp_stdio || out.all_seasons || out.variants > 1 ||
            !out.project_dir.empty() || !out.out_asset_root.empty()) {
            error = "--export-skeleton writes one JSON file. Omit cooking, project, batch and MCP options.";
            return false;
        }
        if (explicit_preset && !out.open_path.empty()) {
            error = "Use either --preset or --open with --export-skeleton.";
            return false;
        }
    }
    if (!out.cli_generate && (out.all_seasons || out.variants > 1)) {
        error = "Batch exports require --cli-generate.";
        return false;
    }
    if (out.cli_generate && out.mcp_stdio) {
        error = "--cli-generate and --mcp-stdio cannot be combined.";
        return false;
    }
    return true;
}

int VegetationStudioApplication::run_cli_generate(
    const VegetationStudioCliOptions& options) const {
    std::string error;
    VegetationRecipe recipe{};
    if (!options.open_path.empty()) {
        if (!open_vegetation_package(path_from_utf8(options.open_path), recipe, error)) {
            std::cerr << "Open failed: " << error << '\n';
            return 1;
        }
    } else {
        const auto preset = find_vegetation_preset(options.preset_id);
        if (!preset) {
            std::cerr << "Unknown vegetation preset '" << options.preset_id << "'.\n";
            return 1;
        }
        recipe = preset->recipe;
    }

    apply_recipe_options(recipe, options);

    if (!options.skeleton_path.empty()) {
        const auto path = path_from_utf8(options.skeleton_path);
        std::error_code ec;
        if (!options.open_path.empty() && std::filesystem::equivalent(path, path_from_utf8(options.open_path), ec)) {
            std::cerr << "The skeleton destination must differ from the input file.\n";
            return 1;
        }
        if (!export_vegetation_skeleton(path, recipe, error)) {
            std::cerr << "Skeleton export failed: " << error << '\n';
            return 1;
        }
        return 0;
    }

    std::filesystem::path asset_root;
    if (!options.out_asset_root.empty()) {
        asset_root = path_from_utf8(options.out_asset_root);
    } else if (!options.project_dir.empty()) {
        asset_root = resolve_project_assets_root(path_from_utf8(options.project_dir));
    } else {
        asset_root = default_workspace_root() / "assets";
    }

    const auto cook = [&](const VegetationRecipe& variant, Json& result) {
        GeneratedVegetationAsset generated{};
        if (!generate_vegetation_asset(variant, generated, error)) return false;
        VegetationExportSummary summary{};
        if (!export_vegetation_package(generated, asset_root, options.category_subdir, summary, error)) return false;
        result = Json{
            {"ok", true},
            {"asset_slug", generated.recipe.asset_slug},
            {"display_name", generated.recipe.display_name},
            {"archetype", to_token(generated.recipe.archetype)},
            {"foliage_mode", to_token(generated.recipe.foliage_mode)},
            {"season", variant.graph ? season_names.at(std::to_underlying(variant.graph->season)) : "legacy"},
            {"snow", variant.graph ? variant.graph->snow : 0.F},
            {"seed", generated.recipe.seed},
            {"asset_root", path_to_utf8(summary.asset_root)},
            {"package_directory", path_to_utf8(summary.package_directory)},
            {"recipe_file", path_to_utf8(summary.recipe_file)},
            {"lod0_model_file", path_to_utf8(summary.lod0_model_file)},
            {"lod0_relative_path", summary.lod0_relative_path},
            {"recipe_relative_path", summary.recipe_relative_path},
            {"report", Json{
                {"budget_grade", generated.report.budget_grade},
                {"budget_notes", generated.report.budget_notes},
                {"lod_triangles", generated.report.triangles},
                {"lod_vertices", generated.report.vertices},
                {"lod_submeshes", generated.report.submeshes},
                {"lod_meshlets", generated.report.meshlets},
                {"lod_meshlet_vertices", generated.report.meshlet_vertices},
                {"lod_blades", generated.report.blade_counts},
                {"nodes", node_costs(generated.report)},
                {"projection_triangles", generated.report.projection_triangles},
                {"projected_canopy", generated.report.projected_canopy},
                {"packed_vertex_bytes_total", generated.report.packed_vertex_bytes_total},
                {"texture_rgba_bytes_total", generated.report.texture_rgba_bytes_total},
                {"uses_gpu_grass", generated.report.uses_gpu_grass},
            }},
        };
        return true;
    };
    const bool batch = options.variants > 1 || options.all_seasons;
    Json result = batch ? Json{{"ok",true},{"assets",Json::array()}} : Json{};
    for (unsigned i = 0; i < options.variants; ++i) {
        for (unsigned j = 0; j < (options.all_seasons ? 4U : 1U); ++j) {
            auto variant = plant_variant(recipe,i,options.all_seasons ?
                std::optional{static_cast<Season>(j+1)} : std::nullopt);
            std::string suffix;
            if (options.variants > 1) suffix = "_v" + std::to_string(i+1);
            if (options.all_seasons) {
                suffix += "_";
                suffix += season_names.at(j+1);
            }
            if (batch) {
                // Reserve suffix space so a long source name never overwrites
                // another variant when the slug is sanitized for publication.
                variant.asset_slug = recipe.asset_slug.substr(0,64U-suffix.size()) + suffix;
                variant.display_name += " " + suffix.substr(1);
                variant = sanitize_vegetation_recipe(std::move(variant));
            }
            Json entry;
            if (!cook(variant, entry)) {
                std::cerr << "Could not export " << variant.asset_slug << ": " << error << '\n';
                return 1;
            }
            if (batch) result["assets"].push_back(std::move(entry));
            else result = std::move(entry);
        }
    }
    std::cout << result.dump(2) << '\n';
    return 0;
}

void VegetationStudioApplication::initialize_gui(
    const VegetationStudioCliOptions& options) {
    std::string error;
    if (!options.open_path.empty()) {
        if (!open_vegetation_package(path_from_utf8(options.open_path), recipe_, error)) {
            throw std::runtime_error("Failed to open vegetation package: " + error);
        }
    } else if (const auto preset = find_vegetation_preset(options.preset_id)) {
        recipe_ = preset->recipe;
    } else if (!vegetation_presets().empty()) {
        recipe_ = vegetation_presets().front().recipe;
        set_status("Preset '" + options.preset_id + "' not found; loaded default.", EditorTone::warning);
    }

    apply_recipe_options(recipe_, options);

    if (!preview_temp_dir_.create(error)) {
        throw std::runtime_error(error);
    }

    copy_to_buffer(category_subdir_buf_, options.category_subdir);
    copy_to_buffer(slug_buf_, recipe_.asset_slug);
    copy_to_buffer(display_name_buf_, recipe_.display_name);
    reload_projects_and_scan();
    if (!options.project_dir.empty()) {
        select_project_directory(path_from_utf8(options.project_dir));
    } else {
        select_project_directory(default_workspace_root());
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        throw std::runtime_error(std::string("SDL_Init failed: ") + SDL_GetError());
    }
    sdl_initialized_ = true;

    const std::string title =
        "nane Vegetation Studio - " + recipe_.display_name + " (" + recipe_.asset_slug + ")";
    window_.reset(SDL_CreateWindow(
        title.c_str(),
        static_cast<int>(options.width),
        static_cast<int>(options.height),
        Renderer::window_flags() | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY));
    if (!window_) {
        throw std::runtime_error(std::string("SDL_CreateWindow failed: ") + SDL_GetError());
    }
    main_window_id_ = SDL_GetWindowID(window_.get());
    // SDL on Windows uses the first icon group in this EXE, as does Explorer.
    // A bundled SDK can carry an older copy of the tool artwork.
#ifndef _WIN32
    apply_window_builtin_icon(window_.get(), BuiltinIconKind::vegetation_studio);
#endif

    LightingSettings lighting{};
    lighting.dynamic = true;
    lighting.voxel_gi = voxel_gi_enabled_;
    lighting.cycle = false;
    lighting.hour = static_cast<double>(sun_hour_);
    lighting.sky_intensity = sky_intensity_;
    lighting.sun_tint = {1.49F, 1.43F, 1.38F};

    renderer_.initialize(
        window_.get(), options.validation,
        PresentPreference::immediate,
        RunMode::scene,
        1U,
        0U,
        AntiAliasingSettings{.method = AntiAliasingMethod::smaa, .smaa_mode = SmaaMode::x1},
        true /*enable_screenshot_capture*/,
        true /*enable_editor_output*/,
        true /*enable_authored_scene*/,
        lighting,
        RenderFixture::none,
        ModelVertexFormat::automatic, {}, false, default_scene_draw_capacity,
        options.prepare_mesh_shaders ? MeshShaderMode::vegetation : MeshShaderMode::off);
    renderer_.set_mesh_shader_drawing(options.mesh_shaders);
    force_gpu_visibility_ = options.mesh_shaders && renderer_.mesh_shader_stats().enabled;
    providers_ = std::make_unique<PreviewProviders>();
    renderer_.bind_project_services(providers_->host.services());
    static_cast<void>(renderer_.set_subsurface_mode(SubsurfaceMode::full_resolution));
    renderer_.set_vertical_fov_degrees(42.F);


    static_cast<void>(renderer_.prepare_editor_viewport(
        RenderExtent{desired_viewport_width_, desired_viewport_height_}));

    ImGui::CreateContext();
    imgui_initialized_ = true;
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigDpiScaleFonts = true;

    ui_kit_.initialize(16.F);
#ifdef NANE_UI_KIT_DESKTOP
    ui_kit_.use_desktop_style();
#else
    ui_kit_.set_compact(true);
#endif
    SDL_SetWindowMinimumSize(window_.get(), 960, 640);
    studio_backdrop_ = supports_studio<Renderer>;
    if (!RenderGui::initialize_platform(window_.get())) {
        throw std::runtime_error("ImGui_ImplSDL3_InitForVulkan failed.");
    }
    initialize_render_gui();
    register_viewport_texture();

    arena_models_.reserve(10'000U);
    arena_scene_revision_ = 1U;
    rebuild_vegetation_assets(true /*frame_camera*/);
    update_arena_scene_if_dirty();

    smoke_frames_remaining_ = options.smoke_frames;
    running_ = true;
    last_frame_tick_ = std::chrono::steady_clock::now();
    last_metrics_tick_ = last_frame_tick_;
    last_title_tick_ = last_frame_tick_;
}

void VegetationStudioApplication::initialize_render_gui() {
    gui_.initialize(renderer_, false);
    known_swapchain_generation_ = renderer_.swapchain_generation();
    gui_initialized_ = true;
}

void VegetationStudioApplication::shutdown_render_gui() noexcept {
    gui_.shutdown();
    gui_initialized_ = false;
}

void VegetationStudioApplication::register_viewport_texture() {
    viewport_texture_ = gui_.register_viewport(renderer_);
    known_viewport_generation_ = renderer_.editor_viewport_generation();
}

void VegetationStudioApplication::unregister_viewport_texture() noexcept {
    gui_.unregister_texture(viewport_texture_);
}

void VegetationStudioApplication::upload_preview_textures() {
    if (!gui_initialized_) {
        return;
    }
    std::string error;
    if (current_asset().has_foliage_textures && current_asset().foliage_atlas.valid()) {
        if (!gui_.upload(foliage_preview_,
                current_asset().foliage_atlas,
                "VegStudio_FoliageAtlas",
                error)) {
            set_status("Foliage preview upload failed: " + error, EditorTone::warning);
        }
    } else if (current_asset().has_grass_textures && current_asset().grass_albedo.valid()) {
        if (!gui_.upload(foliage_preview_,
                current_asset().grass_albedo,
                "VegStudio_GrassAlbedo",
                error)) {
            set_status("Grass preview upload failed: " + error, EditorTone::warning);
        }
    } else {
        foliage_preview_.destroy(gui_initialized_);
    }

    if (current_asset().has_bark_textures && current_asset().bark_albedo.valid()) {
        if (!gui_.upload(bark_preview_,
                current_asset().bark_albedo,
                "VegStudio_BarkAlbedo",
                error)) {
            set_status("Bark preview upload failed: " + error, EditorTone::warning);
        }
    } else {
        bark_preview_.destroy(gui_initialized_);
    }
}

void VegetationStudioApplication::synchronize_renderer_textures() {
    if (renderer_.swapchain_generation() != known_swapchain_generation_) {
        if (gui_.requires_restart(renderer_)) {
            if (!renderer_.wait_idle()) throw std::runtime_error("Unable to wait for in-flight UI resources");
            foliage_preview_.destroy(gui_initialized_);
            bark_preview_.destroy(gui_initialized_);
            unregister_viewport_texture();
            shutdown_render_gui();
            ImGui_ImplSDL3_Shutdown();
            if (!RenderGui::initialize_platform(window_.get())) {
                throw std::runtime_error("Failed to reinitialize ImGui SDL3 backend.");
            }
            initialize_render_gui();
            register_viewport_texture();
            upload_preview_textures();
            return;
        }
        known_swapchain_generation_ = renderer_.swapchain_generation();
    }
    if (renderer_.editor_viewport_generation() != known_viewport_generation_) {
        unregister_viewport_texture();
        register_viewport_texture();
    }
}

bool VegetationStudioApplication::export_current_recipe(
    const std::filesystem::path& asset_root, std::string_view category,
    VegetationExportSummary& summary, std::string& error) const {
    if (current_asset().recipe == recipe_ && !current_asset().lod_models.front().vertices.empty())
        return export_vegetation_package(current_asset(), asset_root, category, summary, error);
    // The artist may export while a preview rebuild is pending or after it failed.
    GeneratedVegetationAsset generated;
    return generate_vegetation_asset(recipe_, generated, error) &&
        export_vegetation_package(generated, asset_root, category, summary, error);
}

void VegetationStudioApplication::rebuild_vegetation_assets(const bool frame_camera) {
    brush_preview_worker_.invalidate();
    brush_preview_.reset();
    brush_dragging_ = false;
    has_last_stroke_center_ = false;
    preview_dirty_ = false;
    graph_pending_ = false;
    frame_next_bake_ = false;
    recipe_ = sanitize_vegetation_recipe(recipe_);
    copy_to_buffer(slug_buf_, recipe_.asset_slug);
    copy_to_buffer(display_name_buf_, recipe_.display_name);

    BakedPreview preview;
    bake_preview(recipe_, preview_temp_dir_.assets_dir(), preview, arena_mode_);
    if (!preview.error.empty()) {
        preview_error_ = std::move(preview.error);
        set_status(preview_error_, EditorTone::danger);
        return;
    }
    install_preview(std::move(preview), frame_camera);
}

void VegetationStudioApplication::bake_preview(const VegetationRecipe& recipe,
    const std::filesystem::path& assets, BakedPreview& preview, VegArenaMode mode, const std::stop_token& stop) {
    std::string error;
    GeneratedVegetationAsset asset;
    if (!generate_vegetation_asset(recipe, asset, error)) {
        preview.error = "Generation failed: " + error;
    } else if (!preview.surface.build(std::move(asset), error)) {
        preview.error = "Brush geometry failed: " + error;
    } else if (!export_vegetation_preview_package(preview.surface.asset(), assets, preview.lod_paths, error)) {
        preview.error = "Preview export failed: " + error;
    } else if (is_comparison(mode)) {
        bake_comparison(recipe,assets,preview,mode,stop);
    }
}

void VegetationStudioApplication::bake_comparison(const VegetationRecipe& recipe,
    const std::filesystem::path& assets, BakedPreview& preview, VegArenaMode mode, const std::stop_token& stop) {
    // Retain only paths and bounds. Even with large atlases the worker needs
    // at most one extra plant in memory, and Hero never pays for a lineup.
    auto& row = preview.comparison;
    row.mode = mode;
    const bool seasons = mode == VegArenaMode::seasons;
    glm::vec3 low(std::numeric_limits<float>::max()), high(-low);
    float cursor = 0.F;
    for (unsigned i = 0; i < row.entries.size(); ++i) {
        if (stop.stop_requested()) return;
        auto& entry = row.entries[i];
        auto variant = plant_variant(recipe,seasons ? 0U : i,
            seasons ? std::optional{static_cast<Season>(i+1)} : std::nullopt);
        entry.seed = variant.seed;
        entry.season = variant.graph ? variant.graph->season : Season::custom;
        entry.snow = variant.graph ? variant.graph->snow : 0.F;
        entry.bounds = preview.surface.asset().bounds;
        if (variant == recipe) {
            entry.path = preview.lod_paths.front();
            entry.triangles = preview.surface.asset().report.triangles.front();
        } else {
            GeneratedVegetationAsset generated;
            VegetationExportSummary summary;
            // Unique categories keep the asset identity and the generator's
            // random streams independent of the comparison layout.
            if (generate_vegetation_asset(variant,generated,entry.error) &&
                export_vegetation_package(generated,assets,"view"+std::to_string(i),summary,entry.error)) {
                entry.bounds = generated.bounds;
                entry.path = std::move(summary.lod0_relative_path);
                entry.triangles = generated.report.triangles.front();
            }
        }
        const auto& b = entry.bounds;
        const float margin = .16F*std::max(b.extent.x,.36F);
        entry.x = cursor + b.extent.x + margin - b.center.x;
        const glm::vec3 centre = b.center+glm::vec3(entry.x,0,0);
        low = glm::min(low,centre-b.extent);
        high = glm::max(high,centre+b.extent);
        cursor += 2.F*(b.extent.x+margin);
    }
    row.bounds = {(low+high)*.5F,(high-low)*.5F};
    for (auto& entry : row.entries) entry.x -= row.bounds.center.x;
    row.bounds.center.x = 0.F;
}

void VegetationStudioApplication::bake_brush_preview(const PreviewRequest& request, BakedPreview& preview,
    std::stop_token stop) {
    if (stop.stop_requested() || !preview.directory.create(preview.error)) return;
    bake_preview(request.recipe,preview.directory.assets_dir(),preview,request.mode,stop);
    if (preview.error.empty() && !stop.stop_requested()) {
        preview.prepared = prepare_model_asset(preview.directory.assets_dir(), preview.lod_paths.front(),
                                               {}, false, request.mesh_shaders);
        if (!preview.prepared.model) preview.error = preview.prepared.error;
    }
}

void VegetationStudioApplication::queue_recipe_preview(bool new_document) {
    brush_preview_worker_.invalidate();
    brush_preview_.reset();
    brush_dragging_ = has_last_stroke_center_ = false;
    if (new_document) {
        paint_history_.reset();
        paint_brush_enabled_ = false;
        frame_next_bake_ = true;
    }
    recipe_ = sanitize_vegetation_recipe(std::move(recipe_));
    copy_to_buffer(slug_buf_,recipe_.asset_slug);
    copy_to_buffer(display_name_buf_,recipe_.display_name);
    preview_dirty_ = false;
    graph_pending_ = true;
    preview_error_.clear();
    last_graph_edit_ = std::chrono::steady_clock::now();
}

void VegetationStudioApplication::update_brush_preview() {
    if (!brush_dragging_ && brush_preview_.dirty() && brush_preview_worker_.pending())
        brush_preview_worker_.invalidate();
    if (auto result = brush_preview_worker_.take()) {
        if (!brush_preview_.dirty() || brush_dragging_) {
            if (result->error.empty()) {
                install_preview(std::move(*result), std::exchange(frame_next_bake_,false));
            } else if (!brush_preview_.dirty()) {
                brush_preview_.reset();
                preview_error_ = std::move(result->error);
                set_status(preview_error_, EditorTone::danger);
            }
        }
    }
    if (!brush_preview_worker_.busy() && graph_pending_ &&
        std::chrono::steady_clock::now() - last_graph_edit_ >= std::chrono::milliseconds(85)) {
        brush_preview_worker_.submit({recipe_,renderer_.mesh_shader_stats().mode,arena_mode_});
        graph_pending_ = false;
    } else if (!brush_preview_worker_.busy() && !graph_pending_ && brush_preview_.due(brush_dragging_)) {
        brush_preview_worker_.submit({recipe_,renderer_.mesh_shader_stats().mode,arena_mode_});
        brush_preview_.submitted();
        preview_error_.clear();
    }
}

void VegetationStudioApplication::install_preview(BakedPreview&& preview, const bool frame_camera) {
    // `reset_editor_asset_cache` calls `vkDeviceWaitIdle`, making command pool reset
    // and ImGui texture descriptor replacement completely free of in-flight hazards.
    if (!preview.directory.root().empty()) {
        if (!renderer_.replace_editor_preview_model(preview.prepared, preview_error_)) {
            arena_scene_dirty_ = true;
            if (!brush_preview_.dirty()) brush_preview_.reset();
            set_status("Preview upload failed: " + preview_error_, EditorTone::danger);
            return;
        }
        preview_temp_dir_ = std::move(preview.directory);
        brush_preview_.published();
    } else {
        renderer_.reset_editor_asset_cache();
    }
    current_surface_ = std::move(preview.surface);
    displayed_hero_surface_ = displayed_paint_surface_ = false;
    preview_lod_relative_paths_ = std::move(preview.lod_paths);
    comparison_ = std::move(preview.comparison);
    preview_error_.clear();
    upload_preview_textures();

    arena_scene_dirty_ = true;

    if (frame_camera || (follow_bounds_ &&
        (arena_mode_ == VegArenaMode::hero_single || arena_mode_ == VegArenaMode::lod_lineup ||
         is_comparison(arena_mode_)))) {
        frame_camera_to_arena();
    }
    if (window_) {
        const std::string title =
            "nane Vegetation Studio - " + recipe_.display_name +
            " (" + recipe_.asset_slug + ")";
        SDL_SetWindowTitle(window_.get(), title.c_str());
    }
    set_status(
        "Generated " + recipe_.display_name + " [Grade " +
            current_asset().report.budget_grade + ", LOD0 " +
            std::to_string(current_asset().report.triangles[0U]) + " tris]",
        tone_for_budget_grade(current_asset().report.budget_grade));
}

void VegetationStudioApplication::set_arena_mode(VegArenaMode mode) {
    const bool changed = arena_mode_ != mode;
    arena_mode_ = mode;
    if (is_comparison(mode)) {
        paint_brush_enabled_ = false;
        if (comparison_.mode != mode ||
            (changed && (graph_pending_ || brush_preview_worker_.pending()))) {
            queue_recipe_preview();
            frame_next_bake_ = true;
        }
    }
    arena_scene_dirty_ = true;
    frame_camera_to_arena();
}

void VegetationStudioApplication::update_arena_scene_if_dirty() {
    displayed_hero_surface_ = displayed_paint_surface_ = false;
    VisibilitySettings vis = renderer_.visibility_settings();
    vis.backend = (force_gpu_visibility_ || renderer_.mesh_shader_stats().enabled)
        ? VisibilitySettings::Backend::gpu : VisibilitySettings::Backend::automatic;
    vis.lod = arena_mode_ != VegArenaMode::lod_lineup && !is_comparison(arena_mode_) &&
              (arena_mode_ != VegArenaMode::hero_single || (hero_lod_ < 0 && !paint_brush_enabled_));
    vis.frustum = true;
    vis.occlusion = true;
    renderer_.set_visibility_settings(vis);

    arena_models_.clear();
    const Bounds& b = current_asset().bounds;
    const float footprint_dim =
        std::max({b.extent.x * 2.0F, b.extent.z * 2.0F, 1.0F});
    const float auto_step = std::max(arena_spacing_, footprint_dim * 1.15F + 0.8F);

    auto push_transform = [&](const glm::mat4& m, const std::string_view asset_rel, const std::uint32_t idx) {
        arena_models_.push_back(SceneModelInstance{
            .model_row_0 = matrix_row(m, 0),
            .model_row_1 = matrix_row(m, 1),
            .model_row_2 = matrix_row(m, 2),
            .asset_path = asset_rel,
            .id = SceneNodeId{idx + 1U, 1U},
        });
    };
    auto push_instance = [&](glm::vec3 pos, float yaw, float scale, std::string_view asset_rel, std::uint32_t idx) {
        auto m = glm::translate(glm::mat4(1.0F), pos);
        m = glm::rotate(m, yaw, glm::vec3(0.0F, 1.0F, 0.0F));
        push_transform(glm::scale(m, glm::vec3(scale)), asset_rel, idx);
    };

    float half_span = 12.0F;
    switch (arena_mode_) {
    case VegArenaMode::seasons:
    case VegArenaMode::variants: {
        if (comparison_.mode != arena_mode_) {
            push_instance(glm::vec3(0.F),0.F,1.F,preview_lod_relative_paths_.front(),0U);
        } else {
            for (unsigned i = 0; i < comparison_.entries.size(); ++i) {
                const auto& entry = comparison_.entries[i];
                if (!entry.path.empty()) push_instance({entry.x,0,0},0.F,1.F,entry.path,i);
            }
            half_span = comparison_.bounds.extent.x + 6.F;
        }
        break;
    }
    case VegArenaMode::hero_single: {
        const auto level = static_cast<unsigned>(std::max(0,hero_lod_));
        push_instance(glm::vec3(0.0F), 0.0F, 1.0F, preview_lod_relative_paths_.at(level), 0U);
        half_span = std::max(8.0F, b.extent.y * 2.2F);
        break;
    }
    case VegArenaMode::lod_lineup: {
        for (std::uint32_t i = 0U; i < model_lod_count; ++i) {
            const float x = (static_cast<float>(i) - 0.5F * static_cast<float>(model_lod_count - 1U)) * auto_step;
            push_instance(
                glm::vec3(x, 0.0F, 0.0F),
                0.0F,
                1.0F,
                preview_lod_relative_paths_[i],
                i);
        }
        half_span = auto_step * (0.5F * static_cast<float>(model_lod_count + 1U)) + 6.0F;
        break;
    }
    case VegArenaMode::grove_100:
    case VegArenaMode::forest_2500:
    case VegArenaMode::meadow_10000: {
        const std::uint32_t grid =
            arena_mode_ == VegArenaMode::grove_100 ? 10U :
            arena_mode_ == VegArenaMode::forest_2500 ? 50U : 100U;
        const auto& baked_recipe = current_asset().recipe;
        const float pitch = grass_tile_pitch(baked_recipe);
        if (pitch > 0.0F) {
            const float side = static_cast<float>(grid) * pitch;
            const VegetationLayer layer{.seed = baked_recipe.seed, .width = side, .depth = side, .tile_pitch = pitch};
            for (unsigned i = 0; i < grid * grid; ++i) {
                if (const auto transform = vegetation_placement(*providers_->scatter, layer, i))
                    push_transform(*transform, preview_lod_relative_paths_[0], i);
            }
            half_span = side * 0.5F;
            break;
        }
        const float spacing =
            arena_mode_ == VegArenaMode::meadow_10000
                ? std::max(0.75F, footprint_dim * 0.85F)
                : auto_step;
        const float half = 0.5F * static_cast<float>(grid - 1U) * spacing;
        half_span = half + spacing + 8.0F;
        std::uint32_t idx = 0U;
        for (std::uint32_t gz = 0U; gz < grid; ++gz) {
            for (std::uint32_t gx = 0U; gx < grid; ++gx) {
                const float rx = hash_unit_01(idx * 3U + 1U, recipe_.seed) - 0.5F;
                const float rz = hash_unit_01(idx * 3U + 2U, recipe_.seed) - 0.5F;
                const float r_yaw = hash_unit_01(idx * 5U + 3U, recipe_.seed);
                const float r_scl = hash_unit_01(idx * 7U + 5U, recipe_.seed);
                const float x = static_cast<float>(gx) * spacing - half + rx * spacing * 0.42F;
                const float z = static_cast<float>(gz) * spacing - half + rz * spacing * 0.42F;
                const float yaw = r_yaw * 6.2831853F;
                const float scl = 0.84F + r_scl * 0.34F;
                push_instance(
                    glm::vec3(x, 0.0F, z),
                    yaw,
                    scl,
                    preview_lod_relative_paths_[0U],
                    idx);
                ++idx;
            }
        }
        break;
    }
    }

    const float ground_extent = arena_mode_ == VegArenaMode::hero_single || arena_mode_ == VegArenaMode::lod_lineup
        ? 240.F : std::clamp(half_span * 1.4F, 12.0F, 240.0F);
    glm::mat4 gm(1.0F);
    // The renderer's plane is at Y=0. Match the exported planting origin.
    gm = glm::scale(gm, glm::vec3(ground_extent, 0.05F, ground_extent));

    SceneGpuInstance ground{};
    ground.model_row_0 = matrix_row(gm, 0);
    ground.model_row_1 = matrix_row(gm, 1);
    ground.model_row_2 = matrix_row(gm, 2);
    ground.material.base_color = glm::vec4(0.225F, 0.218F, 0.19F, 1.0F);
    ground.material.roughness = 0.90F;
    ground.material.metallic = 0.0F;
    ground.material.ambient_occlusion = 1.0F;

    ++arena_scene_revision_;
    SceneRenderView view{};
    view.ground = ground;
    view.models = arena_models_;
    view.revision = arena_scene_revision_;
    const bool studio = studio_backdrop_ && studio_arena(arena_mode_);
    apply_backdrop(renderer_, studio, show_ground_, arena_mode_, b);
    view.has_ground = show_ground_ && !studio;
    view.sky_visible = true;
    view.sun_visible = true;

    std::string error;
    if (!renderer_.update_editor_scene(view, preview_temp_dir_.assets_dir(), error)) {
        set_status("Scene update failed: " + error, EditorTone::danger);
    }
    arena_scene_dirty_ = false;
}

void VegetationStudioApplication::frame_camera_to_arena() noexcept {
    follow_bounds_ = true;
    const Bounds& b = current_asset().bounds;
    const float h = std::max(b.extent.y * 2.0F, 0.8F);
    const float w = std::max({b.extent.x * 2.0F, b.extent.z * 2.0F, 0.8F});
    const float step = std::max(arena_spacing_, std::max(w, 1.F) * 1.15F + 0.8F);
    const float pitch = grass_tile_pitch(current_asset().recipe);

    switch (arena_mode_) {
    case VegArenaMode::seasons:
    case VegArenaMode::variants: {
        const auto& row = comparison_.mode == arena_mode_ ? comparison_.bounds : b;
        const float aspect = float(std::max(1U,desired_viewport_width_))/float(std::max(1U,desired_viewport_height_));
        const float tangent = std::tan(glm::radians(renderer_.vertical_fov_degrees())*.5F);
        const float dist = row.extent.z + std::max({row.extent.x/(aspect*.90F),row.extent.y/.67F,.1F})/tangent;
        const float lift = std::clamp(.025F * row.extent.x/std::max(.05F,row.extent.y),.025F,.24F);
        camera_ = make_look_at_camera(row.center+glm::vec3(0,lift*dist,dist),row.center);
        break;
    }
    case VegArenaMode::hero_single:
    case VegArenaMode::lod_lineup: {
        const bool row = arena_mode_ == VegArenaMode::lod_lineup;
        // Fit the generated silhouette including overhanging fronds. The AABB
        // alone overestimates the projection of long thin, leaning plants.
        const float lift = studio_backdrop_ ? std::clamp(w / h * .18F, .16F, .43F)
            : h > 3.F ? -.096F : std::clamp(w / h * .16F, .08F, .43F);
        const auto direction = row ? glm::vec3(0, .03F, 1) : glm::vec3(.44F, lift, -.90F);
        const auto view = make_look_at_camera(direction, glm::vec3(0));
        const float aspect = float(desired_viewport_width_) / float(std::max(1U, desired_viewport_height_));
        const float half_tan = std::tan(glm::radians(renderer_.vertical_fov_degrees()) * .5F);
        const float sx = 1.F / (half_tan * aspect * .89F);
        const float sy = 1.F / (half_tan * (row ? .70F : .80F));
        const auto count = row ? model_lod_count : 1U;
        float dist = camera_near * 2;
        for (std::size_t i = 0; i < count; ++i) {
            const float x = (float(i) - .5F * float(count - 1U)) * step;
            for (const auto& v : current_asset().lod_models[i].vertices) {
                const glm::vec3 p = glm::vec3(v.position[0] + x, v.position[1], v.position[2]) - b.center;
                const float fit = std::max({std::abs(glm::dot(view.right(),p)) * sx,
                    std::abs(glm::dot(view.up(),p)) * sy, camera_near * 2});
                dist = std::max(dist, fit - glm::dot(view.forward(),p));
            }
        }
        camera_ = make_look_at_camera(b.center - dist * view.forward(), b.center);
        break;
    }
    case VegArenaMode::grove_100: {
        const float dist = (pitch > 0.0F ? pitch : step) * 7.5F + h;
        camera_ = make_look_at_camera(
            glm::vec3(dist * 0.65F, std::max(h * 1.8F, dist * 0.42F), dist * 0.82F),
            glm::vec3(0.0F, b.center.y * 0.7F, 0.0F));
        break;
    }
    case VegArenaMode::forest_2500: {
        const float dist = (pitch > 0.0F ? pitch : step) * 18.0F + h * 2.0F;
        camera_ = make_look_at_camera(
            glm::vec3(dist * 0.55F, std::max(h * 2.4F, dist * 0.38F), dist * 0.85F),
            glm::vec3(0.0F, b.center.y * 0.5F, 0.0F));
        break;
    }
    case VegArenaMode::meadow_10000: {
        const float eff_step = pitch > 0.0F ? pitch : std::max(0.75F, w * 0.85F);
        const float dist = eff_step * 26.0F + h * 2.0F;
        camera_ = make_look_at_camera(
            glm::vec3(dist * 0.5F, std::max(h * 3.0F, dist * 0.42F), dist * 0.86F),
            glm::vec3(0.0F, b.center.y * 0.4F, 0.0F));
        break;
    }
    }
}

void VegetationStudioApplication::reload_projects_and_scan() {
    std::string error;
    if (project_registry_.load_or_initialize(default_project_registry_path(), error)) {
        const auto entries = project_registry_.entries();
        registered_projects_.assign(entries.begin(), entries.end());
    } else {
        registered_projects_.clear();
    }

    project_vegetation_.clear();
    if (!target_project_dir_.empty()) {
        const std::filesystem::path assets_root =
            resolve_project_assets_root(target_project_dir_);
        static_cast<void>(
            list_project_vegetation_assets(assets_root, project_vegetation_, error));
    }
}

void VegetationStudioApplication::select_project_directory(
    const std::filesystem::path& dir) {
    target_project_dir_ = dir;
    copy_to_buffer(target_project_buf_, path_to_utf8(target_project_dir_));
    project_vegetation_.clear();
    if (!target_project_dir_.empty()) {
        std::string error;
        const std::filesystem::path assets_root =
            resolve_project_assets_root(target_project_dir_);
        static_cast<void>(
            list_project_vegetation_assets(assets_root, project_vegetation_, error));
    }
}

void VegetationStudioApplication::main_loop() {
    while (running_) {
        auto frame_begin = std::chrono::steady_clock::now();

        SDL_Event event{};
        while (SDL_PollEvent(&event)) {
            process_sdl_event(event);
        }
        process_mcp_commands();

        if (!running_) {
            if (quit_after_mcp_flush_ || pending_mcp_screenshot_id_ == 0U) {
                break;
            }
        }

        if (mcp_control_.quit_requested.load(std::memory_order_acquire) &&
            pending_mcp_screenshot_id_ == 0U) {
            running_ = false;
            break;
        }

        int pixel_w = 0;
        int pixel_h = 0;
        if (window_) {
            SDL_GetWindowSizeInPixels(window_.get(), &pixel_w, &pixel_h);
        }
        if (pixel_w <= 0 || pixel_h <= 0) {
            SDL_WaitEventTimeout(nullptr, 16);
            continue;
        }

        const auto now = std::chrono::steady_clock::now();
        const float dt = std::clamp(
            std::chrono::duration<float>(now - last_frame_tick_).count(),
            0.0F,
            0.1F);
        last_frame_tick_ = now;

        bool rebuilt_this_frame = false;
        if (viewport_resize_pending_ &&
            std::chrono::duration_cast<std::chrono::milliseconds>(
                now - last_viewport_resize_time_).count() >= 50) {
            static_cast<void>(renderer_.prepare_editor_viewport(
                RenderExtent{desired_viewport_width_, desired_viewport_height_}));
            viewport_resize_pending_ = false;
            if (follow_bounds_) frame_camera_to_arena();
            rebuilt_this_frame = true;
        }

        if (sun_gi_dirty_) {
            LightingSettings lighting = renderer_.lighting_settings();
            lighting.dynamic = true;
            lighting.cycle = false;
            lighting.hour = static_cast<double>(sun_hour_);
            lighting.sky_intensity = sky_intensity_;
            lighting.voxel_gi = voxel_gi_enabled_;
            static_cast<void>(renderer_.set_lighting_settings(lighting));
            sun_gi_dirty_ = false;
        }

        if (preview_dirty_) {
            rebuild_vegetation_assets(frame_next_bake_);
            rebuilt_this_frame = true;
        } else {
            update_brush_preview();
        }
        if (arena_scene_dirty_) {
            update_arena_scene_if_dirty();
            rebuilt_this_frame = true;
        }
        if (rebuilt_this_frame) {
            renderer_.reset_metrics();
            frame_begin = std::chrono::steady_clock::now();
        }
        static_cast<void>(renderer_.poll_assets());
        synchronize_renderer_textures();

        gui_.new_frame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        build_ui();
        ImGui::Render();

        static_cast<void>(dt);
        FrameTimings timings{};
        const bool rendered = renderer_.draw_frame(
            timings, camera_.view_matrix(), ImGui::GetDrawData());
        synchronize_renderer_textures();
        complete_mcp_screenshot();

        if (rendered) {
            displayed_camera_ = camera_;
            displayed_fov_ = renderer_.vertical_fov_degrees();
            const auto extent = renderer_.render_extent();
            displayed_aspect_ = static_cast<float>(extent.width) / std::max(1.0F, static_cast<float>(extent.height));
            displayed_wind_seconds_ = renderer_.gpu_grass_wind_seconds();
            displayed_hero_surface_ = arena_mode_ == VegArenaMode::hero_single && hero_lod_ <= 0 && !arena_scene_dirty_ &&
                renderer_.resident_editor_model_count() > 0;
            displayed_paint_surface_ = displayed_hero_surface_ && !renderer_.visibility_settings().lod;
            const auto frame_end = std::chrono::steady_clock::now();
            timings.cpu_frame_ms = std::max(
                0.001,
                std::chrono::duration<double, std::milli>(frame_end - frame_begin).count());
            last_timings_ = timings;
            renderer_.record_metrics(timings);

            if (ui_metrics_.timed_frames == 0U ||
                rebuilt_this_frame ||
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    frame_end - last_metrics_tick_).count() >= 120) {
                ui_metrics_ = renderer_.metrics_snapshot(true);
                last_metrics_tick_ = frame_end;
            }
            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                    frame_end - last_title_tick_).count() >= 250) {
                update_window_title();
                last_title_tick_ = frame_end;
            }
        }

        if (smoke_frames_remaining_ > 0U) {
            --smoke_frames_remaining_;
            if (smoke_frames_remaining_ == 0U && pending_mcp_screenshot_id_ == 0U) {
                running_ = false;
            }
        }
    }
}

void VegetationStudioApplication::process_sdl_event(const SDL_Event& event) {
    if (imgui_initialized_) {
        ImGui_ImplSDL3_ProcessEvent(&event);
    }
    switch (event.type) {
    case SDL_EVENT_QUIT:
        running_ = false;
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event.window.windowID == main_window_id_) {
            running_ = false;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.key == SDLK_ESCAPE && !ImGui::GetIO().WantTextInput) {
            paint_brush_enabled_ = false;
        } else if (event.key.key == SDLK_F && !ImGui::GetIO().WantTextInput) {
            frame_camera_to_arena();
        }
        break;
    default:
        break;
    }
}

void VegetationStudioApplication::update_camera_controls(
    const float dt_seconds,
    const bool viewport_hovered,
    const bool viewport_focused) {
    const ImGuiIO& io = ImGui::GetIO();

    const bool selecting = io.KeyCtrl && recipe_.graph && arena_mode_ == VegArenaMode::hero_single && hero_lod_ <= 0;
    if (viewport_hovered && !paint_brush_enabled_ && !selecting && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        orbiting_ = true;
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) orbiting_ = false;
    if (orbiting_ && (io.MouseDelta.x != 0.F || io.MouseDelta.y != 0.F)) {
        follow_bounds_ = false;
        const auto target = current_asset().bounds.center;
        const auto offset = camera_.position() - target;
        const float dist = std::max(glm::length(offset),camera_near * 2.F);
        const float azimuth = std::atan2(offset.x,offset.z) - io.MouseDelta.x * .008F;
        const float elevation = std::clamp(std::asin(std::clamp(offset.y/dist,-1.F,1.F)) +
                                           io.MouseDelta.y * .008F,-1.55F,1.55F);
        const float radius = dist * std::cos(elevation);
        const glm::vec3 eye{radius*std::sin(azimuth),dist*std::sin(elevation),radius*std::cos(azimuth)};
        camera_ = make_look_at_camera(target+eye,target);
    }

    if (viewport_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        rmb_looking_ = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        rmb_looking_ = false;
    }

    if (viewport_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        mmb_panning_ = true;
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Middle)) {
        mmb_panning_ = false;
    }

    FlyCameraInput input{};
    if (rmb_looking_) {
        input.mouse_delta_x = io.MouseDelta.x;
        input.mouse_delta_y = io.MouseDelta.y;
    }
    if (mmb_panning_) {
        follow_bounds_ = false;
        const float pan_scale = std::max(0.015F, glm::length(camera_.position()) * 0.002F);
        const glm::vec3 delta =
            (-camera_.right() * io.MouseDelta.x + camera_.up() * io.MouseDelta.y) *
            pan_scale;
        camera_ = FlyCamera(
            camera_.position() + delta,
            camera_.yaw_radians(),
            camera_.pitch_radians());
    }
    if (viewport_hovered && std::abs(io.MouseWheel) > 0.001F) {
        follow_bounds_ = false;
        const float zoom_step =
            std::max(0.035F, glm::distance(camera_.position(), current_asset().bounds.center) * 0.14F) * io.MouseWheel;
        camera_ = FlyCamera(
            camera_.position() + camera_.forward() * zoom_step,
            camera_.yaw_radians(),
            camera_.pitch_radians());
    }

    if ((viewport_hovered || viewport_focused || rmb_looking_) && !io.WantTextInput) {
        input.forward = ImGui::IsKeyDown(ImGuiKey_W);
        input.backward = ImGui::IsKeyDown(ImGuiKey_S);
        input.right = ImGui::IsKeyDown(ImGuiKey_D);
        input.left = ImGui::IsKeyDown(ImGuiKey_A);
        input.up = ImGui::IsKeyDown(ImGuiKey_E);
        input.down = ImGui::IsKeyDown(ImGuiKey_Q);
        input.boost = ImGui::IsKeyDown(ImGuiKey_LeftShift) ||
                      ImGui::IsKeyDown(ImGuiKey_RightShift);
    }

    if (input.forward || input.backward || input.left || input.right ||
        input.up || input.down ||
        input.mouse_delta_x != 0.0F || input.mouse_delta_y != 0.0F) {
        follow_bounds_ = false;
        camera_.update(input, std::max(dt_seconds, 1.0F / 240.0F));
    }
}

std::optional<VegetationSurfaceHit> VegetationStudioApplication::pick_displayed_surface(ImVec2 uv) noexcept {
    const auto ray = compute_viewport_ray(displayed_camera_,displayed_fov_,uv,{0,0},{1,1},displayed_aspect_);
    const float near_distance = camera_near / glm::dot(ray,displayed_camera_.forward());
    return current_surface_.pick(displayed_camera_.position()+near_distance*ray,ray,displayed_wind_seconds_);
}

unsigned VegetationStudioApplication::pick_graph_node(ImVec2 uv) {
    if (!recipe_.graph || !displayed_hero_surface_ || arena_mode_ != VegArenaMode::hero_single ||
        hero_lod_ > 0 || preview_dirty_ || graph_pending_ || arena_scene_dirty_ || !preview_error_.empty() ||
        brush_preview_.dirty() || brush_preview_worker_.pending()) return 0;
    const auto hit = pick_displayed_surface(uv);
    return hit ? current_asset().source_node(hit->first_index) : 0;
}

void VegetationStudioApplication::handle_viewport_painting(
    const ImVec2 img_min,
    const ImVec2 img_max,
    const bool viewport_hovered) {
    last_brush_hit_.reset();
    const bool just_clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) || just_clicked) {
        has_last_stroke_center_ = false;
        brush_dragging_ = false;
    }
    const auto& io = ImGui::GetIO();
    if (!viewport_hovered || (!paint_brush_enabled_ && !io.KeyCtrl)) return;
    const ImVec2 uv{(io.MousePos.x-img_min.x)/std::max(1.F,img_max.x-img_min.x),
                    (io.MousePos.y-img_min.y)/std::max(1.F,img_max.y-img_min.y)};
    if (!paint_brush_enabled_) {
        if (!recipe_.graph) return;
        const auto id = pick_graph_node(uv);
        if (!id) return;
        const auto& nodes = recipe_.graph->nodes;
        const auto node = std::ranges::find(nodes,id,&GrowthNode::id);
        if (node == nodes.end()) return;
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        ImGui::SetTooltip("Select node %u   %s",id,node->label.c_str());
        if (just_clicked) graph_editor_.reveal_source(id);
        return;
    }
    if (!displayed_paint_surface_ || preview_dirty_ || graph_pending_ ||
        recipe_.asset_slug != current_asset().recipe.asset_slug || recipe_.seed != current_asset().recipe.seed ||
        arena_mode_ != VegArenaMode::hero_single) {
        return;
    }

    if (just_clicked && !rmb_looking_ && !mmb_panning_) brush_dragging_ = true;
    const auto hit_surface = pick_displayed_surface(uv);
    if (!hit_surface || !hit_surface->paintable) return;
    last_brush_hit_ = hit_surface->visible_position;

    if (const auto screen_pt = project_world_to_screen(displayed_camera_, displayed_fov_, *last_brush_hit_,
            img_min, img_max, displayed_aspect_)) {
        const float dist = glm::dot(*last_brush_hit_ - displayed_camera_.position(), displayed_camera_.forward());
        const float height_px = std::max(img_max.y - img_min.y, 1.0F);
        const float px_per_meter =
            height_px / (2.0F * dist * std::tan(glm::radians(displayed_fov_) * 0.5F));
        const float screen_radius = std::clamp(brush_radius_ * px_per_meter, 8.0F, 140.0F);
        const ImU32 ring_col =
            brush_mode_ == VegetationPaintMode::prune_bare
                ? IM_COL32(255, 110, 90, 230)
                : IM_COL32(
                      static_cast<int>(brush_color_srgb_.r * 255.0F),
                      static_cast<int>(brush_color_srgb_.g * 255.0F),
                      static_cast<int>(brush_color_srgb_.b * 255.0F),
                      230);
        ImDrawList* const dl = ImGui::GetWindowDrawList();
        dl->AddCircle(*screen_pt, screen_radius, ring_col, 32, 2.0F);
        dl->AddCircleFilled(*screen_pt, 3.5F, ring_col);
    }

    if (!rmb_looking_ && !mmb_panning_ && brush_dragging_) {
        const glm::vec3 hit = hit_surface->reference_position;
        const float min_step = std::max(brush_radius_ * 0.30F, 0.12F);
        const bool moved_far_enough =
            !has_last_stroke_center_ ||
            glm::length(hit - last_stroke_center_) >= min_step;
        if (just_clicked || moved_far_enough) {
            const VegetationPaintStroke sample{
                .local_center = hit,
                .radius = brush_radius_,
                .strength = brush_strength_,
                .falloff = brush_falloff_,
                .mode = brush_mode_,
                .tint_srgb = brush_color_srgb_,
            };
            if (!paint_history_.append(recipe_.paint_strokes, sample, maximum_vegetation_paint_strokes,
                    has_last_stroke_center_)) {
                if (just_clicked) set_status("Crown paint limit reached. Undo a stroke or clear paint to continue.",
                    EditorTone::warning);
                return;
            }
            last_stroke_center_ = hit;
            has_last_stroke_center_ = true;
            brush_preview_.record(*hit_surface);
        }
    }
}

void VegetationStudioApplication::process_mcp_commands() {
    VegMcpCommand cmd;
    while (mcp_control_.requests.try_pop(cmd)) {
        execute_mcp_command(cmd);
    }
}

void VegetationStudioApplication::execute_mcp_command(const VegMcpCommand& cmd) {
    VegMcpResponse resp{};
    resp.request_id = cmd.request_id;
    resp.ok = false;

    const std::string_view tool = cmd.tool_name;
    const Json& args = cmd.arguments;

    if (tool == "veg.list_presets") {
        Json presets = Json::array();
        for (const VegetationPresetInfo& info : vegetation_presets()) {
            presets.push_back(Json{
                {"id", info.id},
                {"label", info.label},
                {"category", info.category},
                {"archetype", to_token(info.recipe.archetype)},
                {"foliage_mode", to_token(info.recipe.foliage_mode)},
                {"seed", info.recipe.seed},
            });
        }
        resp.ok = true;
        resp.payload = Json{{"presets", std::move(presets)}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.get_state") {
        resp.ok = true;
        resp.payload = build_state_json();
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.apply_preset") {
        if (!args.contains("preset_id") || !args["preset_id"].is_string()) {
            resp.error = "veg.apply_preset requires string 'preset_id'.";
            push_mcp_response(std::move(resp));
            return;
        }
        const std::string preset_id = args["preset_id"].get<std::string>();
        const auto preset = find_vegetation_preset(preset_id);
        if (!preset) {
            resp.error = "Unknown vegetation preset '" + preset_id + "'.";
            push_mcp_response(std::move(resp));
            return;
        }
        paint_history_.reset();
        has_last_stroke_center_ = false;
        recipe_ = preset->recipe;
        graph_editor_.reset();
        if (args.contains("seed") && args["seed"].is_number_unsigned()) {
            recipe_.seed = args["seed"].get<std::uint32_t>();
        }
        rebuild_vegetation_assets(true /*frame_camera*/);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{{"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.edit_graph") {
        const bool choose = args.contains("action") && args["action"] == "choose_variant";
        if (args.contains("background") && !args["background"].is_boolean()) {
            resp.error = "Use a boolean for background.";
        } else if (args.contains("action") && args["action"] == "pick") {
            const auto coordinate = [&](const char* key) {
                return args.contains(key) && args[key].is_number() && args[key] >= 0 && args[key] <= 1;
            };
            if (!coordinate("x") || !coordinate("y")) {
                resp.error = "Specify normalized viewport coordinates x and y in [0,1].";
            } else if (const auto id = pick_graph_node({args["x"].get<float>(),args["y"].get<float>()})) {
                graph_editor_.reveal_source(id);
                resp.ok = true;
                resp.payload = Json{{"state",build_state_json()}};
            } else {
                resp.error = "No growth node at that point. Pick a visible surface in a completed Hero preview at Auto or LOD0.";
            }
        } else if (choose && (!args.contains("index") || !args["index"].is_number_integer() ||
                   args["index"] < 0 || args["index"] >= comparison_.entries.size() ||
                   !select_comparison_entry(args["index"].get<unsigned>()))) {
            resp.error = "Choose a valid entry (0-3) from a completed seasons or variants comparison.";
        } else if (!choose && !graph_editor_.edit(recipe_, args)) {
            resp.error = graph_editor_.error();
        } else {
            if (choose || graph_editor_.take_change()) {
                if (!choose) queue_recipe_preview(graph_editor_.take_new_document());
                if (!args.value("background",false)) {
                    rebuild_vegetation_assets(frame_next_bake_);
                    update_arena_scene_if_dirty();
                }
            }
            resp.ok = true;
            resp.payload = Json{{"state", build_state_json()}};
        }
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.set_recipe") {
        const Json& patch =
            (args.contains("recipe") && args["recipe"].is_object())
                ? args["recipe"]
                : args;
        if (!patch.is_object()) {
            resp.error = "veg.set_recipe requires an object patch.";
            push_mcp_response(std::move(resp));
            return;
        }
        if (const auto strokes = patch.find("paint_strokes"); strokes != patch.end() &&
            (!strokes->is_array() || strokes->size() > maximum_vegetation_paint_strokes ||
             !std::ranges::all_of(*strokes, [](const Json& stroke) { return stroke.is_object(); }))) {
            resp.error = "paint_strokes must be an array of up to " +
                std::to_string(maximum_vegetation_paint_strokes) + " paint samples.";
            push_mcp_response(std::move(resp));
            return;
        }
        Json merged = serialize_vegetation_recipe_json(recipe_);
        if (patch.contains("version") && patch["version"] == 1 && !patch.contains("graph"))
            merged.erase("graph");
        for (const auto& [k, v] : patch.items()) {
            if (v.is_object() && merged.contains(k) && merged[k].is_object()) {
                for (const auto& [sk, sv] : v.items()) {
                    merged[k][sk] = sv;
                }
            } else {
                merged[k] = v;
            }
        }
        VegetationRecipe next{};
        std::string parse_err;
        if (!deserialize_vegetation_recipe_json(merged, next, parse_err)) {
            resp.error = parse_err;
            push_mcp_response(std::move(resp));
            return;
        }
        next = sanitize_vegetation_recipe(std::move(next));
        if (next.paint_strokes != recipe_.paint_strokes) {
            paint_history_.reset();
            has_last_stroke_center_ = false;
        }
        if (next.graph != recipe_.graph || next.archetype != recipe_.archetype) graph_editor_.reset();
        recipe_ = std::move(next);
        rebuild_vegetation_assets(false);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{{"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.randomize_seed") {
        if (args.contains("seed") && args["seed"].is_number_unsigned()) {
            recipe_.seed = args["seed"].get<std::uint32_t>();
        } else {
            recipe_.seed = next_plant_seed(recipe_.seed);
        }
        rebuild_vegetation_assets(false);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{{"seed", recipe_.seed}, {"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.paint_foliage") {
        if (!args.contains("mode") || !args["mode"].is_string()) {
            resp.error = "veg.paint_foliage requires string 'mode'.";
            push_mcp_response(std::move(resp));
            return;
        }
        const auto mode = parse_vegetation_paint_mode(args["mode"].get<std::string>());
        if (!mode) {
            resp.error = "Invalid paint mode.";
            push_mcp_response(std::move(resp));
            return;
        }
        glm::vec3 center{0.0F};
        if (!args.contains("center") || !parse_vec3_json(args["center"], center)) {
            resp.error = "veg.paint_foliage requires numeric [x,y,z] 'center'.";
            push_mcp_response(std::move(resp));
            return;
        }
        VegetationPaintStroke stroke{};
        stroke.mode = *mode;
        stroke.local_center = center;
        if (args.contains("radius") && args["radius"].is_number()) {
            stroke.radius = std::clamp(args["radius"].get<float>(), 0.05F, 12.0F);
        }
        if (args.contains("strength") && args["strength"].is_number()) {
            stroke.strength = std::clamp(args["strength"].get<float>(), 0.05F, 1.0F);
        }
        if (args.contains("falloff") && args["falloff"].is_number()) {
            stroke.falloff = std::clamp(args["falloff"].get<float>(), 0.0F, 1.0F);
        }
        if (args.contains("color")) {
            glm::vec3 col{stroke.tint_srgb};
            if (!parse_vec3_json(args["color"], col)) {
                resp.error = "veg.paint_foliage 'color' must be numeric [r,g,b].";
                push_mcp_response(std::move(resp));
                return;
            }
            stroke.tint_srgb = glm::clamp(col, glm::vec3(0.0F), glm::vec3(1.0F));
        }
        if (!paint_history_.append(recipe_.paint_strokes, stroke, maximum_vegetation_paint_strokes, false)) {
            resp.error = "Crown paint sample limit reached.";
            push_mcp_response(std::move(resp));
            return;
        }
        has_last_stroke_center_ = false;
        rebuild_vegetation_assets(false);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{
            {"stroke_count", recipe_.paint_strokes.size()},
            {"state", build_state_json()},
        };
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.clear_paint" || tool == "veg.undo_paint" || tool == "veg.redo_paint") {
        auto& layer = recipe_.paint_strokes;
        const bool changed = tool == "veg.undo_paint" ? paint_history_.undo(layer)
            : tool == "veg.redo_paint" ? paint_history_.redo(layer) : paint_history_.clear(layer);
        if (changed) {
            has_last_stroke_center_ = false;
            rebuild_vegetation_assets(false);
            update_arena_scene_if_dirty();
        }
        resp.ok = true;
        resp.payload = Json{{"changed", changed}, {"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.set_arena") {
        if (!args.contains("mode") || !args["mode"].is_string()) {
            resp.error = "veg.set_arena requires string 'mode'.";
            push_mcp_response(std::move(resp));
            return;
        }
        const auto parsed = parse_arena_mode(args["mode"].get<std::string>());
        if (!parsed) {
            resp.error = "Invalid arena mode.";
            push_mcp_response(std::move(resp));
            return;
        }
        const auto valid_number = [&](const char* key, double lo, double hi) {
            if (!args.contains(key)) return true;
            const auto& v = args.at(key);
            return v.is_number() && v.get<double>() >= lo && v.get<double>() <= hi;
        };
        for (const auto* key : {"mesh_shaders", "ground", "studio", "voxel_gi", "wireframe"}) {
            if (args.contains(key) && !args[key].is_boolean()) {
                resp.error = std::string(key) + " must be a boolean.";
                push_mcp_response(std::move(resp));
                return;
            }
        }
        if (!valid_number("spacing", 0.5, 60.) || !valid_number("sun_hour", 5., 20.5) ||
            !valid_number("sky_intensity", 0., 8.) || !valid_number("lod", -1., 5.) ||
            (args.contains("lod") && !args["lod"].is_number_integer())) {
            resp.error = "Invalid spacing, sunlight or hero LOD. Use -1 for automatic detail or 0 through 5.";
        } else if (args.value("studio", false) && !supports_studio<Renderer>) {
            resp.error = "This NaneTools SDK does not support a studio backdrop.";
        } else if (args.value("wireframe", false) && !renderer_.wireframe_supported()) {
            resp.error = "Wireframe is unavailable on this device.";
        } else if (args.contains("aa") && (!args["aa"].is_string() ||
                   !set_preview_aa(args["aa"].get_ref<const std::string&>()))) {
            resp.error = "Unsupported preview AA. Use off, smaa or smaa_t2x.";
        }
        if (!resp.error.empty()) {
            push_mcp_response(std::move(resp));
            return;
        }
        if (args.contains("wireframe")) static_cast<void>(renderer_.set_wireframe(args["wireframe"].get<bool>()));
        if (args.contains("mesh_shaders")) {
            renderer_.set_mesh_shader_drawing(args["mesh_shaders"].get<bool>());
        }
        show_ground_ = args.value("ground", show_ground_);
        studio_backdrop_ = args.value("studio", studio_backdrop_);
        hero_lod_ = args.value("lod", hero_lod_);
        if (hero_lod_ > 0) paint_brush_enabled_ = false;
        if (args.contains("sun_hour") || args.contains("sky_intensity") || args.contains("voxel_gi")) {
            sun_hour_ = args.value("sun_hour", sun_hour_);
            sky_intensity_ = args.value("sky_intensity", sky_intensity_);
            voxel_gi_enabled_ = args.value("voxel_gi", voxel_gi_enabled_);
            sun_gi_dirty_ = true;
        }
        if (args.contains("spacing") && args["spacing"].is_number()) {
            arena_spacing_ = std::clamp(args["spacing"].get<float>(), 0.5F, 60.0F);
        }
        set_arena_mode(*parsed);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{{"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.set_camera") {
        if ((args.contains("frame_bounds") && !args["frame_bounds"].is_boolean()) ||
            (args.contains("fov_degrees") && (!args["fov_degrees"].is_number() ||
             !std::isfinite(args["fov_degrees"].get<float>())))) {
            resp.error = "Expected boolean frame_bounds and numeric fov_degrees.";
            push_mcp_response(std::move(resp));
            return;
        }
        if (args.contains("fov_degrees") && args["fov_degrees"].is_number()) {
            renderer_.set_vertical_fov_degrees(args["fov_degrees"].get<float>());
        }
        if (args.value("frame_bounds", false)) {
            frame_camera_to_arena();
        } else if (args.contains("position")) {
            glm::vec3 pos{0.0F};
            if (!parse_vec3_json(args["position"], pos)) {
                resp.error = "veg.set_camera 'position' must be numeric [x,y,z].";
                push_mcp_response(std::move(resp));
                return;
            }
            if (args.contains("target")) {
                glm::vec3 target{0.0F};
                if (!parse_vec3_json(args["target"], target)) {
                    resp.error = "veg.set_camera 'target' must be numeric [x,y,z].";
                    push_mcp_response(std::move(resp));
                    return;
                }
                camera_ = make_look_at_camera(pos, target);
            } else {
                camera_ = FlyCamera(pos, camera_.yaw_radians(), camera_.pitch_radians());
            }
            follow_bounds_ = false;
        }
        resp.ok = true;
        resp.payload = Json{{"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.export_to_project") {
        std::filesystem::path project_dir = target_project_dir_;
        if (args.contains("project_dir") && args["project_dir"].is_string() &&
            !args["project_dir"].get<std::string>().empty()) {
            project_dir = path_from_utf8(args["project_dir"].get<std::string>());
        }
        if (project_dir.empty()) {
            resp.error = "No target project_dir specified or selected.";
            push_mcp_response(std::move(resp));
            return;
        }
        std::string subdir(category_subdir_buf_.data());
        if (args.contains("category_subdir") && args["category_subdir"].is_string() &&
            !args["category_subdir"].get<std::string>().empty()) {
            subdir = args["category_subdir"].get<std::string>();
            copy_to_buffer(category_subdir_buf_, subdir);
        }
        if (args.contains("asset_slug") && args["asset_slug"].is_string() &&
            !args["asset_slug"].get<std::string>().empty()) {
            const std::string clean_slug =
                sanitize_vegetation_slug(args["asset_slug"].get<std::string>());
            if (clean_slug != recipe_.asset_slug) {
                recipe_.asset_slug = clean_slug;
                rebuild_vegetation_assets(false);
                update_arena_scene_if_dirty();
            }
        }

        const std::filesystem::path asset_root =
            resolve_project_assets_root(project_dir);
        VegetationExportSummary summary{};
        std::string export_err;
        if (!export_current_recipe(asset_root, subdir, summary, export_err)) {
            resp.error = export_err;
            push_mcp_response(std::move(resp));
            return;
        }
        last_export_ = summary;
        select_project_directory(project_dir);
        set_status("Exported to " + path_to_utf8(summary.package_directory), EditorTone::success);

        resp.ok = true;
        resp.payload = Json{
            {"asset_root", path_to_utf8(summary.asset_root)},
            {"package_directory", path_to_utf8(summary.package_directory)},
            {"recipe_file", path_to_utf8(summary.recipe_file)},
            {"lod0_model_file", path_to_utf8(summary.lod0_model_file)},
            {"lod0_relative_path", summary.lod0_relative_path},
            {"recipe_relative_path", summary.recipe_relative_path},
            {"material_count", summary.material_files.size()},
            {"texture_count", summary.texture_files.size()},
        };
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.save_recipe") {
        if (!args.contains("path") || !args["path"].is_string() ||
            (args.contains("overwrite") && !args["overwrite"].is_boolean())) {
            resp.error = "Specify a .naneveg.json path and optional boolean overwrite.";
        } else {
            const auto path = path_from_utf8(args["path"].get_ref<const std::string&>());
            std::error_code ec;
            if (!args.value("overwrite",false) && (std::filesystem::exists(path,ec) || ec)) {
                resp.error = ec ? ec.message() : "The recipe already exists. Pass overwrite=true to replace it.";
            } else if (save_vegetation_recipe(path,recipe_,resp.error)) {
                resp.ok = true;
                resp.payload = Json{{"recipe_file",path_to_utf8(path)}};
            }
        }
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.open_from_project") {
        if (!args.contains("path") || !args["path"].is_string()) {
            resp.error = "veg.open_from_project requires string 'path'.";
            push_mcp_response(std::move(resp));
            return;
        }
        std::filesystem::path target = path_from_utf8(args["path"].get<std::string>());
        if (target.is_relative() && !target_project_dir_.empty()) {
            const std::filesystem::path candidate =
                resolve_project_assets_root(target_project_dir_) / target;
            if (std::filesystem::exists(candidate)) {
                target = candidate;
            }
        }
        VegetationRecipe loaded{};
        std::string open_err;
        if (!open_vegetation_package(target, loaded, open_err)) {
            resp.error = open_err;
            push_mcp_response(std::move(resp));
            return;
        }
        paint_history_.reset();
        has_last_stroke_center_ = false;
        recipe_ = sanitize_vegetation_recipe(std::move(loaded));
        graph_editor_.reset();
        rebuild_vegetation_assets(true);
        update_arena_scene_if_dirty();
        resp.ok = true;
        resp.payload = Json{{"state", build_state_json()}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "veg.list_project_vegetation") {
        std::filesystem::path project_dir = target_project_dir_;
        if (args.contains("project_dir") && args["project_dir"].is_string() &&
            !args["project_dir"].get<std::string>().empty()) {
            project_dir = path_from_utf8(args["project_dir"].get<std::string>());
        }
        if (project_dir.empty()) {
            resp.error = "No project_dir specified.";
            push_mcp_response(std::move(resp));
            return;
        }
        std::vector<ProjectVegetationEntry> entries{};
        std::string list_err;
        const std::filesystem::path asset_root = resolve_project_assets_root(project_dir);
        if (!list_project_vegetation_assets(asset_root, entries, list_err)) {
            resp.error = list_err;
            push_mcp_response(std::move(resp));
            return;
        }
        Json list = Json::array();
        for (const ProjectVegetationEntry& e : entries) {
            list.push_back(Json{
                {"asset_slug", e.asset_slug},
                {"display_name", e.display_name},
                {"archetype", to_token(e.archetype)},
                {"recipe_relative_path", e.recipe_relative_path},
                {"lod0_relative_path", e.lod0_relative_path},
                {"recipe_absolute_path", path_to_utf8(e.recipe_absolute_path)},
            });
        }
        resp.ok = true;
        resp.payload = Json{
            {"asset_root", path_to_utf8(asset_root)},
            {"assets", std::move(list)},
        };
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "render.reset_metrics") {
        // Only the main thread touches this accumulator. No readback or GPU
        // wait is necessary. Warm up before resetting to drain previous work.
        renderer_.reset_metrics();
        ui_metrics_ = {};
        resp.ok = true;
        resp.payload = Json{{"reset",true}};
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "render.get_metrics") {
        resp.ok = true;
        resp.payload = build_metrics_json();
        push_mcp_response(std::move(resp));
        return;
    }

    if (tool == "capture.screenshot") {
        if (pending_mcp_screenshot_id_ != 0U) {
            resp.error = "Another MCP screenshot capture is already pending.";
            push_mcp_response(std::move(resp));
            return;
        }
        if (!renderer_.request_screenshot()) {
            resp.error = "Screenshot capture is unavailable on this swapchain.";
            push_mcp_response(std::move(resp));
            return;
        }
        pending_mcp_screenshot_id_ = cmd.request_id;
        pending_mcp_screenshot_path_.clear();
        if (args.contains("output_path") && args["output_path"].is_string()) {
            pending_mcp_screenshot_path_ = args["output_path"].get<std::string>();
        }
        return;
    }

    if (tool == "engine.quit") {
        quit_after_mcp_flush_ = true;
        running_ = false;
        resp.ok = true;
        resp.payload = Json{{"quitting", true}};
        push_mcp_response(std::move(resp));
        return;
    }

    resp.error = "Unhandled tool: " + cmd.tool_name;
    push_mcp_response(std::move(resp));
}

void VegetationStudioApplication::complete_mcp_screenshot() {
    if (pending_mcp_screenshot_id_ == 0U && !save_manual_screenshot_) {
        return;
    }
    const auto capture = renderer_.take_completed_screenshot();
    if (!capture.has_value()) {
        return;
    }

    if (pending_mcp_screenshot_id_ != 0U) {
        VegMcpResponse resp{};
        resp.request_id = pending_mcp_screenshot_id_;
        if (!*capture) {
            resp.ok = false;
            resp.error = capture->error.empty()
                ? "Screenshot capture failed."
                : capture->error;
        } else {
            PngEncodeResult png = encode_png_rgba(
                capture->rgba, capture->width, capture->height);
            if (!png) {
                resp.ok = false;
                resp.error = png.error;
            } else {
                std::string write_err;
                bool disk_ok = true;
                if (!pending_mcp_screenshot_path_.empty()) {
                    disk_ok = write_binary_file_local(
                        path_from_utf8(pending_mcp_screenshot_path_),
                        png.bytes,
                        write_err);
                }
                if (!disk_ok) {
                    resp.ok = false;
                    resp.error = write_err;
                } else {
                    resp.ok = true;
                    resp.screenshot_width = capture->width;
                    resp.screenshot_height = capture->height;
                    resp.payload = Json{
                        {"width", capture->width},
                        {"height", capture->height},
                        {"png_bytes", png.bytes.size()},
                        {"saved_path", pending_mcp_screenshot_path_},
                    };
                    resp.screenshot_png = std::move(png.bytes);
                }
            }
        }
        pending_mcp_screenshot_id_ = 0U;
        pending_mcp_screenshot_path_.clear();
        push_mcp_response(std::move(resp));
    }

    if (save_manual_screenshot_) {
        save_manual_screenshot_ = false;
        if (*capture) {
            const PngEncodeResult png = encode_png_rgba(
                capture->rgba, capture->width, capture->height);
            if (png) {
                const auto ticks = static_cast<std::uint64_t>(
                    std::chrono::system_clock::now().time_since_epoch().count() / 1'000'000ULL);
                const std::filesystem::path out_file =
                    default_workspace_root() / "screenshots" /
                    ("veg_" + recipe_.asset_slug + "_" + std::to_string(ticks) + ".png");
                std::string err;
                if (write_binary_file_local(out_file, png.bytes, err)) {
                    set_status("Saved screenshot: " + path_to_utf8(out_file), EditorTone::success);
                } else {
                    set_status("Screenshot write failed: " + err, EditorTone::danger);
                }
            }
        }
    }
}

void VegetationStudioApplication::push_mcp_response(VegMcpResponse response) {
    if (!mcp_control_.responses.try_push(std::move(response))) {
        std::cerr << "Vegetation Studio MCP response queue full; dropping response.\n";
    }
    mcp_control_.notify_response_available();
}

nlohmann::json VegetationStudioApplication::build_state_json() const {
    const VegetationOptimizationReport& rep = current_asset().report;
    Json entries = Json::array();
    if (is_comparison(arena_mode_) && comparison_.mode == arena_mode_) {
        for (const auto& entry : comparison_.entries) entries.push_back({
            {"season",season_names.at(std::to_underlying(entry.season))},{"snow",entry.snow},
            {"seed",entry.seed},{"triangles",entry.triangles},{"x",entry.x},{"error",entry.error}});
    }
    Json export_json = nullptr;
    if (last_export_.has_value()) {
        export_json = Json{
            {"asset_root", path_to_utf8(last_export_->asset_root)},
            {"package_directory", path_to_utf8(last_export_->package_directory)},
            {"recipe_relative_path", last_export_->recipe_relative_path},
            {"lod0_relative_path", last_export_->lod0_relative_path},
        };
    }
    return Json{
        {"recipe", serialize_vegetation_recipe_json(recipe_)},
        {"graph_editor", graph_editor_.state()},
        {"preview", {{"pending", preview_dirty_ || graph_pending_ || brush_preview_.dirty() || brush_preview_worker_.pending()},
                     {"error", preview_error_}}},
        {"bounds", Json{
            {"center", Json::array({current_asset().bounds.center.x, current_asset().bounds.center.y, current_asset().bounds.center.z})},
            {"extent", Json::array({current_asset().bounds.extent.x, current_asset().bounds.extent.y, current_asset().bounds.extent.z})},
        }},
        {"report", Json{
            {"vertices", rep.vertices},
            {"triangles", rep.triangles},
            {"submeshes", rep.submeshes},
            {"meshlets", rep.meshlets},
            {"meshlet_vertices", rep.meshlet_vertices},
            {"meshlet_bytes_total", rep.meshlet_bytes_total},
            {"blade_counts", rep.blade_counts},
            {"nodes", node_costs(rep)},
            {"projection_triangles", rep.projection_triangles},
            {"wood_triangles", rep.wood_triangles},
            {"leaf_triangles", rep.leaf_triangles},
            {"projected_canopy", rep.projected_canopy},
            {"geometric_errors", rep.geometric_errors},
            {"float_vertex_bytes_total", rep.float_vertex_bytes_total},
            {"packed_vertex_bytes_total", rep.packed_vertex_bytes_total},
            {"texture_rgba_bytes_total", rep.texture_rgba_bytes_total},
            {"alpha_coverage_ratio", rep.alpha_coverage_ratio},
            {"estimated_overdraw_factor", rep.estimated_overdraw_factor},
            {"has_foliage_submesh", rep.has_foliage_submesh},
            {"uses_gpu_grass", rep.uses_gpu_grass},
            {"budget_grade", rep.budget_grade},
            {"budget_notes", rep.budget_notes},
        }},
        {"arena", Json{
            {"mode", arena_mode_token(arena_mode_)},
            {"comparison",std::move(entries)},
            {"spacing", arena_spacing_},
            {"lod", hero_lod_},
            {"ground", show_ground_},
            {"studio", studio_backdrop_ && studio_arena(arena_mode_)},
            {"grid_metres", studio_backdrop_ && studio_arena(arena_mode_) && show_ground_
                ? grid_step(current_asset().bounds) : 0.F},
            {"wireframe", renderer_.wireframe()},
            {"wireframe_supported", renderer_.wireframe_supported()},
            {"aa", renderer_.anti_aliasing().method == AntiAliasingMethod::smaa ?
                 (renderer_.anti_aliasing().smaa_mode == SmaaMode::x1 ? "smaa" : "smaa_t2x") : "off"},
            {"tile_pitch_meters", grass_tile_pitch(current_asset().recipe)},
            {"submitted_instances", arena_models_.size()},
            {"target_instances", arena_target_instance_count(arena_mode_)},
        }},
        {"camera", Json{
            {"position", Json::array({camera_.position().x, camera_.position().y, camera_.position().z})},
            {"forward", Json::array({camera_.forward().x, camera_.forward().y, camera_.forward().z})},
            {"fov_degrees", renderer_.vertical_fov_degrees()},
        }},
        {"lighting", Json{
            {"sun_hour", sun_hour_},
            {"sky_intensity", sky_intensity_},
            {"voxel_gi", voxel_gi_enabled_},
        }},
        {"paint_brush", Json{
            {"enabled", paint_brush_enabled_},
            {"mode", to_token(brush_mode_)},
            {"radius", brush_radius_},
            {"strength", brush_strength_},
            {"falloff", brush_falloff_},
            {"stroke_count", recipe_.paint_strokes.size()},
            {"can_undo", paint_history_.can_undo(recipe_.paint_strokes)},
            {"can_redo", paint_history_.can_redo()},
        }},
        {"target_project_dir", path_to_utf8(target_project_dir_)},
        {"last_export", std::move(export_json)},
        {"metrics", build_metrics_json()},
    };
}

nlohmann::json VegetationStudioApplication::build_metrics_json() const {
    const PerformanceSnapshot snap = renderer_.metrics_snapshot(true);
    const auto mesh = renderer_.mesh_shader_stats();
    const auto extent = renderer_.render_extent();
    const VisibilityStatistics& vis = renderer_.visibility_statistics();
    return Json{
        {"frames_rendered", snap.frames_rendered},
        {"interval", {
            {"timed_frames", snap.timed_frames},
            {"percentile_samples", snap.samples_in_window},
            {"average_fps", snap.average_fps},
            {"cpu_frame_ms", snap.average.cpu_frame_ms},
            {"fence_wait_ms", snap.average.fence_wait_ms},
            {"acquire_ms", snap.average.acquire_ms},
            {"command_record_ms", snap.average.command_record_ms},
            {"queue_submit_ms", snap.average.queue_submit_ms},
            {"present_ms", snap.average.present_ms},
            {"gpu_frame_ms", snap.average.gpu_frame_ms},
            {"gpu_geometry_ms", snap.average.gpu_geometry_ms},
            {"gpu_shadow_ms", snap.average.gpu_shadow_ms},
            {"gpu_depth_prepass_ms", snap.average.gpu_depth_prepass_ms},
            {"gpu_visibility_ms", snap.average.gpu_visibility_ms},
            {"gpu_postprocess_ms", snap.average.gpu_postprocess_ms},
            {"gpu_subsurface_ms", snap.average.gpu_subsurface_ms},
        }},
        {"instantaneous_fps", snap.instantaneous_fps},
        {"one_second_average_fps", snap.one_second_average_fps},
        {"one_percent_low_fps", snap.one_percent_low_fps},
        {"cpu_frame_ms", snap.latest.cpu_frame_ms},
        {"gpu_frame_ms", snap.latest.gpu_frame_ms},
        {"command_record_ms", snap.latest.command_record_ms},
        {"fence_wait_ms", snap.latest.fence_wait_ms},
        {"acquire_ms", snap.latest.acquire_ms},
        {"queue_submit_ms", snap.latest.queue_submit_ms},
        {"present_ms", snap.latest.present_ms},
        {"gpu_geometry_ms", snap.latest.gpu_geometry_ms},
        {"gpu_shadow_ms", snap.latest.gpu_shadow_ms},
        {"gpu_depth_prepass_ms", snap.latest.gpu_depth_prepass_ms},
        {"gpu_postprocess_ms", snap.latest.gpu_postprocess_ms},
        {"render_extent", Json::array({extent.width, extent.height})},
        {"mesh_shaders", {{"mode", to_token(mesh.mode)}, {"enabled", mesh.enabled},
                          {"draw_commands", mesh.draw_commands}}},
        {"gpu_visibility_ms", snap.latest.gpu_visibility_ms},
        {"gpu_subsurface_ms", snap.latest.gpu_subsurface_ms},
        {"present_mode", renderer_.present_mode_name()},
        {"visibility_backend", renderer_.visibility_backend()},
        {"gpu_visibility_active", renderer_.gpu_visibility_active()},
        {"model_vertex_format", to_token(renderer_.model_vertex_format_actual())},
        {"visibility", Json{
            {"submitted", vis.submitted},
            {"visible", vis.visible},
            {"frustum_rejected", vis.frustum_rejected},
            {"occlusion_rejected", vis.occlusion_rejected},
            {"lod_instances", vis.lod_instances},
            {"triangles", vis.triangles},
        }},
        {"gpu_resources", Json{
            {"resident_models", renderer_.resident_editor_model_count()},
            {"resident_textures", renderer_.resident_editor_texture_count()},
            {"model_gpu_bytes", renderer_.editor_model_gpu_bytes()},
            {"texture_gpu_bytes", renderer_.editor_texture_gpu_bytes()},
            {"gpu_grass_instances", renderer_.gpu_grass_instances()},
            {"gpu_grass_wind_seconds", renderer_.gpu_grass_wind_seconds()},
        }},
    };
}

void VegetationStudioApplication::build_ui() {
    draw_top_bar();
    auto* vp = ImGui::GetMainViewport();
    const auto id = ImGui::DockSpaceOverViewport(0, vp);
    const bool new_layout = !dock_layout_initialized_;
    if (new_layout) {
        ImGui::DockBuilderRemoveNode(id);
        ImGui::DockBuilderAddNode(id, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(id, vp->WorkSize);
        ImGui::DockBuilderSetNodePos(id, vp->WorkPos);
        ImGuiID center = id, right{}, graph{};
        const float width = std::max(vp->WorkSize.x, 1.F);
        ImGui::DockBuilderSplitNode(center, ImGuiDir_Right,
            std::min(.47F, std::clamp(width * .29F, 410.F, 680.F) / width), &right, &center);
        ImGui::DockBuilderSplitNode(right, ImGuiDir_Up, .44F, &graph, &right);
        ImGui::DockBuilderDockWindow("Live 3D Viewport", center);
        ImGui::DockBuilderDockWindow("LOD & Perf", center);
        ImGui::DockBuilderDockWindow("Growth Graph", graph);
        ImGui::DockBuilderDockWindow("Archetype & Growth", graph);
        ImGui::DockBuilderDockWindow("Inspector", right);
        ImGui::DockBuilderFinish(id);
        dock_layout_initialized_ = true;
    }
    draw_bottom_panel();
    draw_left_panel();
    draw_viewport_panel();
    draw_right_panel();
    focus_default_tabs_ = new_layout;
    if (graph_editor_.show_inspector && paint_brush_enabled_) {
        paint_brush_enabled_ = false;
        arena_scene_dirty_ = true;
    }
    if (graph_editor_.take_change()) queue_recipe_preview(graph_editor_.take_new_document());
}

bool VegetationStudioApplication::set_preview_aa(std::string_view mode) {
    if (mode == "off") return renderer_.set_anti_aliasing(AntiAliasingMethod::off);
    if (mode != "smaa" && mode != "smaa_t2x") return false;
    return renderer_.set_smaa_mode(mode == "smaa" ? SmaaMode::x1 : SmaaMode::t2x) &&
           renderer_.set_anti_aliasing(AntiAliasingMethod::smaa);
}

void VegetationStudioApplication::draw_view_menu() {
    if (!ImGui::BeginMenu("View")) return;
    if (ImGui::MenuItem("Frame plant", "F")) frame_camera_to_arena();
    ImGui::MenuItem("Viewport statistics", nullptr, &show_viewport_stats_);
    ImGui::BeginDisabled(!supports_studio<Renderer> || !studio_arena(arena_mode_));
    if (ImGui::MenuItem("Studio backdrop", nullptr, &studio_backdrop_)) {
        arena_scene_dirty_ = true;
        if (follow_bounds_) frame_camera_to_arena();
    }
    ImGui::EndDisabled();
    ImGui::PushItemWidth(164.F);
    ImGui::SeparatorText("Inspect geometry");
    int detail = hero_lod_ + 1;
    ImGui::BeginDisabled(arena_mode_ != VegArenaMode::hero_single);
    if (ImGui::Combo("Hero detail", &detail, "Automatic\0LOD 0\0LOD 1\0LOD 2\0LOD 3\0LOD 4\0LOD 5\0")) {
        hero_lod_ = detail - 1;
        if (hero_lod_ > 0) paint_brush_enabled_ = false;
        arena_scene_dirty_ = true;
    }
    ImGui::EndDisabled();
    bool wire = renderer_.wireframe();
    ImGui::BeginDisabled(!renderer_.wireframe_supported());
    if (ImGui::Checkbox("Wireframe", &wire)) static_cast<void>(renderer_.set_wireframe(wire));
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Checkbox(studio_backdrop_ && studio_arena(arena_mode_) ? "Grid" : "Ground plane", &show_ground_)) arena_scene_dirty_ = true;
    auto mesh = renderer_.mesh_shader_stats();
    ImGui::BeginDisabled(mesh.mode == MeshShaderMode::off);
    if (ImGui::Checkbox("Mesh shaders", &mesh.enabled)) {
        renderer_.set_mesh_shader_drawing(mesh.enabled);
        arena_scene_dirty_ = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("%u mesh draws", mesh.draw_commands);
    ImGui::SeparatorText("Lighting and edges");
    const auto aa = renderer_.anti_aliasing();
    int idx = aa.method != AntiAliasingMethod::smaa ? 0 : aa.smaa_mode == SmaaMode::x1 ? 1 : 2;
    if (ImGui::Combo("Anti-aliasing", &idx, "Off\0SMAA 1x\0SMAA T2x\0") &&
        !set_preview_aa(idx == 0 ? "off" : idx == 1 ? "smaa" : "smaa_t2x")) {
        set_status("Selected anti-aliasing mode unavailable.", EditorTone::warning);
    }
    sun_gi_dirty_ |= ImGui::SliderFloat("Sun", &sun_hour_, 5.F, 20.5F, "%.1fh", ImGuiSliderFlags_AlwaysClamp);
    sun_gi_dirty_ |= ImGui::SliderFloat("Sky", &sky_intensity_, 0.F, 8.F, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    sun_gi_dirty_ |= ImGui::Checkbox("Voxel GI", &voxel_gi_enabled_);
    ImGui::PopItemWidth();
    ImGui::Separator();
    ImGui::TextDisabled("LMB orbit    /    RMB look    /    Wheel dolly");
    ImGui::EndMenu();
}

bool VegetationStudioApplication::select_comparison_entry(unsigned index) {
    if (!is_comparison(arena_mode_) || comparison_.mode != arena_mode_ || index >= comparison_.entries.size() ||
        preview_dirty_ || graph_pending_ || brush_preview_worker_.pending() || !preview_error_.empty()) return false;
    const auto& entry = comparison_.entries[index];
    if (entry.path.empty()) return false;
    if (arena_mode_ == VegArenaMode::seasons) {
        if (!recipe_.graph && !graph_editor_.edit(recipe_,{{"action","convert"}})) return false;
        if (!graph_editor_.edit(recipe_,{{"action","output"},{"parameters",{
             {"season",season_names.at(std::to_underlying(entry.season))},{"snow",entry.snow}}}})) return false;
        static_cast<void>(graph_editor_.take_change());
    } else recipe_.seed = entry.seed;
    set_arena_mode(VegArenaMode::hero_single);
    frame_next_bake_ = true;
    queue_recipe_preview();
    return true;
}

void VegetationStudioApplication::draw_comparison_menu() {
    if (!ImGui::BeginMenu("Compare")) return;
    if (ImGui::MenuItem("Four seasons",nullptr,arena_mode_ == VegArenaMode::seasons))
        set_arena_mode(VegArenaMode::seasons);
    if (ImGui::MenuItem("Four seeds",nullptr,arena_mode_ == VegArenaMode::variants))
        set_arena_mode(VegArenaMode::variants);
    if (is_comparison(arena_mode_)) {
        ImGui::Separator();
        if (graph_pending_ || brush_preview_worker_.pending()) ImGui::TextDisabled("Growing comparison...");
        else if (!preview_error_.empty()) ImGui::TextWrapped("%s",preview_error_.c_str());
        else if (comparison_.mode == arena_mode_) {
            ImGui::TextDisabled("Use a variant in Hero");
            for (unsigned i = 0; i < comparison_.entries.size(); ++i) {
                const auto& entry = comparison_.entries[i];
                std::array<char,80> text{};
                const auto season = season_names.at(std::to_underlying(entry.season));
                std::snprintf(text.data(),text.size(),"%u   %.*s   /   seed %u   /   %u tris",i+1,
                              int(season.size()),season.data(),entry.seed,entry.triangles);
                if (ImGui::MenuItem(text.data(),nullptr,false,!entry.path.empty())) {
                    select_comparison_entry(i);
                    break;
                }
                if (!entry.error.empty()) ImGui::TextWrapped("%s",entry.error.c_str());
            }
        }
    }
    ImGui::EndMenu();
}

void VegetationStudioApplication::draw_top_bar() {
    bool open = false, save = false, export_requested = false, snap = false;
    if (ImGui::BeginMainMenuBar()) {
        if (ImGui::BeginMenu("File")) {
            open = ImGui::MenuItem("Open recipe...");
            save = ImGui::MenuItem("Save recipe as...");
            ImGui::Separator();
            export_requested = ImGui::MenuItem("Export to project");
            snap = ImGui::MenuItem("Save viewport PNG");
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo growth edit", "Ctrl+Z", false, graph_editor_.can_undo())) graph_editor_.edit(recipe_, {{"action","undo"}});
            if (ImGui::MenuItem("Redo growth edit", "Ctrl+Y", false, graph_editor_.can_redo())) graph_editor_.edit(recipe_, {{"action","redo"}});
            ImGui::EndMenu();
        }
        draw_view_menu();
        draw_comparison_menu();
        if (ImGui::BeginMenu("Window")) {
            if (ImGui::MenuItem("Growth Graph", nullptr, &graph_editor_.show_graph) && graph_editor_.show_graph)
                ImGui::SetWindowFocus("Growth Graph");
            if (ImGui::MenuItem("Reset layout")) {
                graph_editor_.show_graph = true;
                dock_layout_initialized_ = false;
            }
            ImGui::EndMenu();
        }
        ImGui::SameLine(0, 22);
        ImGui::TextDisabled("Seed  %u", recipe_.seed);
        ImGui::EndMainMenuBar();
    }

    const auto strip = [](const char* name, ImGuiDir direction) {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {7,3});
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_MenuBarBg));
        const bool visible = ImGui::BeginViewportSideBar(name, ImGui::GetMainViewport(), direction,
            std::max(26.F, ImGui::GetFrameHeight()) + 6.F, ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        return visible;
    };
    const bool studio = studio_backdrop_ && studio_arena(arena_mode_);
    if (strip("##PlantTools", ImGuiDir_Up)) {
        open |= ui_kit_.icon_button("OpenRecipe", EditorIcon::folder, "Open recipe");
        ImGui::SameLine(0, 2);
        save |= ui_kit_.icon_button("SaveRecipe", EditorIcon::save, "Save recipe as");
        ImGui::SameLine(0, 14);
        ImGui::SetNextItemWidth(186.0F);
        if (ImGui::BeginCombo("##PresetSelect", recipe_.display_name.c_str())) {
            for (const VegetationPresetInfo& preset : vegetation_presets()) {
                const bool selected = (preset.id == recipe_.asset_slug);
                std::array<char, 160U> item_buf{};
                std::snprintf(
                    item_buf.data(),
                    item_buf.size(),
                    "[%s] %s",
                    preset.category.c_str(),
                    preset.label.c_str());
                if (ImGui::Selectable(item_buf.data(), selected)) {
                    recipe_ = preset.recipe;
                    graph_editor_.reset();
                    queue_recipe_preview(true);
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine(0.0F, 6.0F);
        if (ui_kit_.action_button("SeedBtn", EditorIcon::refresh, "Seed", EditorButtonStyle::secondary)) {
            recipe_.seed = next_plant_seed(recipe_.seed);
            queue_recipe_preview();
        }

        ImGui::SameLine(0.0F, 6.0F);
        constexpr std::array<VegetationFoliageMode, 3U> kFoliageModes{
            VegetationFoliageMode::full,
            VegetationFoliageMode::sparse,
            VegetationFoliageMode::bare,
        };
        constexpr std::array<const char*, 3U> kFoliageLabels{"Full", "Sparse", "Bare"};
        for (std::size_t i = 0U; i < kFoliageModes.size(); ++i) {
            if (i > 0U) {
                ImGui::SameLine(0.0F, 3.0F);
            }
            const bool active = (recipe_.foliage_mode == kFoliageModes[i]);
            std::array<char, 24U> id_buf{};
            std::snprintf(id_buf.data(), id_buf.size(), "##Fol%zu", i);
            if (ui_kit_.action_button(
                    id_buf.data(),
                    EditorIcon::environment,
                    kFoliageLabels[i],
                    EditorButtonStyle::quiet,
                    true,
                    active)) {
                if (!active) {
                    recipe_.foliage_mode = kFoliageModes[i];
                    queue_recipe_preview();
                }
            }
        }

        ImGui::SameLine(0, 16);
        if (ui_kit_.action_button("FrameCam", EditorIcon::camera, "Frame", EditorButtonStyle::quiet))
            frame_camera_to_arena();
        ImGui::SameLine(0, 4);
        if (ui_kit_.action_button("Floor", EditorIcon::grid, studio ? "Grid" : "Ground",
                                  EditorButtonStyle::quiet, true, show_ground_)) {
            show_ground_ = !show_ground_;
            arena_scene_dirty_ = true;
        }
        ImGui::SameLine(0, 12);
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - 157.F));
        snap |= ui_kit_.action_button("SnapBtn", EditorIcon::eye, "PNG", EditorButtonStyle::quiet);
        ImGui::SameLine(0, 4);
        export_requested |= ui_kit_.action_button("ExportBtn", EditorIcon::save, "Export", EditorButtonStyle::primary);
    }
    ImGui::End();

    if (strip("##PlantArena", ImGuiDir_Down)) {
        constexpr std::array<VegArenaMode, 5U> kArenas{
            VegArenaMode::hero_single,
            VegArenaMode::lod_lineup,
            VegArenaMode::grove_100,
            VegArenaMode::forest_2500,
            VegArenaMode::meadow_10000,
        };
        constexpr std::array<const char*, 5U> kArenaShortLabels{
            "Hero",
            "LOD x6",
            "Grove 100",
            "Forest 2.5K",
            "Meadow 10K",
        };
        for (std::size_t i = 0U; i < kArenas.size(); ++i) {
            if (i > 0U) {
                ImGui::SameLine(0.0F, 3.0F);
            }
            const bool active = (arena_mode_ == kArenas[i]);
            std::array<char, 24U> id_buf{};
            std::snprintf(id_buf.data(), id_buf.size(), "##Ar%zu", i);
            if (ui_kit_.action_button(
                    id_buf.data(),
                    EditorIcon::cube,
                    kArenaShortLabels[i],
                    EditorButtonStyle::quiet,
                    true,
                    active)) {
                set_arena_mode(kArenas[i]);
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", arena_mode_label(kArenas[i]).data());
            }
        }

        const auto& asset = current_asset();
        ImGui::SameLine(0, 18);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%.2f m    %u tris", double(asset.bounds.extent.y) * 2., asset.report.triangles[0]);
        if (studio && show_ground_) {
            ImGui::SameLine(0, 14);
            ImGui::TextDisabled("Grid %g m", double(grid_step(asset.bounds)));
        }
        ImGui::SameLine(0, 16);
        const float left = ImGui::GetCursorPosX();
        const float right = std::max(left, ImGui::GetWindowWidth() - 152.F);
        if (right - left > 80.F && (!status_text_.empty() && (right - left > ImGui::CalcTextSize(status_text_.c_str()).x + 12.F ||
            status_tone_ == EditorTone::danger || status_tone_ == EditorTone::warning))) {
            ImGui::PushClipRect(ImGui::GetCursorScreenPos(),
                {ImGui::GetWindowPos().x + right - 8.F, ImGui::GetWindowPos().y + ImGui::GetWindowHeight()}, true);
            ImGui::TextColored(EditorUiKit::color(status_tone_), "%s", status_text_.c_str());
            if (ImGui::IsItemHovered() && !status_text_.empty()) ImGui::SetTooltip("%s", status_text_.c_str());
            ImGui::PopClipRect();
            ImGui::SameLine();
        }
        ImGui::SetCursorPosX(right);
        ImGui::TextColored(EditorUiKit::color(tone_for_budget_grade(asset.report.budget_grade)),
            "Grade %s", asset.report.budget_grade.c_str());
        ImGui::SameLine(0, 14);
        ImGui::Text("%.0f FPS", ui_metrics_.one_second_average_fps > 0.
            ? ui_metrics_.one_second_average_fps : ui_metrics_.instantaneous_fps);
    }
    ImGui::End();
#ifdef _WIN32
    if (open || save) {
        std::vector<wchar_t> path(32768);
        OPENFILENAMEW dialog{};
        dialog.lStructSize = sizeof(dialog);
        dialog.hwndOwner = static_cast<HWND>(SDL_GetPointerProperty(
            SDL_GetWindowProperties(window_.get()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
        dialog.lpstrFilter = L"Plant recipe (*.naneveg.json)\0*.naneveg.json\0";
        dialog.lpstrFile = path.data();
        dialog.nMaxFile = static_cast<DWORD>(path.size());
        dialog.Flags = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_DONTADDTORECENT;
        std::string error;
        if (open) {
            dialog.Flags |= OFN_FILEMUSTEXIST;
            if (GetOpenFileNameW(&dialog)) {
                VegetationRecipe loaded;
                if (open_vegetation_package(path.data(),loaded,error)) {
                    recipe_ = std::move(loaded);
                    graph_editor_.reset();
                    queue_recipe_preview(true);
                } else set_status(error,EditorTone::danger);
            }
        } else {
            const auto filename = path_from_utf8(recipe_.asset_slug + ".naneveg.json").wstring();
            std::ranges::copy(filename, path.begin());
            if (GetSaveFileNameW(&dialog)) {
                std::filesystem::path target(path.data());
                if (!target.native().ends_with(L".naneveg.json")) target += ".naneveg.json";
                std::error_code ec;
                const bool exists = std::filesystem::exists(target,ec);
                if (ec) set_status(ec.message(),EditorTone::danger);
                else if (!exists || MessageBoxW(dialog.hwndOwner, target.c_str(), L"Replace this recipe?",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                    if (save_vegetation_recipe(target,recipe_,error))
                        set_status("Saved " + path_to_utf8(target),EditorTone::success);
                    else set_status(error,EditorTone::danger);
                }
            }
        }
    }
#endif
    if (snap && renderer_.request_screenshot()) save_manual_screenshot_ = true;
    if (export_requested) {
        std::string export_err;
        if (target_project_dir_.empty()) {
            set_status("Select a target project before exporting.", EditorTone::warning);
        } else {
            const std::filesystem::path asset_root =
                resolve_project_assets_root(target_project_dir_);
            VegetationExportSummary summary{};
            if (export_current_recipe(
                    asset_root,
                    category_subdir_buf_.data(),
                    summary,
                    export_err)) {
                last_export_ = summary;
                select_project_directory(target_project_dir_);
                set_status(
                    "Exported cooked assets -> " + summary.lod0_relative_path,
                    EditorTone::success);
            } else {
                set_status("Export failed: " + export_err, EditorTone::danger);
            }
        }
    }
}

void VegetationStudioApplication::draw_left_panel() {
    if (!ImGui::Begin("Archetype & Growth")) { ImGui::End(); return; }
    ui_kit_.panel_header(
        EditorIcon::model,
        "Plant settings",
        "Dimensions, materials and level of detail.");

    bool changed = false;

    if (status_tone_ == EditorTone::warning || status_tone_ == EditorTone::danger) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorUiKit::color(status_tone_));
        ImGui::TextWrapped("%s", status_text_.c_str());
        ImGui::PopStyleColor();
    }
    ui_kit_.section_header(EditorIcon::folder, "Identity & Archetype");
    if (ImGui::InputText(
            "Slug",
            slug_buf_.data(),
            slug_buf_.size(),
            ImGuiInputTextFlags_EnterReturnsTrue)) {
        recipe_.asset_slug = sanitize_vegetation_slug(slug_buf_.data());
        changed = true;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        const std::string cleaned = sanitize_vegetation_slug(slug_buf_.data());
        if (cleaned != recipe_.asset_slug) {
            recipe_.asset_slug = cleaned;
            changed = true;
        }
    }
    if (ImGui::InputText(
            "Name",
            display_name_buf_.data(),
            display_name_buf_.size(),
            ImGuiInputTextFlags_EnterReturnsTrue) ||
        ImGui::IsItemDeactivatedAfterEdit()) {
        if (recipe_.display_name != display_name_buf_.data()) {
            recipe_.display_name = display_name_buf_.data();
            changed = true;
        }
    }

    constexpr std::array<VegetationArchetype, 6U> kArchetypes{
        VegetationArchetype::grass_patch_gpu,
        VegetationArchetype::grass_tuft,
        VegetationArchetype::bush,
        VegetationArchetype::broadleaf_tree,
        VegetationArchetype::conifer_tree,
        VegetationArchetype::palm_tree,
    };
    if (recipe_.graph) {
        ImGui::TextDisabled("%s  /  New plant to change type", to_token(recipe_.archetype).data());
    } else if (ImGui::BeginCombo("Archetype", to_token(recipe_.archetype).data())) {
        for (const VegetationArchetype a : kArchetypes) {
            const bool selected = (a == recipe_.archetype);
            if (ImGui::Selectable(to_token(a).data(), selected) && !selected) {
                recipe_.archetype = a;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }

    constexpr unsigned step = 1;
    changed |= ImGui::InputScalar("Seed", ImGuiDataType_U32, &recipe_.seed, &step);

    const bool gpu = recipe_.archetype == VegetationArchetype::grass_patch_gpu;
    ui_kit_.section_header(EditorIcon::terrain, gpu ? "Blade distribution" : "Trunk & Structure");
    const auto dimensions = current_asset().bounds.extent * 2.F;
    ImGui::TextDisabled("Bounds XYZ   %.2f x %.2f x %.2f m",dimensions.x,dimensions.y,dimensions.z);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Last generated model including wind margin. Nodes use the growth dimensions as reference values.");
    if (!gpu) {
        changed |= ImGui::SliderFloat("Height (m)", &recipe_.height_meters, 0.2F, 35.0F, "%.2f");
        changed |= ImGui::SliderFloat("Canopy Radius", &recipe_.canopy_radius_meters, 0.25F, 15.0F, "%.2f");
    } else {
        ImGui::TextWrapped("Blade dimensions come from the GPU grass shader. Use masks to select height, width and bend ranges.");
    }

    const auto has_node = [&](GrowthKind kind) {
        return recipe_.graph && std::ranges::find(recipe_.graph->nodes,kind,&GrowthNode::kind) != recipe_.graph->nodes.end();
    };
    const bool has_trunk = recipe_.graph ?
        (has_node(GrowthKind::stem) || has_node(GrowthKind::branches) || has_node(GrowthKind::roots)) :
        recipe_.archetype == VegetationArchetype::broadleaf_tree ||
        recipe_.archetype == VegetationArchetype::conifer_tree ||
        recipe_.archetype == VegetationArchetype::palm_tree ||
        recipe_.archetype == VegetationArchetype::bush;
    if (has_trunk) {
        changed |= ImGui::SliderFloat("Trunk Radius", &recipe_.trunk_radius_meters, 0.02F, 1.5F, "%.3f");
        changed |= ImGui::SliderFloat("Trunk Lean", &recipe_.trunk_lean, 0.0F, 1.0F, "%.2f");
        changed |= ImGui::SliderFloat("Trunk Curve", &recipe_.trunk_curve, 0.0F, 1.0F, "%.2f");
        if (has_node(GrowthKind::roots) || (!recipe_.graph && recipe_.archetype == VegetationArchetype::broadleaf_tree))
            changed |= ImGui::SliderFloat("Buttress reach", &recipe_.buttress_reach_meters, 0.0F, 6.0F, "%.2f m");
        changed |= ImGui::SliderFloat("Root Flare", &recipe_.trunk_flare, 0.0F, 1.0F, "%.2f");
        changed |= ImGui::SliderFloat("Bark Roughness", &recipe_.bark_roughness, 0.25F, 1.0F, "%.2f");
        changed |= ImGui::ColorEdit3("Bark Color", &recipe_.bark_color_srgb.x);

        constexpr std::array<const char*, 7U> kBarkStyleLabels{
            "Auto (Species)",
            "Birch Paper",
            "Fissured Oak",
            "Scaly Pine",
            "Fibrous Palm",
            "Smooth Shrub",
            "Strangler Fig",
        };
        const std::size_t bark_idx = std::min<std::size_t>(recipe_.bark_style, kBarkStyleLabels.size() - 1U);
        if (ImGui::BeginCombo("Bark Texture", kBarkStyleLabels[bark_idx])) {
            for (std::size_t i = 0U; i < kBarkStyleLabels.size(); ++i) {
                const bool selected = (bark_idx == i);
                if (ImGui::Selectable(kBarkStyleLabels[i], selected) && !selected) {
                    recipe_.bark_style = static_cast<std::uint32_t>(i);
                    changed = true;
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
    }

    const auto count = [&](const char* name, unsigned& value, int lo, int hi) {
        int input = int(value);
        if (ImGui::SliderInt(name, &input, lo, hi, "%d", ImGuiSliderFlags_AlwaysClamp)) {
            value = unsigned(input);
            changed = true;
        }
    };
    const auto linked = [&](CountSource source) {
        return recipe_.graph && std::ranges::any_of(recipe_.graph->nodes, [&](const GrowthNode& n) {
            return n.source == source;
        });
    };
    const bool legacy = !recipe_.graph;
    const bool tree = recipe_.archetype == VegetationArchetype::broadleaf_tree ||
                      recipe_.archetype == VegetationArchetype::bush;
    const bool conifer = recipe_.archetype == VegetationArchetype::conifer_tree;
    const bool palm = recipe_.archetype == VegetationArchetype::palm_tree;
    const bool fern = recipe_.archetype == VegetationArchetype::grass_tuft &&
        (recipe_.foliage_style == 8U || recipe_.foliage_style == 9U || recipe_.foliage_style == 11U);
    if (linked(CountSource::primary) || (legacy && tree))
        count("Primary Branches",recipe_.primary_branches,2,16);
    if (linked(CountSource::whorls) || (legacy && conifer))
        count("Conifer Whorls",recipe_.whorl_count,3,18);
    if (linked(CountSource::fronds) || (legacy && (palm || fern)))
        count("Frond count",recipe_.frond_count,5,44);
    if (gpu || linked(CountSource::clump) || (legacy && !tree && !conifer && !palm && !fern))
        count("Blade / Clump Count",recipe_.grass_blade_count,16,(legacy || gpu) ? 4096 : 128);
    if (legacy && tree) count("Branch Levels",recipe_.branch_levels,1,4);
    if (has_node(GrowthKind::branches) || (legacy && (tree || conifer))) {
        changed |= ImGui::SliderFloat("Fork asymmetry", &recipe_.fork_asymmetry, 0.0F, 1.0F, "%.2f");
        changed |= ImGui::SliderFloat("Branch Spread", &recipe_.branch_spread, 0.2F, 1.4F, "%.2f");
        changed |= ImGui::SliderFloat("Branch Droop", &recipe_.branch_droop, -0.3F, 1.F, "%.2f");
    }
    if (has_node(GrowthKind::ribbons) || has_node(GrowthKind::fronds) || (legacy && (palm || fern))) {
        changed |= ImGui::SliderFloat("Frond Arch", &recipe_.frond_arch, 0.05F, 1.2F, "%.2f");
        if (palm) changed |= ImGui::SliderFloat("Dry Skirt", &recipe_.dry_skirt_ratio, 0.0F, 0.65F, "%.2f");
    }

    if (recipe_.archetype == VegetationArchetype::grass_patch_gpu || recipe_.archetype == VegetationArchetype::grass_tuft) {
        ui_kit_.section_header(EditorIcon::terrain, "Grass coverage");
        auto& tile = recipe_.grass_tile;
        changed |= ImGui::Checkbox("Seamless grass tile", &tile.enabled);
        if (tile.enabled) {
            ImGui::PushItemWidth(std::max(70.0F, ImGui::GetContentRegionAvail().x -
                ImGui::CalcTextSize("Transition softness").x - ImGui::GetStyle().ItemInnerSpacing.x));
            changed |= ImGui::SliderFloat("Center density", &tile.center_density, 0.0F, 1.0F, "%.2f");
            changed |= ImGui::SliderFloat("Edge density", &tile.edge_density, 0.0F, 1.0F, "%.2f");
            changed |= ImGui::SliderFloat("Transition softness", &tile.transition_softness, 0.0F, 1.0F, "%.2f");
            changed |= ImGui::SliderFloat("Tile overlap", &tile.overlap, 0.0F, 0.45F, "%.2f");
            if (recipe_.archetype == VegetationArchetype::grass_tuft) {
                int tufts = static_cast<int>(tile.tufts_per_tile);
                if (ImGui::SliderInt("Tufts per tile", &tufts, 1, 64)) {
                    tile.tufts_per_tile = static_cast<std::uint32_t>(tufts);
                    changed = true;
                }
            }
            ImGui::PopItemWidth();
            ImGui::Text("Tile pitch  %.3f m", grass_tile_pitch(recipe_));
            if (ImGui::Button("Preview 10 x 10 tiles")) {
                set_arena_mode(VegArenaMode::grove_100);
            }
        }
        ui_kit_.section_header(EditorIcon::environment, "Wind waves");
        auto& wind = recipe_.grass_wind;
        changed |= ImGui::Checkbox("Wind waves", &wind.enabled);
        if (wind.enabled) {
            ImGui::PushItemWidth(std::max(70.0F, ImGui::GetContentRegionAvail().x - 112.F));
            changed |= ImGui::SliderFloat("Direction", &wind.direction_degrees, -180.F, 180.F, "%.0f deg");
            changed |= ImGui::SliderFloat("Wavelength", &wind.wavelength, 0.5F, 32.F, "%.1f m");
            changed |= ImGui::SliderFloat("Wave speed", &wind.speed, 0.F, 8.F, "%.2f m/s");
            changed |= ImGui::SliderFloat("Blade bend", &wind.bend, 0.F, 0.5F, "%.2f m");
            changed |= ImGui::SliderFloat("Wind sheen", &wind.sheen, 0.F, 1.F, "%.2f");
            ImGui::PopItemWidth();
        }
    }
    ui_kit_.section_header(EditorIcon::material, "Foliage & Seasonality");
    if (recipe_.archetype != VegetationArchetype::grass_patch_gpu) {
        constexpr std::array<const char*, 14U> kFoliageStyleLabels{
            "Auto (Species)",
            "Birch / Beech",
            "Oak / Maple",
            "Woodland Shrub",
            "Conifer Needle",
            "Palm Frond",
            "Tree Fern",
            "Elephant Ear",
            "Sword Fern",
            "Maidenhair",
            "Strangler Fig Spray",
            "Bird\'s Nest Fern",
            "Windward Coconut",
            "Lace Tree Fern",
        };
        const std::size_t fol_idx = std::min<std::size_t>(recipe_.foliage_style, kFoliageStyleLabels.size() - 1U);
        if (ImGui::BeginCombo("Foliage Texture", kFoliageStyleLabels[fol_idx])) {
            for (std::size_t i = 0U; i < kFoliageStyleLabels.size(); ++i) {
                const bool selected = (fol_idx == i);
                if (ImGui::Selectable(kFoliageStyleLabels[i], selected) && !selected) {
                    recipe_.foliage_style = static_cast<std::uint32_t>(i);
                    changed = true;
                }
                if (selected) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        if (recipe_.graph && (recipe_.archetype == VegetationArchetype::broadleaf_tree ||
            recipe_.archetype == VegetationArchetype::conifer_tree || recipe_.archetype == VegetationArchetype::bush)
            && ImGui::IsItemHovered())
            ImGui::SetTooltip("Auto uses the graph. A photo replaces generated sprays, keeping individual leaves, flowers and fruit.");
    }
    if (!gpu || recipe_.graph)
        changed |= ImGui::SliderFloat("Foliage Density", &recipe_.foliage_density, 0.2F, gpu ? 1.F : 2.F, "%.2f");
    if (!gpu) {
        changed |= ImGui::SliderFloat("Cluster Scale", &recipe_.cluster_scale, 0.40F, 2.0F, "%.2f");
        changed |= ImGui::SliderFloat("Alpha Cutoff", &recipe_.alpha_cutoff, 0.10F, 0.90F, "%.2f");
    }
    changed |= ImGui::SliderFloat("Foliage Gloss", &recipe_.foliage_gloss, 0.0F, 1.0F, "%.2f");
    changed |= ImGui::ColorEdit3("Leaf Base", &recipe_.leaf_base_srgb.x);
    changed |= ImGui::ColorEdit3("Leaf Tip", &recipe_.leaf_tip_srgb.x);
    changed |= ImGui::ColorEdit3("Leaf Autumn", &recipe_.leaf_autumn_srgb.x);
    changed |= ImGui::ColorEdit3("Leaf Dry", &recipe_.leaf_dry_srgb.x);
    changed |= ImGui::SliderFloat("Autumn Mix", &recipe_.autumn_amount, 0.0F, 1.0F, "%.2f");
    changed |= ImGui::SliderFloat("Dryness Mix", &recipe_.dryness_amount, 0.0F, 1.0F, "%.2f");
    changed |= ImGui::SliderFloat("Color Variation", &recipe_.color_variation, 0.0F, 1.0F, "%.2f");
    if (!gpu) changed |= ImGui::SliderFloat("Crown AO", &recipe_.crown_ao, 0.0F, 1.0F, "%.2f");
    changed |= ImGui::SliderFloat("Subsurface SSS", &recipe_.subsurface_strength, 0.0F, 1.0F, "%.2f");

    constexpr std::array<std::uint32_t, 4U> kAtlasResOptions{256U, 512U, 1024U, 2048U};
    const std::string atlas_label = std::to_string(recipe_.atlas_resolution) + " px";
    if (!gpu && ImGui::BeginCombo("Atlas Res", atlas_label.c_str())) {
        for (const std::uint32_t res_opt : kAtlasResOptions) {
            const bool selected = (recipe_.atlas_resolution == res_opt);
            const std::string opt_str = std::to_string(res_opt) + " px";
            if (ImGui::Selectable(opt_str.c_str(), selected) && !selected) {
                recipe_.atlas_resolution = res_opt;
                changed = true;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    constexpr std::array<std::uint32_t, 4U> kBarkResOptions{128U, 256U, 512U, 1024U};
    const std::string bark_res_label = std::to_string(recipe_.bark_resolution) + " px";
    if (!gpu && ImGui::BeginCombo("Bark Res", bark_res_label.c_str())) {
        for (const std::uint32_t res_opt : kBarkResOptions) {
            const bool selected = (recipe_.bark_resolution == res_opt);
            const std::string opt_str = std::to_string(res_opt) + " px";
            if (ImGui::Selectable(opt_str.c_str(), selected) && !selected) {
                recipe_.bark_resolution = res_opt;
                changed = true;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ui_kit_.section_header(EditorIcon::renderer, "Cooked LOD & Collision");
    constexpr std::array<VegetationCollisionKind, 3U> kCollisions{
        VegetationCollisionKind::none,
        VegetationCollisionKind::trunk_cylinder,
        VegetationCollisionKind::bounds_box,
    };
    if (ImGui::BeginCombo("Collision", to_token(recipe_.collision_kind).data())) {
        for (const VegetationCollisionKind ck : kCollisions) {
            const bool selected = (ck == recipe_.collision_kind);
            if (ImGui::Selectable(to_token(ck).data(), selected) && !selected) {
                recipe_.collision_kind = ck;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    changed |= ImGui::SliderFloat("LOD1 Keep", &recipe_.lod_keep_ratios[0U], 0.15F, 0.90F, "%.2f");
    changed |= ImGui::SliderFloat("LOD2 Keep", &recipe_.lod_keep_ratios[1U], 0.08F, 0.70F, "%.2f");
    changed |= ImGui::SliderFloat("LOD3 Keep", &recipe_.lod_keep_ratios[2U], 0.04F, 0.50F, "%.2f");
    if (ImGui::TreeNode("Geometric error")) {
        ImGui::TextWrapped("Smaller errors switch to lighter meshes sooner. LOD4 and LOD5 follow LOD3.");
        changed |= ImGui::SliderFloat("LOD1", &recipe_.lod_geometric_errors[0], .005F, 2.F, "%.3f m", ImGuiSliderFlags_Logarithmic);
        changed |= ImGui::SliderFloat("LOD2", &recipe_.lod_geometric_errors[1], .02F, 5.F, "%.3f m", ImGuiSliderFlags_Logarithmic);
        changed |= ImGui::SliderFloat("LOD3", &recipe_.lod_geometric_errors[2], .05F, 12.F, "%.3f m", ImGuiSliderFlags_Logarithmic);
        ImGui::TreePop();
    }

    if (changed) queue_recipe_preview();
    ImGui::End();
}

void VegetationStudioApplication::draw_viewport_panel() {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0F, 0.0F));
    if (focus_default_tabs_) ImGui::SetNextWindowFocus();
    const bool visible = ImGui::Begin("Live 3D Viewport", nullptr,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!visible) { ImGui::End(); return; }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const std::uint32_t vp_w = static_cast<std::uint32_t>(std::max(64.F, avail.x));
    const std::uint32_t vp_h = static_cast<std::uint32_t>(std::max(64.F, avail.y));
    const RenderExtent current_ext = renderer_.editor_viewport_extent();
    // Restart the debounce only on a new requested size. Resetting it on
    // every frame could leave the initial undocked 120 x 64 image stretched.
    if (vp_w == current_ext.width && vp_h == current_ext.height) {
        viewport_resize_pending_ = false;
    } else if (!viewport_resize_pending_ || vp_w != desired_viewport_width_ || vp_h != desired_viewport_height_) {
        desired_viewport_width_ = vp_w;
        desired_viewport_height_ = vp_h;
        last_viewport_resize_time_ = std::chrono::steady_clock::now();
        viewport_resize_pending_ = true;
    }

    const bool vp_hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    const bool vp_focused = ImGui::IsWindowFocused();

    const ImVec2 img_min = ImGui::GetCursorScreenPos();
    const ImVec2 img_max(img_min.x + static_cast<float>(vp_w), img_min.y + static_cast<float>(vp_h));

    if (viewport_texture_ != 0) {
        ImGui::Image(
            viewport_texture_,
            ImVec2(static_cast<float>(vp_w), static_cast<float>(vp_h)),
            ImVec2(0.0F, 0.0F),
            ImVec2(1.0F, 1.0F));
    } else {
        ImGui::Dummy(ImVec2(static_cast<float>(vp_w), static_cast<float>(vp_h)));
    }

    const float frame_dt = ImGui::GetIO().DeltaTime;
    update_camera_controls(frame_dt, vp_hovered, vp_focused);
    const bool image_hovered = vp_hovered && viewport_texture_ != 0 &&
        ImGui::IsMouseHoveringRect(img_min, img_max);
    const bool edit_surface = arena_mode_ == VegArenaMode::hero_single && (paint_brush_enabled_ || hero_lod_ >= 0);
    const bool use_distance_lod = arena_mode_ != VegArenaMode::lod_lineup && !is_comparison(arena_mode_) && !edit_surface;
    auto visibility = renderer_.visibility_settings();
    if (visibility.lod != use_distance_lod) {
        visibility.lod = use_distance_lod;
        renderer_.set_visibility_settings(visibility);
    }
    handle_viewport_painting(img_min, img_max, image_hovered);
    if (arena_mode_ == VegArenaMode::hero_single) {
        ImDrawList* const draw = ImGui::GetWindowDrawList();
        brush_preview_.draw_pending([&](const VegetationSurfaceHit& hit) {
            const auto point = hit.position_at(displayed_wind_seconds_);
            if (const auto screen = project_world_to_screen(displayed_camera_, displayed_fov_, point, img_min, img_max, displayed_aspect_))
                draw->AddCircleFilled(*screen, 2.5F, IM_COL32(255, 200, 70, 210));
        });
    }

#ifdef NANE_UI_KIT_DESKTOP
    if (vp_w > 300 && vp_h > 180) {
        const auto r = camera_.right(), u = camera_.up();
        ui_kit_.orientation_marker({img_max.x - 57.F, img_min.y + 56.F},
            {{{r.x,-u.x}, {r.y,-u.y}, {r.z,-u.z}}});
    }
#endif
    if (show_viewport_stats_ || paint_brush_enabled_) {
        std::array<char, 160U> hud_buf{};
        std::snprintf(
            hud_buf.data(),
            hud_buf.size(),
            "%s | %s | %s",
            recipe_.display_name.c_str(),
            arena_mode_label(arena_mode_).data(),
            paint_brush_enabled_ ? "BRUSH ON (LMB, Esc)" : "LMB orbit, RMB fly, F frame");
        ui_kit_.viewport_badge(
            ImVec2(img_min.x + 12.0F, img_min.y + 10.0F),
            hud_buf.data(),
            paint_brush_enabled_ ? EditorTone::warning : EditorTone::info);

        const double vp_fps = ui_metrics_.one_second_average_fps > 0.0
            ? ui_metrics_.one_second_average_fps
            : ui_metrics_.instantaneous_fps;
        const double cpu_ms = ui_metrics_.latest.cpu_frame_ms >= 0.0
            ? ui_metrics_.latest.cpu_frame_ms
            : 0.0;
        const double gpu_ms = ui_metrics_.latest.gpu_frame_ms;
        const char* const present_name =
            renderer_.present_mode_name();
        std::array<char, 160U> perf_hud{};
        if (gpu_ms >= 0.0) {
            std::snprintf(
                perf_hud.data(),
                perf_hud.size(),
                "%.0f FPS (1%% %.0f) | CPU %.2f ms | GPU %.2f ms | %s",
                vp_fps,
                ui_metrics_.one_percent_low_fps,
                cpu_ms,
                gpu_ms,
                present_name);
        } else {
            std::snprintf(
                perf_hud.data(),
                perf_hud.size(),
                "%.0f FPS (1%% %.0f) | CPU %.2f ms | GPU -- | %s",
                vp_fps,
                ui_metrics_.one_percent_low_fps,
                cpu_ms,
                present_name);
        }
        const float left_w = ImGui::CalcTextSize(hud_buf.data()).x + 29.0F;
        const float right_w = ImGui::CalcTextSize(perf_hud.data()).x + 29.0F;
        const float right_x = img_max.x - right_w - 12.0F;
        const ImVec2 perf_pos = (right_x >= img_min.x + 12.0F + left_w + 10.0F)
            ? ImVec2(right_x, img_min.y + 10.0F)
            : ImVec2(img_min.x + 12.0F, img_min.y + 38.0F);
        const EditorTone perf_tone = (ui_metrics_.timed_frames == 0U)
            ? EditorTone::neutral
            : ((vp_fps >= 60.0) ? EditorTone::success : EditorTone::warning);
        ui_kit_.viewport_badge(perf_pos, perf_hud.data(), perf_tone);
    }

    if (is_comparison(arena_mode_) && comparison_.mode == arena_mode_) {
        const auto& b = comparison_.bounds;
        const float y = b.center.y + b.extent.y*1.10F;
        for (unsigned i = 0; i < comparison_.entries.size(); ++i) {
            const auto& entry = comparison_.entries[i];
            const auto p = project_world_to_screen(camera_,renderer_.vertical_fov_degrees(),
                {entry.x+entry.bounds.center.x,y,0},img_min,img_max,displayed_aspect_);
            if (!p) continue;
            std::array<char,64> text{};
            if (arena_mode_ == VegArenaMode::seasons) {
                const auto season = season_names.at(std::to_underlying(entry.season));
                std::snprintf(text.data(),text.size(),"%.*s%s",int(season.size()),season.data(),
                              entry.path.empty() ? " / empty" : "");
            } else {
                std::snprintf(text.data(),text.size(),"#%u / %u%s",i+1,entry.seed,entry.path.empty() ? " / empty" : "");
            }
            const float width = ImGui::CalcTextSize(text.data()).x+14.F;
            ui_kit_.viewport_badge({p->x-width*.5F,p->y-18.F},text.data(),
                entry.path.empty() ? EditorTone::warning : EditorTone::neutral);
        }
    } else if (arena_mode_ == VegArenaMode::lod_lineup) {
        const Bounds& b = current_asset().bounds;
        const float w = std::max({b.extent.x * 2.0F, b.extent.z * 2.0F, 1.0F});
        const float step = std::max(arena_spacing_, w * 1.15F + 0.8F);
        const float top_y = b.center.y + b.extent.y + 0.35F;
        for (std::uint32_t i = 0U; i < model_lod_count; ++i) {
            const float x = (static_cast<float>(i) - 0.5F * static_cast<float>(model_lod_count - 1U)) * step;
            if (const auto sp = project_world_to_screen(
                    camera_,
                    renderer_.vertical_fov_degrees(),
                    glm::vec3(x, top_y, 0.0F),
                    img_min,
                    img_max, displayed_aspect_)) {
                std::array<char, 48U> lod_buf{};
                std::snprintf(
                    lod_buf.data(),
                    lod_buf.size(),
                    vp_w < 850U ? "LOD%u  %u" : "LOD%u  %u tris",
                    i,
                    current_asset().report.triangles[i]);
                ui_kit_.viewport_badge(
                    ImVec2(sp->x - (ImGui::CalcTextSize(lod_buf.data()).x + 14.F) * .5F, sp->y - 18.F),
                    lod_buf.data(),
                    i == 0U ? EditorTone::success : EditorTone::neutral);
            }
        }
    }

    ImGui::End();
}

void VegetationStudioApplication::draw_right_panel() {
    if (!ImGui::Begin("Inspector")) { ImGui::End(); return; }
    const auto tab = [](const char* label, bool selected) {
        return ImGui::Selectable(label, selected, ImGuiSelectableFlags_None,
            {ImGui::CalcTextSize(label).x + 14.F, ImGui::GetFrameHeight()});
    };
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, {.5F, .5F});
    if (tab("Node", graph_editor_.show_inspector)) {
        graph_editor_.show_inspector = true;
        if (paint_brush_enabled_) arena_scene_dirty_ = true;
        paint_brush_enabled_ = false;
    }
    ImGui::SameLine();
    if (tab("Paint & Export", !graph_editor_.show_inspector)) graph_editor_.show_inspector = false;
    ImGui::PopStyleVar();
    if (graph_editor_.show_inspector) {
        if (graph_pending_ || brush_preview_worker_.pending()) {
            ImGui::SameLine();
            ImGui::TextDisabled("Building...");
        }
        if (!preview_error_.empty()) ImGui::TextWrapped("%s",preview_error_.c_str());
        if (!graph_editor_.error().empty()) ImGui::TextWrapped("%s",graph_editor_.error().c_str());
        graph_editor_.draw_inspector(recipe_, current_asset().report,
            !preview_dirty_ && !graph_pending_ && !brush_preview_.dirty() && !brush_preview_worker_.pending() &&
            preview_error_.empty());
        ImGui::End();
        return;
    }
    ui_kit_.panel_header(
        EditorIcon::material,
        "Foliage Paint & Bridge",
        "Interactive 3D crown painting, procedural textures & cooked export.");

    ui_kit_.section_header(EditorIcon::cube, "3D Crown Foliage Brush");
    const bool brush_hero_only = (arena_mode_ == VegArenaMode::hero_single);
    if (!brush_hero_only) {
        ui_kit_.status_text("Switch arena to Hero x1 to paint directly in 3D.", EditorTone::warning);
    }
    if (ui_kit_.action_button(
            "ToggleBrushBtn",
            EditorIcon::cube,
            paint_brush_enabled_ ? "Brush Armed (LMB)" : "Enable 3D Crown Brush",
            paint_brush_enabled_ ? EditorButtonStyle::primary : EditorButtonStyle::secondary,
            brush_hero_only,
            paint_brush_enabled_)) {
        paint_brush_enabled_ = !paint_brush_enabled_;
        arena_scene_dirty_ = true;
        if (paint_brush_enabled_ && hero_lod_ > 0) {
            hero_lod_ = 0;
            arena_scene_dirty_ = true;
        }
    }

    constexpr std::array<VegetationPaintMode, 4U> kPaintModes{
        VegetationPaintMode::tint,
        VegetationPaintMode::autumn,
        VegetationPaintMode::dry,
        VegetationPaintMode::prune_bare,
    };
    if (ImGui::BeginCombo("Brush Mode", to_token(brush_mode_).data())) {
        for (const VegetationPaintMode pm : kPaintModes) {
            const bool selected = (pm == brush_mode_);
            if (ImGui::Selectable(to_token(pm).data(), selected)) {
                brush_mode_ = pm;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SliderFloat("Brush Radius (m)", &brush_radius_, 0.10F, 5.0F, "%.2f");
    ImGui::SliderFloat("Brush Strength", &brush_strength_, 0.10F, 1.0F, "%.2f");
    ImGui::SliderFloat("Brush Falloff", &brush_falloff_, 0.0F, 1.0F, "%.2f");
    if (brush_mode_ == VegetationPaintMode::tint) {
        ImGui::ColorEdit3("Brush Tint", &brush_color_srgb_.x);
    }

    std::array<char, 48U> stroke_buf{};
    std::snprintf(
        stroke_buf.data(),
        stroke_buf.size(),
        "Strokes: %zu / %zu",
        recipe_.paint_strokes.size(),
        maximum_vegetation_paint_strokes);
    ImGui::TextDisabled("%s", stroke_buf.data());
    if (draw_studio_brush_controls(paint_history_, recipe_.paint_strokes, "Clear Paint")) {
        has_last_stroke_center_ = false;
        preview_dirty_ = true;
    }

    ui_kit_.section_header(EditorIcon::eye, "Procedural Atlases");
    if (foliage_preview_.valid()) {
        const char* foliage_kind =
            (recipe_.archetype == VegetationArchetype::palm_tree)
                ? "Palm Atlas 1x8"
                : ((recipe_.archetype == VegetationArchetype::grass_patch_gpu)
                    ? "Grass Blade PBR"
                    : "Sprig Atlas 4x4");
        const std::uint32_t tex_w = current_asset().has_grass_textures
            ? current_asset().grass_albedo.width
            : current_asset().foliage_atlas.width;
        const std::uint32_t tex_h = current_asset().has_grass_textures
            ? current_asset().grass_albedo.height
            : current_asset().foliage_atlas.height;
        ImGui::BeginGroup();
        ImGui::TextDisabled("%s (%ux%u)", foliage_kind, tex_w, tex_h);
        ImGui::Image(foliage_preview_.imgui_id(), ImVec2(112.0F, 112.0F));
        ImGui::EndGroup();
        ImGui::SameLine(0.0F, 12.0F);
    }
    if (bark_preview_.valid()) {
        ImGui::BeginGroup();
        ImGui::TextDisabled(
            "Bark Albedo (%ux%u)",
            current_asset().bark_albedo.width,
            current_asset().bark_albedo.height);
        ImGui::Image(bark_preview_.imgui_id(), ImVec2(112.0F, 112.0F));
        ImGui::EndGroup();
    }
    if (!foliage_preview_.valid() && !bark_preview_.valid()) {
        ImGui::TextDisabled("Bare / single-shader preset has no texture preview.");
    }

    ui_kit_.section_header(EditorIcon::folder, "Engine Project Bridge");
    if (!registered_projects_.empty()) {
        const std::string_view full_proj_sv(target_project_buf_.data());
        std::string_view trimmed_proj = full_proj_sv;
        while (!trimmed_proj.empty() &&
               (trimmed_proj.back() == '/' || trimmed_proj.back() == '\\')) {
            trimmed_proj.remove_suffix(1U);
        }
        const std::size_t sep = trimmed_proj.find_last_of("/\\");
        const std::string_view leaf_sv =
            sep == std::string_view::npos ? trimmed_proj : trimmed_proj.substr(sep + 1U);
        std::array<char, 128U> proj_label_buf{};
        if (leaf_sv.empty()) {
            copy_to_buffer(proj_label_buf, "Select Registered Project...");
        } else {
            copy_to_buffer(proj_label_buf, leaf_sv);
        }
        if (ImGui::BeginCombo("Project", proj_label_buf.data())) {
            for (const ProjectRegistryEntry& entry : registered_projects_) {
                const bool sel = (entry.project_directory == target_project_dir_);
                std::array<char, 160U> pbuf{};
                std::snprintf(
                    pbuf.data(),
                    pbuf.size(),
                    "%s (%s)",
                    entry.name.c_str(),
                    entry.template_id.c_str());
                if (ImGui::Selectable(pbuf.data(), sel)) {
                    select_project_directory(entry.project_directory);
                }
            }
            ImGui::EndCombo();
        }
    }

    if (ImGui::InputText(
            "Target Root",
            target_project_buf_.data(),
            target_project_buf_.size(),
            ImGuiInputTextFlags_EnterReturnsTrue) ||
        ImGui::IsItemDeactivatedAfterEdit()) {
        select_project_directory(path_from_utf8(target_project_buf_.data()));
    }
    ImGui::InputText(
        "Category Subdir",
        category_subdir_buf_.data(),
        category_subdir_buf_.size());

    if (ui_kit_.action_button("ScanProjBtn", EditorIcon::refresh, "Rescan Project", EditorButtonStyle::secondary)) {
        reload_projects_and_scan();
    }
    ImGui::SameLine(0.0F, 6.0F);
    if (ui_kit_.action_button("ExportBridgeBtn", EditorIcon::import_asset, "Cook & Export", EditorButtonStyle::primary)) {
        std::string export_err;
        if (target_project_dir_.empty()) {
            set_status("Target project directory is empty.", EditorTone::warning);
        } else {
            VegetationExportSummary summary{};
            if (export_current_recipe(
                    resolve_project_assets_root(target_project_dir_),
                    category_subdir_buf_.data(),
                    summary,
                    export_err)) {
                last_export_ = summary;
                select_project_directory(target_project_dir_);
                set_status(
                    "Exported package -> " + summary.lod0_relative_path,
                    EditorTone::success);
            } else {
                set_status("Export failed: " + export_err, EditorTone::danger);
            }
        }
    }

    if (!project_vegetation_.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled("Project Vegetation Packages (%zu)", project_vegetation_.size());
        if (ImGui::BeginChild("ProjectVegList", ImVec2(0.0F, 130.0F), ImGuiChildFlags_Borders)) {
            for (std::size_t i = 0U; i < project_vegetation_.size(); ++i) {
                const ProjectVegetationEntry& e = project_vegetation_[i];
                const bool active = (e.asset_slug == recipe_.asset_slug);
                const EditorAssetRowResult row = ui_kit_.asset_row(
                    e.recipe_relative_path.c_str(),
                    EditorIcon::model,
                    e.display_name.c_str(),
                    to_token(e.archetype).data(),
                    active);
                if (row.activated || row.double_clicked) {
                    VegetationRecipe loaded{};
                    std::string load_err;
                    if (open_vegetation_package(e.recipe_absolute_path, loaded, load_err)) {
                        recipe_ = sanitize_vegetation_recipe(std::move(loaded));
                        graph_editor_.reset();
                        queue_recipe_preview(true);
                    } else {
                        set_status("Load failed: " + load_err, EditorTone::danger);
                    }
                }
            }
        }
        ImGui::EndChild();
    }

    ImGui::End();
}

void VegetationStudioApplication::draw_bottom_panel() {
    if (graph_editor_.show_graph) {
        if (focus_default_tabs_) ImGui::SetNextWindowFocus();
        if (ImGui::Begin("Growth Graph", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
            if (graph_editor_.show_inspector && !ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyCtrl) {
                const bool z = ImGui::IsKeyPressed(ImGuiKey_Z);
                if (z || ImGui::IsKeyPressed(ImGuiKey_Y))
                    graph_editor_.edit(recipe_,{{"action", z && !ImGui::GetIO().KeyShift ? "undo" : "redo"}});
            }
            graph_editor_.draw_canvas(recipe_);
        }
        ImGui::End();
    }
    if (!ImGui::Begin("LOD & Perf")) { ImGui::End(); return; }
    const VegetationOptimizationReport& rep = current_asset().report;

    if (ImGui::BeginTable("VegMainPerfSplit", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("LODTableCol", ImGuiTableColumnFlags_WidthStretch, 0.52F);
        ImGui::TableSetupColumn("TelemetryCol", ImGuiTableColumnFlags_WidthStretch, 0.48F);
        ImGui::TableNextRow();

        ImGui::TableSetColumnIndex(0);
        if (ImGui::BeginTable(
                "LodBreakdownTable",
                7,
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableSetupColumn("LOD");
            ImGui::TableSetupColumn("Vertices");
            ImGui::TableSetupColumn("Triangles");
            ImGui::TableSetupColumn("Parts");
            ImGui::TableSetupColumn("Error");
            ImGui::TableSetupColumn("Meshlets");
            ImGui::TableSetupColumn("Fill");
            ImGui::TableHeadersRow();
            for (std::size_t i = 0U; i < model_lod_count; ++i) {
                ImGui::TableNextRow();
                std::array<char, 24U> buf{};
                ImGui::TableSetColumnIndex(0);
                std::snprintf(buf.data(), buf.size(), "LOD%zu", i);
                ImGui::TextUnformatted(buf.data());

                ImGui::TableSetColumnIndex(1);
                std::snprintf(buf.data(), buf.size(), "%u", rep.vertices[i]);
                ImGui::TextUnformatted(buf.data());

                ImGui::TableSetColumnIndex(2);
                std::snprintf(buf.data(), buf.size(), "%u", rep.triangles[i]);
                ImGui::TextUnformatted(buf.data());

                ImGui::TableSetColumnIndex(3);
                std::snprintf(buf.data(), buf.size(), "%u", rep.submeshes[i]);
                ImGui::TextUnformatted(buf.data());

                ImGui::TableSetColumnIndex(4);
                std::snprintf(buf.data(), buf.size(), "%.3f", rep.geometric_errors[i]);
                ImGui::TextUnformatted(buf.data());
                ImGui::TableSetColumnIndex(5);
                ImGui::Text("%u",rep.meshlets[i]);
                ImGui::TableSetColumnIndex(6);
                if (rep.meshlets[i]) ImGui::Text("%.1f%%",100.0 * rep.meshlet_vertices[i] / (64.0 * rep.meshlets[i]));
                else ImGui::TextDisabled("--");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%u vertex slots used / %u available. %u unique vertices.",
                        rep.meshlet_vertices[i], 64U*rep.meshlets[i], rep.vertices[i]);
            }
            ImGui::EndTable();
        }
        if (rep.uses_gpu_grass) ImGui::Text("Blades   %u / %u / %u / %u / %u / %u",
            rep.blade_counts[0],rep.blade_counts[1],rep.blade_counts[2],rep.blade_counts[3],rep.blade_counts[4],rep.blade_counts[5]);
        else ImGui::Text("Wood  %u tris    Foliage  %u tris    %s",rep.wood_triangles[0],rep.leaf_triangles[0],
            rep.projected_canopy ? "LOD4-5 projected from LOD0" : "Geometric LODs");
        std::array<char, 192U> budget_buf{};
        std::snprintf(
            budget_buf.data(),
            budget_buf.size(),
            "Packed: %.1f KB (float %.1f KB) | Tex: %.1f MB | Overdraw: %.2fx",
            static_cast<double>(rep.packed_vertex_bytes_total) / 1024.0,
            static_cast<double>(rep.float_vertex_bytes_total) / 1024.0,
            static_cast<double>(rep.texture_rgba_bytes_total) / (1024.0 * 1024.0),
            rep.estimated_overdraw_factor);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorUiKit::muted_text_color());
        ImGui::TextWrapped("%s", budget_buf.data());
        ImGui::PopStyleColor();
        if (!rep.budget_notes.empty()) {
            ImGui::TextWrapped("%s", rep.budget_notes.c_str());
        }

        ImGui::TableSetColumnIndex(1);
        const VisibilityStatistics& vis = renderer_.visibility_statistics();
        const double card_fps = ui_metrics_.one_second_average_fps > 0.0
            ? ui_metrics_.one_second_average_fps
            : ui_metrics_.instantaneous_fps;
        const double cpu_ms = ui_metrics_.latest.cpu_frame_ms >= 0.0
            ? ui_metrics_.latest.cpu_frame_ms
            : 0.0;
        const std::uint64_t scene_tris = vis.triangles > 0U
            ? vis.triangles
            : static_cast<std::uint64_t>(vis.visible) * rep.triangles[0U];

        std::array<char, 64U> m_fps{};
        std::array<char, 64U> m_frame{};
        std::array<char, 64U> m_vis{};
        std::array<char, 64U> m_mem{};
        std::snprintf(
            m_fps.data(),
            m_fps.size(),
            "%.0f FPS (1%% %.0f)",
            card_fps,
            ui_metrics_.one_percent_low_fps);
        if (ui_metrics_.latest.gpu_frame_ms >= 0.0) {
            std::snprintf(
                m_frame.data(),
                m_frame.size(),
                "%.2f / %.2f ms",
                cpu_ms,
                ui_metrics_.latest.gpu_frame_ms);
        } else {
            std::snprintf(
                m_frame.data(),
                m_frame.size(),
                "%.2f / -- ms",
                cpu_ms);
        }
        if (scene_tris >= 1'000'000ULL) {
            std::snprintf(
                m_vis.data(),
                m_vis.size(),
                "%u vis | %.2fM tris",
                vis.visible,
                static_cast<double>(scene_tris) / 1'000'000.0);
        } else if (scene_tris >= 10'000ULL) {
            std::snprintf(
                m_vis.data(),
                m_vis.size(),
                "%u vis | %.1fK tris",
                vis.visible,
                static_cast<double>(scene_tris) / 1'000.0);
        } else {
            std::snprintf(
                m_vis.data(),
                m_vis.size(),
                "%u vis | %llu tris",
                vis.visible,
                static_cast<unsigned long long>(scene_tris));
        }
        std::snprintf(
            m_mem.data(),
            m_mem.size(),
            "%.1f / %.1f MB",
            static_cast<double>(renderer_.editor_model_gpu_bytes()) / (1024.0 * 1024.0),
            static_cast<double>(renderer_.editor_texture_gpu_bytes()) / (1024.0 * 1024.0));

        if (ImGui::BeginTable("VegTelemetryGrid", 2, ImGuiTableFlags_SizingStretchSame)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ui_kit_.metric_card(
                "M1",
                "Frame Rate",
                m_fps.data(),
                card_fps >= 60.0 ? EditorTone::success : EditorTone::warning);
            ImGui::TableSetColumnIndex(1);
            ui_kit_.metric_card("M2", "CPU / GPU Frame", m_frame.data(), EditorTone::info);

            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ui_kit_.metric_card("M3", "Visible / Scene Tris", m_vis.data(), EditorTone::neutral);
            ImGui::TableSetColumnIndex(1);
            ui_kit_.metric_card("M4", "VRAM Model / Tex", m_mem.data(), EditorTone::purple);
            ImGui::EndTable();
        }

        ImGui::Spacing();
        ImGui::SetNextItemWidth(96.0F);
        if (ImGui::SliderFloat("Sun", &sun_hour_, 5.0F, 20.5F, "%.1fh")) {
            sun_gi_dirty_ = true;
        }
        ImGui::SameLine(0.0F, 10.0F);
        if (ImGui::Checkbox("Voxel GI", &voxel_gi_enabled_)) {
            sun_gi_dirty_ = true;
        }
        auto mesh = renderer_.mesh_shader_stats();
        ImGui::SameLine(0.0F, 10.0F);
        ImGui::BeginDisabled(mesh.mode == MeshShaderMode::off);
        if (ImGui::Checkbox("Mesh shaders", &mesh.enabled)) {
            renderer_.set_mesh_shader_drawing(mesh.enabled);
            arena_scene_dirty_ = true;
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(mesh.mode == MeshShaderMode::off ? "Indexed fallback" :
                              "Use meshlets on eligible draws. Shadows and depth use indices.");
        }
        ImGui::SameLine(0.0F, 10.0F);
        ImGui::TextDisabled("%u draws", mesh.draw_commands);
        ImGui::TextColored(EditorUiKit::color(status_tone_), "%s", status_text_.c_str());
        if (ImGui::IsItemHovered() && !status_text_.empty()) {
            ImGui::SetTooltip("%s", status_text_.c_str());
        }

        ImGui::EndTable();
    }

    ImGui::End();
}

void VegetationStudioApplication::update_window_title() noexcept {
    if (!window_) {
        return;
    }
    const double fps = ui_metrics_.one_second_average_fps > 0.0
        ? ui_metrics_.one_second_average_fps
        : ui_metrics_.instantaneous_fps;
    std::array<char, 256U> title{};
    std::snprintf(
        title.data(),
        title.size(),
        "nane Vegetation Studio - %s (%s) | %.0f FPS | CPU %.2f ms | GPU %.2f ms | %s",
        recipe_.display_name.c_str(),
        recipe_.asset_slug.c_str(),
        fps,
        ui_metrics_.latest.cpu_frame_ms >= 0.0 ? ui_metrics_.latest.cpu_frame_ms : 0.0,
        ui_metrics_.latest.gpu_frame_ms >= 0.0 ? ui_metrics_.latest.gpu_frame_ms : 0.0,
        renderer_.present_mode_name());
    SDL_SetWindowTitle(window_.get(), title.data());
}

void VegetationStudioApplication::set_status(std::string text, const EditorTone tone) {
    status_text_ = std::move(text);
    status_tone_ = tone;
}

void VegetationStudioApplication::shutdown() noexcept {
    brush_preview_worker_.stop();
    mcp_control_.quit_requested.store(true, std::memory_order_release);
    mcp_control_.notify_response_available();
    mcp_server_.stop();

    static_cast<void>(renderer_.wait_idle());

    foliage_preview_.destroy(gui_initialized_);
    bark_preview_.destroy(gui_initialized_);
    unregister_viewport_texture();

    shutdown_render_gui();
    ui_kit_.shutdown();

    if (imgui_initialized_ && ImGui::GetCurrentContext() != nullptr) {
        if (ImGui::GetIO().BackendPlatformUserData != nullptr) {
            ImGui_ImplSDL3_Shutdown();
        }
        ImGui::DestroyContext();
        imgui_initialized_ = false;
    }

    renderer_.bind_project_services({});
    renderer_.shutdown();
    providers_.reset();
    window_.reset();

    if (sdl_initialized_) {
        SDL_Quit();
        sdl_initialized_ = false;
    }

    preview_temp_dir_.reset();

    if (original_stdout_buffer_.has_value()) {
        std::cout.rdbuf(&original_stdout_buffer_->get());
        original_stdout_buffer_.reset();
    }
}

} // namespace nane
