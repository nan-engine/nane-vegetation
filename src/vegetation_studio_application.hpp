#pragma once

#include <nane/ui_kit.hpp>
#include "fly_camera.hpp"
#include "performance_metrics.hpp"
#include "plant_graph_editor.hpp"
#include "project_system.hpp"
#include "renderer.hpp"
#include "scene_document.hpp"
#include "studio_brush_history.hpp"
#include "studio_brush_preview.hpp"
#include "studio_preview_worker.hpp"
#include "vegetation_surface_picker.hpp"
#include "vegetation_studio_mcp.hpp"
#include "render_gui.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace nane {

enum class VegArenaMode : std::uint8_t {
    hero_single = 0,
    lod_lineup = 1,
    grove_100 = 2,
    forest_2500 = 3,
    meadow_10000 = 4,
    seasons,
    variants,
};

struct VegetationStudioCliOptions final {
    bool show_help = false;
    bool cli_generate = false;
    bool mcp_stdio = false;
    bool mesh_shaders = false;
    bool prepare_mesh_shaders = true;
    bool validation = static_cast<bool>(NANE_VALIDATION_DEFAULT);
    std::string preset_id{"silver_birch"};
    std::optional<std::uint32_t> seed_override{};
    std::optional<VegetationFoliageMode> foliage_override{};
    std::optional<Season> season_override{};
    std::optional<float> snow_override{};
    bool all_seasons = false;
    std::uint32_t variants = 1;
    std::string slug_override{};
    std::string open_path{};
    std::string skeleton_path{};
    std::string project_dir{};
    std::string out_asset_root{};
    std::string category_subdir{"models/vegetation"};
    std::uint32_t width = 1540U;
    std::uint32_t height = 920U;
    std::uint32_t smoke_frames = 0U;
};

struct VegStudioWindowDeleter final {
    void operator()(SDL_Window* window) const noexcept;
};

class ScopedTempPreviewDir final {
public:
    ScopedTempPreviewDir() = default;
    ~ScopedTempPreviewDir() noexcept { reset(); }

    ScopedTempPreviewDir(const ScopedTempPreviewDir&) = delete;
    ScopedTempPreviewDir& operator=(const ScopedTempPreviewDir&) = delete;
    ScopedTempPreviewDir(ScopedTempPreviewDir&& other) noexcept;
    ScopedTempPreviewDir& operator=(ScopedTempPreviewDir&& other) noexcept;

    [[nodiscard]] bool create(std::string& error);
    void reset() noexcept;

    [[nodiscard]] const std::filesystem::path& root() const noexcept { return root_; }
    [[nodiscard]] const std::filesystem::path& assets_dir() const noexcept { return assets_dir_; }

private:
    std::filesystem::path root_{};
    std::filesystem::path assets_dir_{};
};

class VegetationStudioApplication final {
public:
    VegetationStudioApplication();
    ~VegetationStudioApplication() noexcept;

    VegetationStudioApplication(const VegetationStudioApplication&) = delete;
    VegetationStudioApplication& operator=(const VegetationStudioApplication&) = delete;

    [[nodiscard]] int run(int argc, char** argv);

private:
    [[nodiscard]] bool parse_cli(
        int argc,
        char** argv,
        VegetationStudioCliOptions& out,
        std::string& error) const;
    [[nodiscard]] int run_cli_generate(const VegetationStudioCliOptions& options) const;

    void initialize_gui(const VegetationStudioCliOptions& options);
    void initialize_render_gui();
    void shutdown_render_gui() noexcept;
    void register_viewport_texture();
    void unregister_viewport_texture() noexcept;
    void upload_preview_textures();
    void synchronize_renderer_textures();
    [[nodiscard]] bool export_current_recipe(const std::filesystem::path& asset_root, std::string_view category,
        VegetationExportSummary& summary, std::string& error) const;
    void rebuild_vegetation_assets(bool frame_camera = false);
    struct Comparison {
        struct Entry {
            Bounds bounds{};
            std::string path, error;
            std::uint32_t seed{}, triangles{};
            Season season{};
            float snow{};
            float x{};
        };
        VegArenaMode mode = VegArenaMode::hero_single;
        std::array<Entry,4> entries{};
        Bounds bounds{};
    };
    struct BakedPreview {
        ScopedTempPreviewDir directory;
        VegetationSurfacePicker surface;
        PreparedModel prepared;
        std::array<std::string, model_lod_count> lod_paths;
        Comparison comparison;
        std::string error;
    };
    static void bake_preview(const VegetationRecipe& recipe, const std::filesystem::path& assets,
        BakedPreview& preview, VegArenaMode mode, const std::stop_token& stop = {});
    static void bake_comparison(const VegetationRecipe& recipe, const std::filesystem::path& assets,
        BakedPreview& preview, VegArenaMode mode, const std::stop_token& stop);
    struct PreviewRequest {
        VegetationRecipe recipe;
        MeshShaderMode mesh_shaders{};
        VegArenaMode mode{};
    };
    static void bake_brush_preview(const PreviewRequest& request, BakedPreview& preview, std::stop_token stop);
    void install_preview(BakedPreview&& preview, bool frame_camera);
    void update_brush_preview();
    void queue_recipe_preview(bool new_document = false);
    void set_arena_mode(VegArenaMode mode);
    void draw_comparison_menu();
    bool select_comparison_entry(unsigned index);
    void update_arena_scene_if_dirty();
    void frame_camera_to_arena() noexcept;

    void reload_projects_and_scan();
    void select_project_directory(const std::filesystem::path& dir);

    void main_loop();
    void process_sdl_event(const SDL_Event& event);
    void update_camera_controls(float dt_seconds, bool viewport_hovered, bool viewport_focused);
    [[nodiscard]] std::optional<VegetationSurfaceHit> pick_displayed_surface(ImVec2 uv) noexcept;
    [[nodiscard]] unsigned pick_graph_node(ImVec2 uv);
    void handle_viewport_painting(
        ImVec2 img_min,
        ImVec2 img_max,
        bool viewport_hovered);

    void process_mcp_commands();
    void execute_mcp_command(const VegMcpCommand& cmd);
    void complete_mcp_screenshot();
    void push_mcp_response(VegMcpResponse response);
    [[nodiscard]] nlohmann::json build_state_json() const;
    [[nodiscard]] nlohmann::json build_metrics_json() const;

    void build_ui();
    void draw_top_bar();
    void draw_view_menu();
    bool set_preview_aa(std::string_view mode);
    void draw_left_panel();
    void draw_right_panel();
    void draw_viewport_panel();
    void draw_bottom_panel();

    void set_status(std::string text, EditorTone tone);
    void update_window_title() noexcept;
    void shutdown() noexcept;

    VegetationStudioCliOptions options_{};
    std::unique_ptr<SDL_Window, VegStudioWindowDeleter> window_{};
    struct PreviewProviders;
    std::unique_ptr<PreviewProviders> providers_;
    Renderer renderer_{};
    EditorUiKit ui_kit_{};
    RenderPreview foliage_preview_{};
    RenderPreview bark_preview_{};
    RenderGui gui_{};
    ImTextureID viewport_texture_ = 0;
    std::uint64_t known_swapchain_generation_ = 0U;
    std::uint64_t known_viewport_generation_ = 0U;
    std::uint32_t desired_viewport_width_ = 960U;
    std::uint32_t desired_viewport_height_ = 720U;
    std::chrono::steady_clock::time_point last_viewport_resize_time_{};
    bool viewport_resize_pending_ = false;
    bool follow_bounds_ = true;

    bool sdl_initialized_ = false;
    bool imgui_initialized_ = false;
    bool gui_initialized_ = false;
    bool dock_layout_initialized_ = false;
    bool running_ = false;
    std::uint32_t main_window_id_ = 0U;
    std::uint32_t smoke_frames_remaining_ = 0U;

    std::optional<std::reference_wrapper<std::streambuf>> original_stdout_buffer_{};

    FlyCamera camera_{};
    bool rmb_looking_ = false;
    bool orbiting_ = false;
    bool mmb_panning_ = false;
    bool save_manual_screenshot_ = false;

    VegetationRecipe recipe_{};
    PlantGraphEditor graph_editor_{};
    bool graph_pending_ = false;
    bool frame_next_bake_ = false;
    std::chrono::steady_clock::time_point last_graph_edit_{};
    StudioBrushHistory<VegetationPaintStroke> paint_history_{};
    VegetationSurfacePicker current_surface_{};
    const GeneratedVegetationAsset& current_asset() const noexcept { return current_surface_.asset(); }
    FlyCamera displayed_camera_{};
    float displayed_fov_ = 60.0F, displayed_aspect_ = 1.0F, displayed_wind_seconds_ = 0.0F;
    bool displayed_hero_surface_ = false, displayed_paint_surface_ = false;
    ScopedTempPreviewDir preview_temp_dir_{};
    std::array<std::string, model_lod_count> preview_lod_relative_paths_{};
    std::vector<SceneModelInstance> arena_models_{};
    VegArenaMode arena_mode_ = VegArenaMode::hero_single;
    Comparison comparison_;
    float arena_spacing_ = 4.2F;
    int hero_lod_ = -1;
    bool show_ground_ = true;
    bool studio_backdrop_ = false;
    bool show_viewport_stats_ = false;
    bool focus_default_tabs_ = false;
    bool force_gpu_visibility_ = false;
    std::uint64_t arena_scene_revision_ = 0U;
    bool preview_dirty_ = true;
    StudioBrushPreviewTrail<VegetationSurfaceHit> brush_preview_;
    StudioPreviewWorker<PreviewRequest, BakedPreview> brush_preview_worker_{bake_brush_preview};
    std::string preview_error_;
    bool arena_scene_dirty_ = true;
    bool sun_gi_dirty_ = false;
    float sun_hour_ = 10.5F;
    float sky_intensity_ = 3.25F;
    bool voxel_gi_enabled_ = false;

    bool paint_brush_enabled_ = false;
    VegetationPaintMode brush_mode_ = VegetationPaintMode::tint;
    float brush_radius_ = 0.90F;
    float brush_strength_ = 0.85F;
    float brush_falloff_ = 0.50F;
    glm::vec3 brush_color_srgb_{0.90F, 0.34F, 0.12F};
    std::optional<glm::vec3> last_brush_hit_{};
    glm::vec3 last_stroke_center_{0.0F};
    bool has_last_stroke_center_ = false;
    bool brush_dragging_ = false;

    std::filesystem::path target_project_dir_{};
    std::array<char, 512U> target_project_buf_{};
    std::array<char, 128U> category_subdir_buf_{};
    std::array<char, 96U> slug_buf_{};
    std::array<char, 128U> display_name_buf_{};
    ProjectRegistry project_registry_{};
    std::vector<ProjectRegistryEntry> registered_projects_{};
    std::vector<ProjectVegetationEntry> project_vegetation_{};
    std::optional<VegetationExportSummary> last_export_{};

    std::string status_text_{"Ready."};
    EditorTone status_tone_ = EditorTone::info;

    FrameTimings last_timings_{};
    PerformanceSnapshot ui_metrics_{};
    std::chrono::steady_clock::time_point last_frame_tick_{};
    std::chrono::steady_clock::time_point last_metrics_tick_{};
    std::chrono::steady_clock::time_point last_title_tick_{};

    VegetationStudioMcpControl mcp_control_{};
    VegetationStudioMcpServer mcp_server_{mcp_control_};
    std::uint64_t pending_mcp_screenshot_id_ = 0U;
    std::string pending_mcp_screenshot_path_{};
    bool quit_after_mcp_flush_ = false;
};

} // namespace nane
