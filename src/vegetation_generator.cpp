#include "vegetation_generator.hpp"
#include "plant_growth.hpp"
#include "plant_canopy.hpp"
#include "vegetation_surface_picker.hpp"
#include "asset_preparation.hpp"

#include "cooked_texture_asset.hpp"
#include "gpu_grass.hpp"
#include "job_system.hpp"
#include "model_lod.hpp"
#include "pbr_material.hpp"
#include "png_encoder.hpp"
#include "runtime_assets.hpp"
#include "subsurface.hpp"
#include "studio_asset_publication.hpp"

#include <glm/common.hpp>
#include <glm/ext/scalar_constants.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>

#include <stb_image.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <sstream>
#include <system_error>
#include <utility>

namespace nane {
namespace {

using Json = nlohmann::json;

constexpr float kPi = glm::pi<float>();
constexpr float kTwoPi = 2.0F * kPi;

struct StbiPixelsDeleter final {
    void operator()(stbi_uc* const ptr) const noexcept {
        if (ptr != nullptr) {
            stbi_image_free(ptr);
        }
    }
};

struct BotanicalPhotoSample final {
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::vector<std::uint8_t> rgba{};
    glm::vec3 mean_rgb{0.5F, 0.5F, 0.5F};
    glm::vec3 mean_leaf_rgb{0.22F, 0.44F, 0.14F};

    [[nodiscard]] bool valid() const noexcept {
        const std::size_t texels =
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
        return width > 1U && height > 1U && rgba.size() == texels * 4U;
    }
};

// Explicit recipe styles are one based. Zero selects the species default.
struct BotanicalTextureLibrary final {
    std::array<BotanicalPhotoSample, 6U> barks{};
    std::array<BotanicalPhotoSample, 13U> foliages{};
};

[[nodiscard]] std::filesystem::path find_vegetation_library_file(const std::string_view filename) {
    const auto directory = executable_directory();
    return directory ? *directory / "vegetation_studio" / "vegetation" / filename : std::filesystem::path{};
}

[[nodiscard]] BotanicalPhotoSample load_botanical_png(
    const std::string_view filename,
    const bool compute_leaf_mean) {
    BotanicalPhotoSample out{};
    const std::filesystem::path path = find_vegetation_library_file(filename);
    if (path.empty()) {
        return out;
    }
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return out;
    }
    const std::streamoff size_off = file.tellg();
    if (size_off <= 0 || size_off > 64LL * 1024LL * 1024LL) {
        return out;
    }
    const auto file_size = static_cast<std::size_t>(size_off);
    std::vector<stbi_uc> encoded(file_size);
    file.seekg(0, std::ios::beg);
    if (!file.read(reinterpret_cast<char*>(encoded.data()), static_cast<std::streamsize>(file_size))) {
        return out;
    }

    int w = 0;
    int h = 0;
    int channels = 0;
    std::unique_ptr<stbi_uc, StbiPixelsDeleter> decoded(
        stbi_load_from_memory(
            encoded.data(),
            static_cast<int>(encoded.size()),
            &w,
            &h,
            &channels,
            4));
    if (!decoded || w <= 1 || h <= 1 || w > 4096 || h > 4096) {
        return out;
    }
    const std::size_t texels = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (texels > std::numeric_limits<std::size_t>::max() / 4U) {
        return out;
    }
    out.width = static_cast<std::uint32_t>(w);
    out.height = static_cast<std::uint32_t>(h);
    out.rgba.resize(texels * 4U);
    std::memcpy(out.rgba.data(), decoded.get(), texels * 4U);

    double sum_r = 0.0;
    double sum_g = 0.0;
    double sum_b = 0.0;
    double sum_w = 0.0;
    double leaf_r = 0.0;
    double leaf_g = 0.0;
    double leaf_b = 0.0;
    double leaf_w = 0.0;
    for (std::size_t i = 0U; i < texels; ++i) {
        const float r = static_cast<float>(out.rgba[i * 4U + 0U]) / 255.0F;
        const float g = static_cast<float>(out.rgba[i * 4U + 1U]) / 255.0F;
        const float b = static_cast<float>(out.rgba[i * 4U + 2U]) / 255.0F;
        const float a = static_cast<float>(out.rgba[i * 4U + 3U]) / 255.0F;
        if (a > 0.25F) {
            sum_r += static_cast<double>(r) * a;
            sum_g += static_cast<double>(g) * a;
            sum_b += static_cast<double>(b) * a;
            sum_w += static_cast<double>(a);
            if (compute_leaf_mean && g > r * 0.96F && (g - b) > 0.03F) {
                leaf_r += static_cast<double>(r) * a;
                leaf_g += static_cast<double>(g) * a;
                leaf_b += static_cast<double>(b) * a;
                leaf_w += static_cast<double>(a);
            }
        }
    }
    if (sum_w > 1.0) {
        out.mean_rgb = glm::vec3(
            static_cast<float>(sum_r / sum_w),
            static_cast<float>(sum_g / sum_w),
            static_cast<float>(sum_b / sum_w));
    }
    if (leaf_w > 1.0) {
        out.mean_leaf_rgb = glm::vec3(
            static_cast<float>(leaf_r / leaf_w),
            static_cast<float>(leaf_g / leaf_w),
            static_cast<float>(leaf_b / leaf_w));
    } else {
        out.mean_leaf_rgb = out.mean_rgb;
    }
    return out;
}

[[nodiscard]] const BotanicalTextureLibrary& load_botanical_texture_library() {
    static const BotanicalTextureLibrary kLibrary = []() {
        BotanicalTextureLibrary lib{};
        lib.barks[0] = load_botanical_png("bark_birch.png", false);
        lib.barks[1] = load_botanical_png("bark_oak.png", false);
        lib.barks[2] = load_botanical_png("bark_pine.png", false);
        lib.barks[3] = load_botanical_png("bark_palm.png", false);
        lib.barks[4] = load_botanical_png("bark_shrub.png", false);

        lib.foliages[0] = load_botanical_png("foliage_birch.png", true);
        lib.foliages[1] = load_botanical_png("foliage_oak.png", true);
        lib.foliages[2] = load_botanical_png("foliage_shrub.png", true);
        lib.foliages[3] = load_botanical_png("foliage_conifer.png", true);
        lib.foliages[4] = load_botanical_png("foliage_palm.png", true);
        lib.foliages[5] = load_botanical_png("foliage_tree_fern.png", true);
        lib.foliages[6] = load_botanical_png("foliage_alocasia.png", true);
        lib.foliages[7] = load_botanical_png("foliage_sword_fern.png", true);
        lib.foliages[8] = load_botanical_png("foliage_maidenhair.png", true);
        lib.foliages[9] = load_botanical_png("foliage_fig_spray.png", true);
        lib.foliages[10] = load_botanical_png("foliage_nest_fern.png", true);
        lib.barks[5] = load_botanical_png("bark_strangler.png", false);
        lib.foliages[11] = load_botanical_png("foliage_windward_palm.png", true);
        lib.foliages[12] = load_botanical_png("foliage_lace_cyathea.png", true);
        return lib;
    }();
    return kLibrary;
}

[[nodiscard]] glm::vec4 sample_photo_rgba(
    const BotanicalPhotoSample& img,
    const float u,
    const float v,
    const bool wrap_uv) noexcept {
    if (!img.valid()) {
        return glm::vec4(0.0F);
    }
    float su = u;
    float sv = v;
    if (wrap_uv) {
        su -= std::floor(su);
        sv -= std::floor(sv);
    } else {
        if (su < 0.0F || su > 1.0F || sv < 0.0F || sv > 1.0F) {
            return glm::vec4(0.0F);
        }
    }
    const float fx = su * static_cast<float>(img.width) - 0.5F;
    const float fy = sv * static_cast<float>(img.height) - 0.5F;
    const int x0_raw = static_cast<int>(std::floor(fx));
    const int y0_raw = static_cast<int>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0_raw);
    const float ty = fy - static_cast<float>(y0_raw);

    const auto fetch = [&](const int ix, const int iy) noexcept {
        int px = ix;
        int py = iy;
        if (wrap_uv) {
            const int iw = static_cast<int>(img.width);
            const int ih = static_cast<int>(img.height);
            px = ((px % iw) + iw) % iw;
            py = ((py % ih) + ih) % ih;
        } else {
            px = std::clamp(px, 0, static_cast<int>(img.width) - 1);
            py = std::clamp(py, 0, static_cast<int>(img.height) - 1);
        }
        const std::size_t off =
            (static_cast<std::size_t>(py) * img.width + static_cast<std::size_t>(px)) * 4U;
        return glm::vec4(
            static_cast<float>(img.rgba[off + 0U]) / 255.0F,
            static_cast<float>(img.rgba[off + 1U]) / 255.0F,
            static_cast<float>(img.rgba[off + 2U]) / 255.0F,
            static_cast<float>(img.rgba[off + 3U]) / 255.0F);
    };

    const glm::vec4 c00 = fetch(x0_raw, y0_raw);
    const glm::vec4 c10 = fetch(x0_raw + 1, y0_raw);
    const glm::vec4 c01 = fetch(x0_raw, y0_raw + 1);
    const glm::vec4 c11 = fetch(x0_raw + 1, y0_raw + 1);
    const glm::vec4 top = glm::mix(c00, c10, tx);
    const glm::vec4 bot = glm::mix(c01, c11, tx);
    glm::vec4 res = glm::mix(top, bot, ty);
    if (!wrap_uv && res.a < 0.005F) {
        res.a = 0.0F;
    }
    return res;
}

class Pcg32 final {
public:
    explicit Pcg32(const std::uint64_t seed) noexcept {
        state_ = 0U;
        inc_ = ((seed + 1U) << 1U) | 1U;
        (void)next_u32();
        state_ += seed * 6364136223846793005ULL + 1442695040888963407ULL;
        (void)next_u32();
    }

    [[nodiscard]] std::uint32_t next_u32() noexcept {
        const std::uint64_t oldstate = state_;
        state_ = oldstate * 6364136223846793005ULL + inc_;
        const auto xorshifted = static_cast<std::uint32_t>(((oldstate >> 18U) ^ oldstate) >> 27U);
        const auto rot = static_cast<std::uint32_t>(oldstate >> 59U);
        return (xorshifted >> rot) | (xorshifted << ((0U - rot) & 31U));
    }

    [[nodiscard]] float next_01() noexcept {
        return static_cast<float>(next_u32() >> 8U) * (1.0F / 16777216.0F);
    }

    [[nodiscard]] float range(const float lo, const float hi) noexcept {
        return lo + (hi - lo) * next_01();
    }

private:
    std::uint64_t state_ = 0x853c49e6748fea9bULL;
    std::uint64_t inc_ = 0xda3e39cb94b95bdbULL;
};

[[nodiscard]] float clamp_finite(const float value, const float lo, const float hi, const float fallback) noexcept {
    if (!std::isfinite(value)) {
        return fallback;
    }
    return std::clamp(value, lo, hi);
}

[[nodiscard]] glm::vec3 clamp_srgb(glm::vec3 c, const glm::vec3 fallback) noexcept {
    for (glm::length_t i = 0; i < 3; ++i) {
        c[i] = clamp_finite(c[i], 0.0F, 1.0F, fallback[i]);
    }
    return c;
}

[[nodiscard]] float srgb_to_linear_channel(const float c) noexcept {
    const float v = std::clamp(c, 0.0F, 1.0F);
    if (v <= 0.04045F) {
        return v / 12.92F;
    }
    return std::pow((v + 0.055F) / 1.055F, 2.4F);
}

[[nodiscard]] glm::vec3 srgb_to_linear(const glm::vec3 c) noexcept {
    return glm::vec3(
        srgb_to_linear_channel(c.r),
        srgb_to_linear_channel(c.g),
        srgb_to_linear_channel(c.b));
}

[[nodiscard]] std::uint8_t to_unorm8(const float value) noexcept {
    const float clamped = std::clamp(value, 0.0F, 1.0F);
    return static_cast<std::uint8_t>(std::lround(clamped * 255.0F));
}

[[nodiscard]] std::string path_to_generic_utf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.generic_u8string();
    std::string out(u8.size(), '\0');
    for (std::size_t i = 0U; i < u8.size(); ++i) {
        out[i] = static_cast<char>(u8[i]);
    }
    return out;
}

[[nodiscard]] bool write_bytes_atomic(
    const std::filesystem::path& target_path,
    const std::span<const std::byte> bytes,
    std::string& error) {
    error.clear();
    if (target_path.empty()) {
        error = "Output path cannot be empty.";
        return false;
    }
    std::error_code ec;
    if (target_path.has_parent_path()) {
        std::filesystem::create_directories(target_path.parent_path(), ec);
        if (ec) {
            error = "Failed to create directory for vegetation file: " + ec.message();
            return false;
        }
    }
    auto temp_path = target_path;
    temp_path += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    {
        std::ofstream stream(temp_path, std::ios::binary | std::ios::noreplace);
        if (!stream) {
            error = "Failed to open temporary file for writing: " + path_to_generic_utf8(temp_path);
            return false;
        }
        if (!bytes.empty()) {
            stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        }
        stream.close();
        if (!stream) {
            std::filesystem::remove(temp_path, ec);
            error = "Failed while flushing bytes to temporary file.";
            return false;
        }
    }
    std::filesystem::rename(temp_path, target_path, ec);
    if (ec) {
        error = "Failed to finalize output file: " + ec.message();
        std::filesystem::remove(temp_path, ec);
        return false;
    }
    return true;
}

[[nodiscard]] bool write_text_atomic(
    const std::filesystem::path& target_path,
    const std::string_view text,
    std::string& error) {
    return write_bytes_atomic(
        target_path,
        std::as_bytes(std::span<const char>(text.data(), text.size())),
        error);
}

[[nodiscard]] float hash2d_01(const std::int32_t x, const std::int32_t y, const std::uint32_t seed) noexcept {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U +
                      static_cast<std::uint32_t>(y) * 668265263U +
                      seed * 1442695041U;
    h = (h ^ (h >> 13U)) * 1274126177U;
    h ^= (h >> 16U);
    return static_cast<float>(h & 0x00FFFFFFU) * (1.0F / 16777215.0F);
}

[[nodiscard]] float smooth_value_noise_periodic(
    const float u,
    const float v,
    const std::int32_t period_x,
    const std::int32_t period_y,
    const std::uint32_t seed) noexcept {
    const float fx = u * static_cast<float>(period_x);
    const float fy = v * static_cast<float>(period_y);
    const auto ix0 = static_cast<std::int32_t>(std::floor(fx));
    const auto iy0 = static_cast<std::int32_t>(std::floor(fy));
    const float tx = fx - static_cast<float>(ix0);
    const float ty = fy - static_cast<float>(iy0);
    const float sx = tx * tx * (3.0F - 2.0F * tx);
    const float sy = ty * ty * (3.0F - 2.0F * ty);

    const auto wrap = [](const std::int32_t val, const std::int32_t period) noexcept {
        const std::int32_t m = val % period;
        return m < 0 ? m + period : m;
    };
    const std::int32_t x0 = wrap(ix0, period_x);
    const std::int32_t x1 = wrap(ix0 + 1, period_x);
    const std::int32_t y0 = wrap(iy0, period_y);
    const std::int32_t y1 = wrap(iy0 + 1, period_y);

    const float v00 = hash2d_01(x0, y0, seed);
    const float v10 = hash2d_01(x1, y0, seed);
    const float v01 = hash2d_01(x0, y1, seed);
    const float v11 = hash2d_01(x1, y1, seed);

    const float a = v00 + (v10 - v00) * sx;
    const float b = v01 + (v11 - v01) * sx;
    return a + (b - a) * sy;
}

[[nodiscard]] glm::vec3 safe_normalize(const glm::vec3 v, const glm::vec3 fallback) noexcept {
    const float len_sq = glm::dot(v, v);
    if (!std::isfinite(len_sq) || len_sq <= 1.0e-12F) {
        return fallback;
    }
    return v / std::sqrt(len_sq);
}

[[nodiscard]] glm::vec4 compute_tangent_from_normal(const glm::vec3 normal, const glm::vec3 hint) noexcept {
    glm::vec3 ortho = hint - normal * glm::dot(hint, normal);
    if (glm::dot(ortho, ortho) <= 1.0e-8F) {
        const glm::vec3 up = std::abs(normal.y) < 0.9F ? glm::vec3(0.0F, 1.0F, 0.0F) : glm::vec3(1.0F, 0.0F, 0.0F);
        ortho = glm::cross(up, normal);
    }
    ortho = safe_normalize(ortho, glm::vec3(1.0F, 0.0F, 0.0F));
    return glm::vec4(ortho, 1.0F);
}

[[nodiscard]] bool contains_ascii_ci(const std::string_view haystack, const std::string_view needle) noexcept {
    if (needle.empty() || needle.size() > haystack.size()) {
        return false;
    }
    for (std::size_t i = 0U; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0U; j < needle.size(); ++j) {
            const auto a = static_cast<unsigned char>(haystack[i + j]);
            const auto b = static_cast<unsigned char>(needle[j]);
            if (std::tolower(a) != std::tolower(b)) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] BotanicalSpecies classify_botanical_species(const VegetationRecipe& recipe) noexcept {
    if (recipe.graph) return recipe.graph->botany;
    const std::string_view slug = recipe.asset_slug;
    switch (recipe.archetype) {
    case VegetationArchetype::bush:
        if (contains_ascii_ci(slug, "arid") || contains_ascii_ci(slug, "scrub") ||
            contains_ascii_ci(slug, "desert")) {
            return BotanicalSpecies::arid_scrub;
        }
        if (contains_ascii_ci(slug, "hazel")) {
            return BotanicalSpecies::hazel_shrub;
        }
        return (recipe.dryness_amount >= 0.25F)
            ? BotanicalSpecies::arid_scrub
            : BotanicalSpecies::hazel_shrub;
    case VegetationArchetype::broadleaf_tree:
        if (contains_ascii_ci(slug, "birch")) {
            return BotanicalSpecies::silver_birch;
        }
        if (contains_ascii_ci(slug, "maple")) {
            return BotanicalSpecies::sugar_maple;
        }
        if (contains_ascii_ci(slug, "oak")) {
            return BotanicalSpecies::ancient_oak;
        }
        if (recipe.bark_color_srgb.r > 0.58F && recipe.bark_color_srgb.g > 0.56F) {
            return BotanicalSpecies::silver_birch;
        }
        if (recipe.autumn_amount >= 0.35F) {
            return BotanicalSpecies::sugar_maple;
        }
        return BotanicalSpecies::ancient_oak;
    case VegetationArchetype::conifer_tree:
        if (contains_ascii_ci(slug, "spruce") || contains_ascii_ci(slug, "fir")) {
            return BotanicalSpecies::alpine_spruce;
        }
        if (contains_ascii_ci(slug, "pine")) {
            return BotanicalSpecies::nordic_pine;
        }
        return (recipe.branch_droop >= 0.30F || recipe.whorl_count >= 9U)
            ? BotanicalSpecies::alpine_spruce
            : BotanicalSpecies::nordic_pine;
    case VegetationArchetype::palm_tree:
        if (contains_ascii_ci(slug, "date")) {
            return BotanicalSpecies::date_palm;
        }
        if (contains_ascii_ci(slug, "coconut") || contains_ascii_ci(slug, "coco")) {
            return BotanicalSpecies::coconut_palm;
        }
        return (recipe.trunk_radius_meters >= 0.23F || recipe.dry_skirt_ratio >= 0.23F)
            ? BotanicalSpecies::date_palm
            : BotanicalSpecies::coconut_palm;
    case VegetationArchetype::grass_tuft:
        if (contains_ascii_ci(slug, "reed") || contains_ascii_ci(slug, "cattail") || slug == "meadow_rush_tile" ||
            contains_ascii_ci(slug, "sedge") || contains_ascii_ci(slug, "wetland")) {
            return BotanicalSpecies::wetland_reed;
        }
        if (contains_ascii_ci(slug, "fern")) {
            return BotanicalSpecies::woodland_fern;
        }
        return (recipe.height_meters / std::max(0.2F, recipe.canopy_radius_meters) >= 1.25F)
            ? BotanicalSpecies::wetland_reed
            : BotanicalSpecies::woodland_fern;
    case VegetationArchetype::grass_patch_gpu:
        if (contains_ascii_ci(slug, "steppe") || contains_ascii_ci(slug, "dry") ||
            recipe.dryness_amount >= 0.35F) {
            return BotanicalSpecies::steppe_grass;
        }
        return BotanicalSpecies::fescue_grass;
    }
    return BotanicalSpecies::ancient_oak;
}

[[nodiscard]] std::size_t resolve_bark_style(
    const VegetationRecipe& recipe,
    const BotanicalSpecies species) noexcept {
    if (recipe.bark_style >= 1U && recipe.bark_style <= 6U) {
        return static_cast<std::size_t>(recipe.bark_style - 1U);
    }
    switch (species) {
    case BotanicalSpecies::silver_birch:
        return 0U;
    case BotanicalSpecies::ancient_oak:
    case BotanicalSpecies::weeping_willow:
    case BotanicalSpecies::sugar_maple:
        return 1U;
    case BotanicalSpecies::nordic_pine:
    case BotanicalSpecies::alpine_spruce:
        return 2U;
    case BotanicalSpecies::coconut_palm:
    case BotanicalSpecies::date_palm:
        return 3U;
    case BotanicalSpecies::hazel_shrub:
    case BotanicalSpecies::flowering_cherry:
    case BotanicalSpecies::arid_scrub:
    case BotanicalSpecies::woodland_fern:
    case BotanicalSpecies::wetland_reed:
    case BotanicalSpecies::fescue_grass:
    case BotanicalSpecies::steppe_grass:
        return 4U;
    }
    return 1U;
}

[[nodiscard]] std::size_t resolve_foliage_style(
    const VegetationRecipe& recipe,
    const BotanicalSpecies species) noexcept {
    if (recipe.foliage_style >= 1U && recipe.foliage_style <= 13U) {
        return static_cast<std::size_t>(recipe.foliage_style - 1U);
    }
    switch (species) {
    case BotanicalSpecies::silver_birch:
    case BotanicalSpecies::weeping_willow:
    case BotanicalSpecies::flowering_cherry:
        return 0U;
    case BotanicalSpecies::ancient_oak:
    case BotanicalSpecies::sugar_maple:
        return 1U;
    case BotanicalSpecies::hazel_shrub:
    case BotanicalSpecies::arid_scrub:
        return 2U;
    case BotanicalSpecies::nordic_pine:
    case BotanicalSpecies::alpine_spruce:
        return 3U;
    case BotanicalSpecies::coconut_palm:
    case BotanicalSpecies::date_palm:
        return 4U;
    case BotanicalSpecies::woodland_fern:
    case BotanicalSpecies::wetland_reed:
    case BotanicalSpecies::fescue_grass:
    case BotanicalSpecies::steppe_grass:
        return 2U;
    }
    return 1U;
}

[[nodiscard]] float smooth_ridge_noise_periodic(
    const float u,
    const float v,
    const std::int32_t period_x,
    const std::int32_t period_y,
    const std::uint32_t seed) noexcept {
    const float n = smooth_value_noise_periodic(u, v, period_x, period_y, seed);
    return 1.0F - std::abs(n * 2.0F - 1.0F);
}

[[nodiscard]] float worley_f2_minus_f1_periodic(
    const float u,
    const float v,
    const std::int32_t cells_x,
    const std::int32_t cells_y,
    const std::uint32_t seed) noexcept {
    const float fx = u * static_cast<float>(cells_x);
    const float fy = v * static_cast<float>(cells_y);
    const auto ix = static_cast<std::int32_t>(std::floor(fx));
    const auto iy = static_cast<std::int32_t>(std::floor(fy));

    const auto wrap = [](const std::int32_t val, const std::int32_t period) noexcept {
        const std::int32_t m = val % period;
        return m < 0 ? m + period : m;
    };

    float d1 = 10.0F;
    float d2 = 10.0F;
    for (std::int32_t dy = -1; dy <= 1; ++dy) {
        const std::int32_t cy = iy + dy;
        const std::int32_t wy = wrap(cy, cells_y);
        for (std::int32_t dx = -1; dx <= 1; ++dx) {
            const std::int32_t cx = ix + dx;
            const std::int32_t wx = wrap(cx, cells_x);
            const float jx = hash2d_01(wx, wy, seed) * 0.78F + 0.11F;
            const float jy = hash2d_01(wx, wy, seed + 101U) * 0.78F + 0.11F;
            const float px = static_cast<float>(cx) + jx - fx;
            const float py = static_cast<float>(cy) + jy - fy;
            const float dist = std::sqrt(px * px + py * py);
            if (dist < d1) {
                d2 = d1;
                d1 = dist;
            } else if (dist < d2) {
                d2 = dist;
            }
        }
    }
    return std::clamp(d2 - d1, 0.0F, 1.0F);
}

// On snowy plants both the sheltered, vertical bark and an exposed branch
// wrap share one PBR set. Keep V tileable along the axis in both regions.
constexpr float snow_branch_u = .625F;
constexpr float young_bark_u = .20F;
constexpr float bark_gutter = .012F;

struct TrunkRoot {
    unsigned parent{};
    glm::vec3 direction{};
};

struct TubeGrowth {
    bool tapered = false;
    bool planted = false;
    float snow = 0.F;
    BranchCollar collar{};
    std::span<const TrunkRoot> roots{};
    bool birch = false;
    bool young = false;
};

// Keep the nominal tip radius in the skeleton even when the mesh ends in a single vertex.
[[nodiscard]] bool ends_in_cone(std::span<const glm::vec3> points, std::span<const float> radii) {
    return radii.back() <= .31F * radii.front() &&
        radii.back() < glm::distance(points.back(),points[points.size()-2]) * .22F;
}

struct MeshAccumulator final {
    std::vector<CookedModelVertex> vertices{};
    std::vector<std::uint32_t> indices{};

    [[nodiscard]] std::uint32_t add_vertex(
        const glm::vec3 pos,
        const glm::vec3 nrm,
        const glm::vec2 uv,
        const glm::vec4 tan) {
        const auto idx = static_cast<std::uint32_t>(vertices.size());
        CookedModelVertex v{};
        v.position = {pos.x, pos.y, pos.z};
        const glm::vec3 unit_n = safe_normalize(nrm, glm::vec3(0.0F, 1.0F, 0.0F));
        v.normal = {unit_n.x, unit_n.y, unit_n.z};
        v.texcoord = {uv.x, uv.y};
        v.tangent = {tan.x, tan.y, tan.z, tan.w};
        vertices.push_back(v);
        return idx;
    }

    void add_triangle_ccw(const std::uint32_t a, const std::uint32_t b, const std::uint32_t c) {
        indices.push_back(a);
        indices.push_back(b);
        indices.push_back(c);
    }

    void append_tube_strip(
        const std::span<const glm::vec3> points,
        const std::span<const float> radii,
        const std::uint32_t ring_segments,
        const float uv_scale_v,
        const float collar_amp = 0.0F,
        const float collar_freq = 0.0F,
        const float buttress_amp = 0.0F,
        const float buttress_lobes = 5.0F,
        const float u_repeat = 1.0F,
        const TubeGrowth growth = {}) {
        if (points.size() < 2U || points.size() != radii.size() || ring_segments < 3U) {
            return;
        }
        const auto& [tapered,planted,snow,collar,roots,birch,young] = growth;
        const std::size_t ring_stride = static_cast<std::size_t>(ring_segments) + 1U;
        const std::uint32_t base_vertex = static_cast<std::uint32_t>(vertices.size());

        glm::vec3 prev_tangent = safe_normalize(points[1] - points[0], glm::vec3(0.0F, 1.0F, 0.0F));
        glm::vec3 ref_axis = std::abs(prev_tangent.x) < 0.85F
            ? glm::vec3(1.0F, 0.0F, 0.0F)
            : glm::vec3(0.0F, 0.0F, 1.0F);
        glm::vec3 frame_u = safe_normalize(glm::cross(ref_axis, prev_tangent), glm::vec3(1.0F, 0.0F, 0.0F));
        float u_origin = 0.F, u_span = u_repeat;
        bool exposed = false;
        if (snow > 0.F) {
            // Start the seam underneath the limb, then parallel transport it.
            // Reorienting every ring independently would twist vertical tips.
            const auto axis = safe_normalize(points.back() - points.front(),prev_tangent);
            exposed = std::abs(axis.y) < .82F && std::abs(prev_tangent.y) < .99F;
            if (exposed)
                frame_u = safe_normalize(prev_tangent * prev_tangent.y - glm::vec3(0,1,0),frame_u);
            u_origin = (exposed ? snow_branch_u : 0.F) + bark_gutter;
            u_span = (exposed ? 1.F - snow_branch_u : snow_branch_u) - 2.F * bark_gutter;
        }
        if (birch) {
            if (young) {
                u_origin = bark_gutter;
                u_span = young_bark_u-2.F*bark_gutter;
                exposed = false;
            } else {
                u_origin = young_bark_u+bark_gutter+u_origin*(1.F-young_bark_u-2.F*bark_gutter);
                u_span = std::min(1.F,u_span)*(1.F-young_bark_u-2.F*bark_gutter);
            }
        }
        glm::vec3 frame_v = safe_normalize(glm::cross(prev_tangent, frame_u), glm::vec3(0.0F, 0.0F, 1.0F));

        // A terminal cone needs a single tip instead of a short ring and
        // another cap. Thick sawed-off branches retain their full profile.
        const bool cone = tapered && ends_in_cone(points,radii);
        const auto rings = points.size() - std::size_t(cone);
        float accum_length = 0.0F;
        for (std::size_t r = 0U; r < points.size(); ++r) {
            if (r > 0U) {
                accum_length += glm::length(points[r] - points[r - 1U]);
            }
            glm::vec3 tangent{};
            if (r == 0U) {
                tangent = safe_normalize(points[1] - points[0], prev_tangent);
            } else if (r + 1U == points.size()) {
                tangent = safe_normalize(points[r] - points[r - 1U], prev_tangent);
            } else {
                tangent = safe_normalize(points[r + 1U] - points[r - 1U], prev_tangent);
            }
            // Parallel transport orthogonal frame along the curve
            const float cos_rot = std::clamp(glm::dot(prev_tangent, tangent), -1.0F, 1.0F);
            const glm::vec3 rot_axis = glm::cross(prev_tangent, tangent);
            if (glm::dot(rot_axis, rot_axis) > 1.0e-10F && cos_rot > -0.999F) {
                const float sin_rot = glm::length(rot_axis);
                const glm::vec3 k = rot_axis / sin_rot;
                const auto rotate_vec = [&](const glm::vec3 v) noexcept {
                    return v * cos_rot + glm::cross(k, v) * sin_rot + k * glm::dot(k, v) * (1.0F - cos_rot);
                };
                frame_u = safe_normalize(rotate_vec(frame_u), frame_u);
            } else {
                frame_u = safe_normalize(frame_u - tangent * glm::dot(frame_u, tangent), frame_u);
            }
            frame_v = safe_normalize(glm::cross(tangent, frame_u), frame_v);
            frame_u = safe_normalize(glm::cross(frame_v, tangent), frame_u);
            prev_tangent = tangent;
            if (r == rings) break;
            const auto lo = r > 0 ? r - 1 : 0;
            const auto hi = std::min(r + 1U,points.size() - 1U);
            const float slope = tapered ? std::clamp((radii[lo] - radii[hi]) /
                std::max(.001F,glm::distance(points[lo],points[hi])), -.86F,.86F) : 0.F;

            const float frac = static_cast<float>(r) / static_cast<float>(points.size() - 1U);
            float radius = std::max(0.002F, radii[r]);
            if (collar_amp > 0.0F && collar_freq > 0.0F) {
                // Sawtooth-like palm leaf-scar step ridges
                const float phase = frac * collar_freq;
                const float tooth = phase - std::floor(phase);
                const float step = std::sin(tooth * kPi) * (0.65F + 0.35F * tooth);
                radius *= (1.0F + collar_amp * step);
            }
            const float v_coord = accum_length * uv_scale_v;
            const float buttress_decay = std::max(0.0F, 1.0F - frac * 3.8F);

            for (std::uint32_t s = 0U; s <= ring_segments; ++s) {
                const float u_norm = static_cast<float>(s) / static_cast<float>(ring_segments);
                const float angle = u_norm * kTwoPi;
                const float c = std::cos(angle);
                const float sn = std::sin(angle);
                const glm::vec3 radial = frame_u * c + frame_v * sn;
                float mod = 1.0F;
                if (buttress_amp > 0.0F && buttress_decay > 0.0F) {
                    if (roots.empty()) {
                        const float flute = 0.5F + 0.5F * std::cos(angle * buttress_lobes + 0.35F);
                        mod += buttress_amp * buttress_decay * buttress_decay * (flute * flute);
                    } else {
                        // Carry the same individual shoulders into the trunk
                        // even after the small roots have faded from the LOD.
                        float align = 0.F;
                        for (const auto& root : roots) align = std::max(align,glm::dot(root.direction,radial));
                        const float fourth = align*align*align*align;
                        mod += .69F * buttress_amp * buttress_decay * buttress_decay * fourth * fourth;
                    }
                } else if (r == 0U && collar_amp == 0.0F) {
                    mod += 0.12F * std::cos(angle * 4.0F);
                }
                // Give the cap a shallow rounded ridge without another mesh,
                // material or draw. Keep the underside attached to the fork.
                const float cap = exposed ? snow * std::min(.046F, radius * .36F) *
                    glm::smoothstep(.08F,.88F,radial.y) : 0.F;
                glm::vec3 pos = points[r] + radial * (radius * mod) + glm::vec3(0, cap, 0);
                if (planted && r == 0U) {
                    // Sink the entire open base even on leaning trunks. Retain
                    // some slope for near-horizontal shoots to avoid folding
                    // opposite vertices onto each other in the soil plane.
                    const float inset = std::clamp(.13F*radius,.003F,.045F);
                    pos.y = points.front().y - inset - .24F*(1.F-radial.y)*radius;
                }
                const glm::vec3 d_theta = -frame_u * sn + frame_v * c;
                auto normal = tapered ? safe_normalize(radial + tangent * slope, radial) : radial;
                if (collar.strength > 0.F && accum_length < 3.2F*(collar.radius+radii.front())) {
                    const auto offset = pos-points.front();
                    const auto outward = offset-collar.parent_tangent*glm::dot(offset,collar.parent_tangent);
                    const float band = std::max(.001F,radii.front()*1.65F);
                    const float near = 1.F-glm::smoothstep(0.F,band,glm::length(outward)-collar.radius);
                    const auto parent_normal = safe_normalize(outward,normal);
                    const float blend = near*collar.strength;
                    pos += radial*(radius*.21F*blend);
                    normal = safe_normalize(glm::mix(normal,parent_normal,blend*.79F),normal);
                }
                const glm::vec4 tan = compute_tangent_from_normal(normal, d_theta);
                static_cast<void>(add_vertex(pos, normal, glm::vec2(u_origin + u_norm * u_span, v_coord), tan));
            }
        }

        for (std::size_t r = 0U; r + 1U < rings; ++r) {
            const std::uint32_t row0 = base_vertex + static_cast<std::uint32_t>(r * ring_stride);
            const std::uint32_t row1 = row0 + static_cast<std::uint32_t>(ring_stride);
            for (std::uint32_t s = 0U; s < ring_segments; ++s) {
                const std::uint32_t a = row0 + s;
                const std::uint32_t b = row0 + s + 1U;
                const std::uint32_t c = row1 + s;
                const std::uint32_t d = row1 + s + 1U;
                add_triangle_ccw(a, b, d);
                add_triangle_ccw(a, d, c);
            }
        }

        // Tip cap so open tube ends never reveal hollow backfaces from above
        const std::size_t last_ring = rings - 1U;
        const std::uint32_t top_row = base_vertex + static_cast<std::uint32_t>(last_ring * ring_stride);
        const glm::vec3 tip_pos = cone ? points.back() : points.back() + prev_tangent * (radii.back() * 0.72F);
        const std::uint32_t tip_idx = add_vertex(
            tip_pos,
            prev_tangent,
            glm::vec2(u_origin + 0.5F * u_span, accum_length * uv_scale_v + 0.05F),
            compute_tangent_from_normal(prev_tangent, frame_u));
        for (std::uint32_t s = 0U; s < ring_segments; ++s) {
            add_triangle_ccw(top_row + s, top_row + s + 1U, tip_idx);
        }
    }

    void append_ovoid(
        const glm::vec3 base_pos,
        const glm::vec3 axis_dir,
        const float length,
        const float radius,
        const std::uint32_t steps,
        const std::uint32_t ring_segments,
        const float uv_scale) {
        const std::uint32_t n = std::max(3U, steps);
        const glm::vec3 dir = safe_normalize(axis_dir, glm::vec3(0.0F, 1.0F, 0.0F));
        std::vector<glm::vec3> pts(static_cast<std::size_t>(n) + 1U);
        std::vector<float> rads(static_cast<std::size_t>(n) + 1U);
        for (std::uint32_t i = 0U; i <= n; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(n);
            pts[i] = base_pos + dir * (length * t);
            const float profile = std::sin(t * kPi);
            rads[i] = std::max(radius * 0.15F, radius * std::pow(profile, 0.65F));
        }
        append_tube_strip(pts, rads, ring_segments, uv_scale);
    }

    void append_draped_sprig_card(
        const glm::vec3 stem_base,
        const glm::vec3 axis_u_in,
        const glm::vec3 axis_v_in,
        const float half_width,
        const float length,
        const float arch_camber,
        const float gravity_droop,
        const float lateral_cup,
        const glm::vec3 lobe_center,
        const float spherize_weight,
        const std::uint32_t cols,
        const std::uint32_t rows,
        const AtlasTileUv& tile_uv,
        bool gravity_in_world,
        std::span<const SprigProfile::Width> profile) {
        const std::uint32_t nc = std::max(1U, cols);
        const std::uint32_t nr = std::max(1U, rows);
        const std::uint32_t stride = nc + 1U;

        const glm::vec3 axis_v = safe_normalize(axis_v_in, glm::vec3(0.0F, 1.0F, 0.0F));
        glm::vec3 axis_u = safe_normalize(axis_u_in - axis_v * glm::dot(axis_u_in, axis_v), glm::vec3(1.0F, 0.0F, 0.0F));
        glm::vec3 face_n = safe_normalize(glm::cross(axis_u, axis_v), glm::vec3(0.0F, 1.0F, 0.0F));
        // Align front face outward from canopy lobe center so exterior shading uses front faces
        const glm::vec3 mid_approx = stem_base + axis_v * (length * 0.5F);
        const glm::vec3 outward_approx = safe_normalize(mid_approx - lobe_center, glm::vec3(0.0F, 1.0F, 0.0F));
        if (glm::dot(face_n, outward_approx) < 0.0F) {
            axis_u = -axis_u;
            face_n = -face_n;
        }

        // Turn the whole shoot towards gravity, then distribute the arch
        // along equal-length chords. Adding vertical displacement to each
        // row used to stretch hanging leaves and collapse ascending ones.
        auto along = axis_v;
        float curvature = 0.F;
        if (gravity_in_world) {
            const float inv_length = 1.F/std::max(.001F,length);
            const auto down = glm::vec3(0,-1,0)+axis_v*axis_v.y;
            along = safe_normalize(axis_v+down*(gravity_droop*inv_length),axis_v);
            axis_u = safe_normalize(axis_u-(axis_v+along)*
                (glm::dot(axis_u,along)/(1.F+glm::dot(axis_v,along))),axis_u);
            face_n = glm::cross(axis_u,along);
            curvature = std::clamp((kPi*arch_camber+face_n.y*gravity_droop)*inv_length,-.79F,.79F);
        }
        auto spine = stem_base;
        const std::uint32_t base_v = static_cast<std::uint32_t>(vertices.size());
        for (std::uint32_t j = 0U; j <= nr; ++j) {
            const float tv = static_cast<float>(j) / static_cast<float>(nr);
            const float env_u = gravity_in_world ? 1.F :
                0.56F + 0.44F * std::sin(std::clamp(0.10F + 0.86F * tv, 0.0F, 1.0F) * kPi);
            if (gravity_in_world && j) {
                const float mid = tv-.5F/float(nr);
                spine += safe_normalize(along+face_n*(curvature*(1.F-2.F*mid)),along)*(length/float(nr));
            }
            const float arch = std::sin(tv*kPi)*arch_camber, fall = tv*tv*gravity_droop;
            const float lift = kPi*std::cos(tv*kPi)*arch_camber, drop = 2.F*tv*gravity_droop;
            // V1 stores droop in the local normal direction. Keep its scalar
            // evaluation order for identical meshes on a legacy re-export.
            const auto tangent = gravity_in_world ? along + face_n*(curvature*(1.F-2.F*tv)) :
                axis_v + face_n*((lift-drop)/std::max(.05F,length));
            const auto spine_tan = safe_normalize(tangent,axis_v);

            for (std::uint32_t i = 0U; i <= nc; ++i) {
                float tu = static_cast<float>(i) / static_cast<float>(nc);
                const float full = tu * 2.0F - 1.0F;
                float su = full;
                if (!profile.empty()) {
                    // Slide on the existing fold. A pure UV crop would stretch
                    // the shoot, and re-evaluating the parabola would flatten it.
                    su *= profile[j][full > 0 ? 1 : 0];
                    tu = .5F*(1.F+su);
                }
                const float cup = -lateral_cup * full * su * (gravity_in_world ?
                    (nc > 1 ? .66F+.34F*std::sin(tv*kPi) : 0.F) : 0.4F + 0.6F * std::sin(tv * kPi));
                auto pos =
                    stem_base +
                    axis_v * (tv * length) +
                    axis_u * (su * half_width * env_u);
                if (gravity_in_world) {
                    pos = spine + axis_u * (su * half_width) + face_n * cup;
                } else {
                    pos += face_n * ((arch - fall) + cup);
                }
                const glm::vec3 lateral_tan = safe_normalize(
                    axis_u + face_n * (-2.0F * su * lateral_cup / std::max(0.04F, half_width)),
                    axis_u);
                const glm::vec3 sheet_n = safe_normalize(glm::cross(lateral_tan, spine_tan), face_n);
                glm::vec3 sph_n = safe_normalize(pos - lobe_center, glm::vec3(0.0F, 1.0F, 0.0F));
                // Keep spherical puff normals in the card's front hemisphere so two-sided shading never flips dark.
                if (gravity_in_world) {
                    // Use a continuous hemisphere projection across the
                    // entire blade, including its backlit silhouette.
                    sph_n = outward_approx - sheet_n*std::min(0.F,glm::dot(outward_approx,sheet_n));
                } else if (glm::dot(sph_n, sheet_n) < 0.0F) {
                    sph_n = -sph_n;
                }
                const float safe_sph = std::min(std::clamp(spherize_weight, 0.0F, 1.0F), 0.50F);
                const glm::vec3 final_n = safe_normalize(
                    glm::mix(sheet_n, sph_n, safe_sph),
                    sheet_n);
                const glm::vec2 uv{
                    tile_uv.u0 + (tile_uv.u1 - tile_uv.u0) * tu,
                    tile_uv.v_base + (tile_uv.v_tip - tile_uv.v_base) * tv,
                };
                static_cast<void>(add_vertex(pos, final_n, uv, compute_tangent_from_normal(final_n, lateral_tan)));
            }
        }

        for (std::uint32_t j = 0U; j < nr; ++j) {
            for (std::uint32_t i = 0U; i < nc; ++i) {
                const std::uint32_t a = base_v + j * stride + i;
                const std::uint32_t b = a + 1U;
                const std::uint32_t c = a + stride;
                const std::uint32_t d = c + 1U;
                add_triangle_ccw(a, b, d);
                add_triangle_ccw(a, d, c);
            }
        }
    }

    void append_curved_ribbon(
        const std::span<const glm::vec3> spine_pts,
        const std::span<const glm::vec3> side_dirs,
        const std::span<const float> half_widths,
        const float v_fold,
        const glm::vec3 outward_center,
        const float spherize_weight,
        const std::uint32_t width_divs,
        const AtlasTileUv& tile_uv,
        const bool continuous_frame = false) {
        if (spine_pts.size() < 2U || spine_pts.size() != side_dirs.size() ||
            spine_pts.size() != half_widths.size()) {
            return;
        }
        const std::uint32_t nw = std::max(1U, width_divs);
        const std::uint32_t stride = nw + 1U;
        const std::uint32_t base_v = static_cast<std::uint32_t>(vertices.size());

        for (std::size_t j = 0U; j < spine_pts.size(); ++j) {
            const float tv = static_cast<float>(j) / static_cast<float>(spine_pts.size() - 1U);
            const glm::vec3 spine_tan = (j == 0U)
                ? safe_normalize(spine_pts[1] - spine_pts[0], glm::vec3(0.0F, 1.0F, 0.0F))
                : ((j + 1U == spine_pts.size())
                    ? safe_normalize(spine_pts[j] - spine_pts[j - 1U], glm::vec3(0.0F, 1.0F, 0.0F))
                    : safe_normalize(spine_pts[j + 1U] - spine_pts[j - 1U], glm::vec3(0.0F, 1.0F, 0.0F)));
            const glm::vec3 side = safe_normalize(
                side_dirs[j] - spine_tan * glm::dot(side_dirs[j], spine_tan),
                glm::vec3(1.0F, 0.0F, 0.0F));
            glm::vec3 face_up = safe_normalize(glm::cross(side, spine_tan), glm::vec3(0.0F, 1.0F, 0.0F));
            if (!continuous_frame && face_up.y < -0.15F) {
                face_up = -face_up;
            }
            const float hw = std::max(0.002F, half_widths[j]);

            for (std::uint32_t i = 0U; i <= nw; ++i) {
                const float tu = static_cast<float>(i) / static_cast<float>(nw);
                const float su = tu * 2.0F - 1.0F;
                const float lift = std::abs(su) * v_fold * hw;
                const glm::vec3 pos = spine_pts[j] + side * (su * hw) + face_up * lift;
                const glm::vec3 local_n = safe_normalize(
                    face_up + side * (-su * 0.25F),
                    face_up);
                const glm::vec3 hemi_n = safe_normalize(
                    glm::vec3(pos.x - outward_center.x,
                              std::max(0.35F, pos.y - outward_center.y + 0.35F),
                              pos.z - outward_center.z),
                    glm::vec3(0.0F, 1.0F, 0.0F));
                const glm::vec3 final_n = safe_normalize(
                    glm::mix(local_n, hemi_n, spherize_weight),
                    hemi_n);
                const glm::vec2 uv{
                    tile_uv.u0 + (tile_uv.u1 - tile_uv.u0) * tu,
                    tile_uv.v_base + (tile_uv.v_tip - tile_uv.v_base) * tv,
                };
                static_cast<void>(add_vertex(pos, final_n, uv, compute_tangent_from_normal(final_n, side)));
            }
        }

        for (std::size_t j = 0U; j + 1U < spine_pts.size(); ++j) {
            const std::uint32_t r0 = base_v + static_cast<std::uint32_t>(j) * stride;
            const std::uint32_t r1 = r0 + stride;
            for (std::uint32_t i = 0U; i < nw; ++i) {
                const std::uint32_t a = r0 + i;
                const std::uint32_t b = a + 1U;
                const std::uint32_t c = r1 + i;
                const std::uint32_t d = c + 1U;
                add_triangle_ccw(a, b, d);
                add_triangle_ccw(a, d, c);
            }
        }
    }
};

struct FoliageClusterSpec {
    LeafSource source{};
    unsigned node{};
    bool procedural = false;
    float snow = 0.F;
    glm::vec3 center{0.0F};      // Stem attachment / cluster anchor point
    glm::vec3 lobe_center{0.0F}; // Dome/cloudlet center for spherized vertex normals
    glm::vec3 forward_dir{0.0F, 1.0F, 0.0F};
    glm::vec3 up_hint{0.0F, 1.0F, 0.0F};
    float half_extent = 0.24F;
    float length_ratio = 1.15F;
    float arch_camber = 0.06F;
    float gravity_droop = 0.05F;
    float lateral_cup = 0.05F;
    float spherize_weight = 0.65F;
    float roll_angle = 0.0F;
    glm::vec3 color_srgb{0.25F, 0.50F, 0.16F};
    glm::vec3 palette_key{};
    float ao_factor = 1.0F;
    float dryness = 0.0F;
    bool is_dry_skirt = false;
    bool is_palm_frond = false;
    bool divided_frond = false;
    bool is_ribbon_frond = false;
    bool is_sedge = false;
    float tip_twist = 0.0F;
    float side_curve = 0.0F;
    float frond_arch = 0.55F;
    std::uint32_t ribbon_segs = 5U;
    std::uint32_t card_cols = 2U;
    std::uint32_t card_rows = 2U;
    std::uint32_t tile_index = 0U;
};

struct AtlasTileStyle {
    LeafSource source{};
    glm::vec3 color_srgb{0.28F, 0.55F, 0.18F};
    float ao = 1.0F;
    float dryness = 0.0F;
    bool dry_skirt = false;
    float snow = 0.F;
};

[[nodiscard]] float evaluate_stroke_weight(
    const VegetationPaintStroke& stroke,
    const glm::vec3 point) noexcept {
    if (stroke.radius <= 1.0e-4F || stroke.strength <= 0.0F) {
        return 0.0F;
    }
    const float dist = glm::length(point - stroke.local_center);
    if (dist >= stroke.radius) {
        return 0.0F;
    }
    const float t = dist / stroke.radius;
    const float inner = 1.0F - std::clamp(stroke.falloff, 0.0F, 1.0F);
    float mask = 1.0F;
    if (t > inner && inner < 1.0F) {
        const float u = (t - inner) / (1.0F - inner);
        mask = 1.0F - (u * u * (3.0F - 2.0F * u));
    }
    return std::clamp(mask * stroke.strength, 0.0F, 1.0F);
}

struct EvaluatedClusterAppearance {
    bool pruned = false;
    glm::vec3 color_srgb{0.28F, 0.55F, 0.18F};
    float ao = 1.0F;
    float dryness = 0.0F;
};

[[nodiscard]] EvaluatedClusterAppearance evaluate_cluster_appearance(
    const VegetationRecipe& recipe,
    const glm::vec3 center,
    const float height_01,
    const float radial_01,
    const float cluster_jitter,
    const bool force_dry_skirt,
    const GrowthNode* source = nullptr,
    bool summer_reference = false) noexcept {
    EvaluatedClusterAppearance out{};
    const float h = std::clamp(height_01, 0.0F, 1.0F);
    glm::vec3 base_col = glm::mix(recipe.leaf_base_srgb, recipe.leaf_tip_srgb, h);
    float autumn = recipe.autumn_amount;
    if (recipe.graph) {
        const float pigment = std::clamp(.56F * h + .44F * cluster_jitter, 0.F, 1.F);
        switch (summer_reference ? Season::summer : recipe.graph->season) {
        case Season::spring:
            base_col = glm::mix(base_col, glm::vec3(.56F,.76F,.24F), .30F + .22F*pigment);
            autumn = 0;
            break;
        case Season::summer: autumn = 0; break;
        case Season::autumn: {
            const float response = source ? source->autumn_response : 1.F;
            base_col = glm::mix(base_col, glm::vec3(.97F,.68F,.105F), response * (.46F + .41F*h));
            autumn = response * std::clamp(.27F + .74F*cluster_jitter + .18F*autumn - .24F*h, 0.F, 1.F);
            break;
        }
        case Season::winter:
            base_col = glm::mix(base_col, glm::vec3(.17F,.28F,.26F), .34F);
            autumn = 0;
            break;
        default: break;
        }
    }
    base_col = glm::mix(base_col, recipe.leaf_autumn_srgb, std::clamp(autumn, 0.0F, 1.0F));
    float dry = std::clamp(recipe.dryness_amount, 0.0F, 1.0F);
    if (force_dry_skirt) {
        dry = std::max(dry, 0.90F);
    }
    base_col = glm::mix(base_col, recipe.leaf_dry_srgb, dry);

    // Subtle organic hue/brightness jitter per cluster
    const float jit = (cluster_jitter - 0.5F) * 2.0F * recipe.color_variation * 0.20F;
    base_col.r = std::clamp(base_col.r + jit * 0.85F, 0.02F, 0.98F);
    base_col.g = std::clamp(base_col.g + jit * 0.72F, 0.02F, 0.98F);
    base_col.b = std::clamp(base_col.b - jit * 0.42F, 0.02F, 0.98F);

    // A brush stroke should still override a node's explicit pigmentation.
    if (source) {
        const auto& p = source->pigment;
        const glm::vec3 pigment(p[0],p[1],p[2]);
        base_col = glm::mix(base_col,pigment*(.89F+cluster_jitter*.18F),source->pigment_mix) *
                   (1.F+source->tint*.52F);
    }
    // Keep pigment independent of how much sky the cluster sees.
    const float outer_ao = glm::mix(
        1.0F - 0.58F * recipe.crown_ao,
        1.0F,
        std::clamp(radial_01 * 0.72F + h * 0.34F, 0.0F, 1.0F));
    out.ao = outer_ao;

    float prune_accum = 0.0F;
    for (const auto& stroke : recipe.paint_strokes) {
        const float w = evaluate_stroke_weight(stroke, center);
        if (w <= 0.0F) {
            continue;
        }
        switch (stroke.mode) {
        case VegetationPaintMode::tint:
            base_col = glm::mix(base_col, stroke.tint_srgb, w);
            break;
        case VegetationPaintMode::autumn:
            base_col = glm::mix(base_col, recipe.leaf_autumn_srgb, w);
            break;
        case VegetationPaintMode::dry:
            base_col = glm::mix(base_col, recipe.leaf_dry_srgb, w);
            dry = std::max(dry, w);
            break;
        case VegetationPaintMode::prune_bare:
            prune_accum = std::min(1.0F, prune_accum + w);
            break;
        }
    }

    if (prune_accum >= 0.5F) {
        out.pruned = true;
    }
    out.color_srgb = glm::clamp(base_col, glm::vec3(0.02F), glm::vec3(0.98F));
    out.dryness = dry;
    return out;
}

template <std::size_t MaxTiles>
void build_tile_palette(
    std::vector<FoliageClusterSpec>& clusters,
    std::array<AtlasTileStyle, MaxTiles>& out_tiles, std::size_t limit = MaxTiles) {
    if (clusters.empty()) {
        for (std::size_t i = 0U; i < MaxTiles; ++i) {
            out_tiles[i] = AtlasTileStyle{};
        }
        return;
    }

    const auto style_dist_sq = [](const FoliageClusterSpec& a, const FoliageClusterSpec& b) noexcept {
        const glm::vec3 d = a.procedural ? a.palette_key - b.palette_key : a.color_srgb - b.color_srgb;
        const float dd = a.dryness - b.dryness;
        const float da = a.ao_factor - b.ao_factor;
        const float sd = (a.is_dry_skirt != b.is_dry_skirt) ? 2.5F : 0.0F;
        const float snow = a.snow - b.snow;
        // A leaf and a needle can have identical pigmentation. Reserve a
        // tile for each shape before refining its colour distribution.
        return glm::dot(d, d) + dd * dd * 0.65F + da * da * 0.35F + sd +
               snow * snow + (a.source == b.source ? 0.F : 16.F);
    };

    std::array<std::size_t, MaxTiles> chosen_indices{};
    std::size_t chosen_count = 0U;
    std::vector<float> min_dist_sq(clusters.size(), std::numeric_limits<float>::max());

    chosen_indices[chosen_count++] = 0U;
    for (std::size_t c = 0U; c < clusters.size(); ++c) {
        min_dist_sq[c] = style_dist_sq(clusters[c], clusters[0U]);
    }

    while (chosen_count < std::min(MaxTiles,limit) && chosen_count < clusters.size()) {
        std::size_t best_idx = 0U;
        float best_d2 = -1.0F;
        for (std::size_t c = 0U; c < clusters.size(); ++c) {
            if (min_dist_sq[c] > best_d2) {
                best_d2 = min_dist_sq[c];
                best_idx = c;
            }
        }
        if (best_d2 <= 1.0e-5F) {
            break;
        }
        chosen_indices[chosen_count++] = best_idx;
        const FoliageClusterSpec& picked = clusters[best_idx];
        for (std::size_t c = 0U; c < clusters.size(); ++c) {
            const float d2 = style_dist_sq(clusters[c], picked);
            if (d2 < min_dist_sq[c]) {
                min_dist_sq[c] = d2;
            }
        }
    }

    for (std::size_t t = 0U; t < MaxTiles; ++t) {
        const auto& src = clusters[chosen_indices.at(t % chosen_count)];
        out_tiles[t] = AtlasTileStyle{
            .source = src.source,
            .color_srgb = src.color_srgb,
            .ao = src.ao_factor,
            .dryness = src.dryness,
            .dry_skirt = src.is_dry_skirt,
            .snow = src.snow,
        };
    }

    for (auto& cluster : clusters) {
        std::uint32_t best_tile = 0U;
        float best_d2 = std::numeric_limits<float>::max();
        for (std::uint32_t t = 0U; t < static_cast<std::uint32_t>(chosen_count); ++t) {
            const float d2 = style_dist_sq(cluster, clusters[chosen_indices[t]]);
            if (d2 < best_d2) {
                best_d2 = d2;
                best_tile = t;
            }
        }
        cluster.tile_index = best_tile;
    }
}

// Measure the occupied half-width on both sides of the midrib. Only the
// outside span of a wing needs to cover transparent space. Keep the original
// UV to world scale so cutting away empty corners never stretches the leaf.
struct FrondProfile {
    static constexpr unsigned samples = 48;
    std::array<std::array<float,samples>,2> extent{};

    void measure(const IconRgbaImage& image, unsigned tile, float cutoff) {
        const auto uv = tile_uv_bounds(tile,image.width,true);
        const float size = float(image.width);
        const auto x0 = unsigned(uv.u0*size), x1 = unsigned(uv.u1*size);
        const auto y0 = unsigned((1.F-uv.v_tip)*size), y1 = unsigned((1.F-uv.v_base)*size);
        const auto threshold = to_unorm8(cutoff*.5F);
        for (unsigned y = y0; y < y1; ++y) {
            const float v = (float(y-y0)+.5F)/float(y1-y0)*2.F-1.F;
            const float reach = std::min(1.F,std::abs(v)+.025F+4.F/float(y1-y0));
            auto& bins = extent[v > 0.F ? 0 : 1];
            for (unsigned x = x0; x < x1; ++x) {
                if (image.pixels[(std::size_t(y)*image.width+x)*4+3] < threshold) continue;
                auto& bin = bins[(x-x0)*samples/(x1-x0)];
                bin = std::max(bin,reach);
            }
        }
    }

    [[nodiscard]] float width(unsigned side, float begin, float end) const {
        const auto lo = unsigned(std::clamp(begin,0.F,1.F)*samples);
        const auto hi = std::min(samples,unsigned(std::clamp(end,0.F,1.F)*samples)+1U);
        float r = .12F;
        for (unsigned i = lo; i < hi; ++i) r = std::max(r,extent[side][i]);
        return r;
    }
};

// Split the photographed blade along its lateral veins. Each strip stays attached
// to the rachis, while the free edges can twist away from their neighbours.
void append_divided_frond_wings(
    MeshAccumulator& mesh, const FoliageClusterSpec& spec, const AtlasTileUv& tile,
    const std::span<const glm::vec3> spine, const std::span<const glm::vec3> axes,
    const std::span<const glm::vec3> sides, const std::span<const glm::vec3> ups,
    const float width, const std::uint32_t lod, const FrondProfile& profile) {
    const std::uint32_t bands = spec.procedural ? (lod == 0 ? 16U : 8U) : (lod == 0 ? 20U : 10U);
    const auto segments = static_cast<std::uint32_t>(spine.size() - 1U);
    for (std::uint32_t side = 0; side < 2U; ++side) {
        const float sign = side == 0U ? -1.0F : 1.0F;
        for (std::uint32_t band = 0; band < bands; ++band) {
            const float mid = (static_cast<float>(band) + 0.5F) / static_cast<float>(bands);
            const float phase = mid * 39.0F + spec.roll_angle * 11.0F + sign * 2.3F;
            const float twist = std::sin(phase) * 0.21F + std::sin(phase * 0.43F) * 0.14F;
            const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
            for (std::uint32_t edge = 0; edge < 2U; ++edge) {
                const float boundary = static_cast<float>(band + edge) / static_cast<float>(bands);
                // Both neighbouring strips and their swept tips must fit.
                const float step = 1.F / float(bands);
                const float limit = spec.procedural ?
                    profile.width(side,boundary-step,boundary+step+.085F) : 1.F;
                for (const float lateral : {0.0F, 0.46F*limit, limit}) {
                    // UV and geometry share the same swept boundary at the base of each lobe.
                    const float along = boundary + 0.085F * lateral * std::sin(boundary * kPi);
                    const float q = std::clamp(along, 0.0F, 1.0F) * static_cast<float>(segments);
                    const auto j = std::min(static_cast<std::uint32_t>(q), segments - 1U);
                    const float f = q - static_cast<float>(j);
                    const glm::vec3 root = glm::mix(spine[j], spine[j + 1U], f);
                    const glm::vec3 along_axis = safe_normalize(glm::mix(axes[j], axes[j + 1U], f), axes[j]);
                    const glm::vec3 outside = safe_normalize(glm::mix(sides[j], sides[j + 1U], f), sides[j]) * sign;
                    const glm::vec3 up = safe_normalize(glm::cross(outside * sign, along_axis), ups[j]);
                    const float offset = width * lateral;
                    const float curl = (spec.is_dry_skirt ? -0.59F : -0.22F) + twist;
                    const float fold = (0.42F + 2.0F * curl * lateral) + twist * (edge ? 0.45F : -0.45F);
                    const glm::vec3 point = root + outside * offset +
                        up * (offset * (0.42F + curl * lateral + twist * (edge ? 0.45F : -0.45F)));
                    const glm::vec3 normal = safe_normalize(up - outside * fold, up);
                    const glm::vec2 uv(glm::mix(tile.u0, tile.u1, along),
                        glm::mix(tile.v_base, tile.v_tip, 0.5F + sign * lateral * 0.5F));
                    static_cast<void>(mesh.add_vertex(point, normal, uv,
                                                     compute_tangent_from_normal(normal, along_axis)));
                }
            }
            for (std::uint32_t k = 0; k < 2U; ++k) {
                const auto a = first + k, b = a + 1U, c = a + 3U, d = c + 1U;
                if (side == 0U) {
                    mesh.add_triangle_ccw(a, c, b);
                    mesh.add_triangle_ccw(b, c, d);
                } else {
                    mesh.add_triangle_ccw(a, b, c);
                    mesh.add_triangle_ccw(b, d, c);
                }
            }
        }
    }
}

void append_palm_frond_geometry(
    MeshAccumulator& foliage_mesh,
    const FoliageClusterSpec& spec,
    const std::uint32_t lod,
    const std::uint32_t atlas_resolution, const FrondProfile& profile) {
    const AtlasTileUv tile_uv = tile_uv_bounds(spec.tile_index, atlas_resolution, true);

    const glm::vec3 crown_up = safe_normalize(spec.up_hint, glm::vec3(0.0F, 1.0F, 0.0F));
    const glm::vec3 launch_dir = safe_normalize(spec.forward_dir, glm::vec3(1.0F, 0.1F, 0.0F));
    glm::vec3 horiz_dir = safe_normalize(launch_dir - crown_up * glm::dot(launch_dir, crown_up), glm::vec3(1.0F, 0.0F, 0.0F));
    glm::vec3 side_base = safe_normalize(glm::cross(horiz_dir, crown_up), glm::vec3(0.0F, 0.0F, 1.0F));

    const float frond_len = spec.half_extent * 2.0F * spec.length_ratio;
    constexpr std::array<float, model_lod_count> width_scale{1.0F, 1.0F, 1.0F, 1.0F, 1.35F, 1.65F};
    constexpr std::array graph_width{1.F,1.035F,1.17F,1.36F,1.49F,1.59F};
    // The split pinnae lose their individual twists at LOD2. Compensate for the
    // narrower projection of a single sheet without extending the frond tips.
    constexpr std::array divided_width{1.F,1.11F,1.48F,1.99F,2.10F,2.18F};
    const auto& widths = !spec.procedural ? width_scale : spec.divided_frond ? divided_width : graph_width;
    const float max_half_w = spec.half_extent * 0.42F * widths[lod];
    constexpr std::array<std::uint32_t, model_lod_count> segment_counts{11, 7, 5, 3, 2, 2};
    constexpr std::array graph_segments{12U, 5U, 4U, 3U, 2U, 1U};
    const auto segs = spec.procedural ? std::min(spec.ribbon_segs, graph_segments[lod]) : segment_counts[lod];
    const bool detailed_profile = (lod <= 1U);

    // Evaluate centerline curve: ballistic launch along launch_dir transitioning into gravity droop
    const float droop_strength = spec.frond_arch * (spec.is_dry_skirt ? 1.55F : 1.0F);
    std::vector<glm::vec3> spine_pts(static_cast<std::size_t>(segs) + 1U);
    std::vector<glm::vec3> spine_tan(static_cast<std::size_t>(segs) + 1U);
    std::vector<glm::vec3> side_dirs(static_cast<std::size_t>(segs) + 1U);
    std::vector<glm::vec3> up_dirs(static_cast<std::size_t>(segs) + 1U);

    for (std::uint32_t i = 0U; i <= segs; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(segs);
        const float arc_drop = droop_strength * frond_len * (0.44F * t * t + 0.14F * t * t * t);
        spine_pts[i] = spec.center + launch_dir * (frond_len * t) - crown_up * arc_drop;
        const glm::vec3 d_t = launch_dir - crown_up * (droop_strength * (0.88F * t + 0.42F * t * t));
        spine_tan[i] = safe_normalize(d_t, launch_dir);

        const float twist = spec.roll_angle * std::sin(t * kPi * 0.85F);
        const float ct = std::cos(twist);
        const float st = std::sin(twist);
        const glm::vec3 raw_up = safe_normalize(glm::cross(side_base, spine_tan[i]), crown_up);
        const glm::vec3 twisted_side = safe_normalize(side_base * ct + raw_up * st, side_base);
        const glm::vec3 ortho_side = safe_normalize(
            twisted_side - spine_tan[i] * glm::dot(twisted_side, spine_tan[i]),
            side_base);
        side_dirs[i] = ortho_side;
        up_dirs[i] = safe_normalize(glm::cross(ortho_side, spine_tan[i]), crown_up);
    }

    const auto frond_uv = [&](const float t_along, const float s_lat) noexcept {
        return glm::vec2(
            tile_uv.u0 + (tile_uv.u1 - tile_uv.u0) * t_along,
            tile_uv.v_base + (tile_uv.v_tip - tile_uv.v_base) * s_lat);
    };

    const auto spherized_normal = [&](const glm::vec3 pos, const glm::vec3 local_n) noexcept {
        glm::vec3 out = safe_normalize(pos - spec.lobe_center, crown_up);
        if (glm::dot(out, local_n) < 0.0F) {
            out = -out;
        }
        return safe_normalize(glm::mix(local_n, out, std::min(spec.spherize_weight, 0.50F)), local_n);
    };

    if (spec.divided_frond && detailed_profile) {
        append_divided_frond_wings(foliage_mesh, spec, tile_uv, spine_pts, spine_tan, side_dirs, up_dirs,
                                  max_half_w, lod, profile);
    } else {
        // Articulated V-dihedral pinnate wing surface
        const std::uint32_t cross_pts = detailed_profile ? 5U : 3U;
        const std::uint32_t base_v = static_cast<std::uint32_t>(foliage_mesh.vertices.size());

        for (std::uint32_t i = 0U; i <= segs; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segs);
            const float env = (t < 0.08F)
                ? (0.14F + 0.86F * (t / 0.08F))
                : std::max(0.06F, std::sin(std::pow((t - 0.04F) / 0.96F, 0.82F) * kPi));
            // With a single segment both samples would land on the narrow
            // endpoints. Let the cutout texture carry the silhouette here.
            const float w = spec.divided_frond || segs == 1 ? max_half_w : max_half_w * env;
            const float mid_lift = w * (spec.is_dry_skirt ? 0.08F : 0.22F) * (1.0F - 0.35F * t);
            const float edge_drop = w * (spec.is_dry_skirt ? 0.26F : 0.14F) * (0.25F + 0.75F * t);

            const glm::vec3 c_pos = spine_pts[i];
            const glm::vec3 s_dir = side_dirs[i];
            const glm::vec3 u_dir = up_dirs[i];
            const glm::vec3 tang_along = spine_tan[i];
            const float step = 1.F / float(segs);
            const float left = spec.procedural ? profile.width(0,t-step,t+step) : 1.F;
            const float right = spec.procedural ? profile.width(1,t-step,t+step) : 1.F;
            // A full wing keeps the original v1 operation order and exact UV
            // endpoints. Cut away empty margins without stretching the veins.
            const auto wing = [&](float offset, float lift, float width) {
                return c_pos + s_dir * (offset * width) + u_dir * (lift * width);
            };
            const auto left_uv = glm::mix(.50F,.02F,left);
            const auto right_uv = glm::mix(.50F,.98F,right);

            if (detailed_profile) {
                const std::array<glm::vec3, 5U> pts{
                    wing(-w, mid_lift - edge_drop, left),
                    wing(-w * .45F, mid_lift, left),
                    c_pos,
                    wing(w * .45F, mid_lift, right),
                    wing(w, mid_lift - edge_drop, right),
                };
                const std::array<float, 5U> slat{left_uv, glm::mix(.50F,.27F,left), .50F,
                                                 glm::mix(.50F,.73F,right), right_uv};
                const std::array<glm::vec3, 5U> n_local{
                    safe_normalize(u_dir - s_dir * 0.42F, u_dir),
                    safe_normalize(u_dir - s_dir * 0.16F, u_dir),
                    u_dir,
                    safe_normalize(u_dir + s_dir * 0.16F, u_dir),
                    safe_normalize(u_dir + s_dir * 0.42F, u_dir),
                };
                for (std::size_t k = 0U; k < 5U; ++k) {
                    const glm::vec3 nrm = spherized_normal(pts[k], n_local[k]);
                    static_cast<void>(foliage_mesh.add_vertex(
                        pts[k],
                        nrm,
                        frond_uv(t, slat[k]),
                        compute_tangent_from_normal(nrm, tang_along)));
                }
            } else {
                const std::array<glm::vec3, 3U> pts{
                    wing(-w, mid_lift - edge_drop, left),
                    c_pos,
                    wing(w, mid_lift - edge_drop, right),
                };
                const std::array<float, 3U> slat{left_uv,.50F,right_uv};
                const std::array<glm::vec3, 3U> n_local{
                    safe_normalize(u_dir - s_dir * 0.30F, u_dir),
                    u_dir,
                    safe_normalize(u_dir + s_dir * 0.30F, u_dir),
                };
                for (std::size_t k = 0U; k < 3U; ++k) {
                    const glm::vec3 nrm = spherized_normal(pts[k], n_local[k]);
                    static_cast<void>(foliage_mesh.add_vertex(
                        pts[k],
                        nrm,
                        frond_uv(t, slat[k]),
                        compute_tangent_from_normal(nrm, tang_along)));
                }
            }
        }

        for (std::uint32_t i = 0U; i < segs; ++i) {
            const std::uint32_t r0 = base_v + i * cross_pts;
            const std::uint32_t r1 = r0 + cross_pts;
            for (std::uint32_t k = 0U; k + 1U < cross_pts; ++k) {
                foliage_mesh.add_triangle_ccw(r0 + k, r0 + k + 1U, r1 + k + 1U);
                foliage_mesh.add_triangle_ccw(r0 + k, r1 + k + 1U, r1 + k);
            }
        }
    }

    // A 3D keel gives the rachis thickness up close. From LOD1 the
    // midrib on the cutout already covers its subpixel width.
    if (lod == 0 || (lod == 1 && !spec.procedural)) {
        const std::uint32_t keel_base = static_cast<std::uint32_t>(foliage_mesh.vertices.size());
        for (std::uint32_t i = 0U; i <= segs; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segs);
            const float r_thick = std::max(0.005F, 0.026F * (1.0F - 0.85F * t));
            const glm::vec3 c_pos = spine_pts[i];
            const glm::vec3 p_left = c_pos - side_dirs[i] * r_thick;
            const glm::vec3 p_bot = c_pos - up_dirs[i] * (r_thick * 1.15F);
            const glm::vec3 p_right = c_pos + side_dirs[i] * r_thick;
            static_cast<void>(foliage_mesh.add_vertex(
                p_left, -side_dirs[i], frond_uv(t, 0.485F), compute_tangent_from_normal(-side_dirs[i], spine_tan[i])));
            static_cast<void>(foliage_mesh.add_vertex(
                p_bot, -up_dirs[i], frond_uv(t, 0.50F), compute_tangent_from_normal(-up_dirs[i], spine_tan[i])));
            static_cast<void>(foliage_mesh.add_vertex(
                p_right, side_dirs[i], frond_uv(t, 0.515F), compute_tangent_from_normal(side_dirs[i], spine_tan[i])));
        }
        for (std::uint32_t i = 0U; i < segs; ++i) {
            const std::uint32_t r0 = keel_base + i * 3U;
            const std::uint32_t r1 = r0 + 3U;
            foliage_mesh.add_triangle_ccw(r0 + 0U, r1 + 1U, r0 + 1U);
            foliage_mesh.add_triangle_ccw(r0 + 0U, r1 + 0U, r1 + 1U);
            foliage_mesh.add_triangle_ccw(r0 + 1U, r1 + 2U, r0 + 2U);
            foliage_mesh.add_triangle_ccw(r0 + 1U, r1 + 1U, r1 + 2U);
        }
    }

    // 3D breakout hero pinnae plumes lifting/drooping off the main wing plane on LOD0..LOD1
    const auto breakout_count = spec.divided_frond ? 0U :
        (lod == 0U) ? (spec.procedural ? std::min(3U, segs) : 6U) : ((lod == 1U) ? (spec.procedural ? 1U : 2U) : 0U);
    for (std::uint32_t b = 0U; b < breakout_count; ++b) {
        const float bt0 = 0.20F + 0.54F * (static_cast<float>(b) / static_cast<float>(breakout_count));
        const float bt1 = std::min(0.95F, bt0 + 0.19F);
        const float side_sign = (b % 2U == 0U) ? 1.0F : -1.0F;
        const float tilt = 0.34F * side_sign;
        const std::size_t idx0 = std::min<std::size_t>(segs - 1U, static_cast<std::size_t>(bt0 * static_cast<float>(segs)));
        const std::size_t idx1 = std::min<std::size_t>(segs, idx0 + 2U);

        const glm::vec3 p0 = spine_pts[idx0];
        const glm::vec3 p1 = spine_pts[idx1];
        const glm::vec3 pm = (p0 + p1) * 0.5F + up_dirs[idx0] * 0.03F;
        const float w_flap = max_half_w * (0.72F - 0.25F * bt0);
        const glm::vec3 flap_dir = safe_normalize(side_dirs[idx0] * side_sign + up_dirs[idx0] * std::abs(tilt), side_dirs[idx0]);

        const float v_edge = side_sign > 0.0F ? 0.96F : 0.04F;
        const std::uint32_t fb = static_cast<std::uint32_t>(foliage_mesh.vertices.size());
        const auto add_fb = [&](const glm::vec3 p, const float u_t, const float s_l) {
            const glm::vec3 n = spherized_normal(p, safe_normalize(up_dirs[idx0] + side_dirs[idx0] * (0.35F * side_sign), up_dirs[idx0]));
            static_cast<void>(foliage_mesh.add_vertex(p, n, frond_uv(u_t, s_l), compute_tangent_from_normal(n, spine_tan[idx0])));
        };
        add_fb(p0, bt0, 0.50F);
        add_fb(p0 + flap_dir * w_flap - crown_up * (w_flap * 0.16F), bt0, v_edge);
        add_fb(pm, (bt0 + bt1) * 0.5F, 0.50F);
        add_fb(pm + flap_dir * (w_flap * 1.05F) - crown_up * (w_flap * 0.20F), (bt0 + bt1) * 0.5F, v_edge);
        add_fb(p1, bt1, 0.50F);
        add_fb(p1 + flap_dir * (w_flap * 0.85F) - crown_up * (w_flap * 0.18F), bt1, v_edge);

        if (side_sign > 0.0F) {
            foliage_mesh.add_triangle_ccw(fb + 0U, fb + 1U, fb + 3U);
            foliage_mesh.add_triangle_ccw(fb + 0U, fb + 3U, fb + 2U);
            foliage_mesh.add_triangle_ccw(fb + 2U, fb + 3U, fb + 5U);
            foliage_mesh.add_triangle_ccw(fb + 2U, fb + 5U, fb + 4U);
        } else {
            foliage_mesh.add_triangle_ccw(fb + 0U, fb + 3U, fb + 1U);
            foliage_mesh.add_triangle_ccw(fb + 0U, fb + 2U, fb + 3U);
            foliage_mesh.add_triangle_ccw(fb + 2U, fb + 5U, fb + 3U);
            foliage_mesh.add_triangle_ccw(fb + 2U, fb + 4U, fb + 5U);
        }
    }
}

// A pair of pole fans and wrapped rings. The last vertex of each ring only
// splits UVs. Zero-radius rings at either pole would produce collapsed faces.
void append_fruit_geometry(MeshAccumulator& mesh, const FoliageClusterSpec& c,
                           const AtlasTileUv& uv, unsigned lod) {
    const auto axis = c.forward_dir;
    const auto hint = std::abs(axis.x) < .9F ? glm::vec3(1,0,0) : glm::vec3(0,0,1);
    const auto x = glm::normalize(glm::cross(hint,axis));
    const auto z = glm::cross(axis,x);
    const auto form = c.source.form();
    const float length = 2.F * c.half_extent * c.length_ratio;
    const auto rings = std::max(2U, c.card_rows >> lod);
    const auto sides = std::max(3U, c.card_cols >> lod);
    const auto shape = [&](float a) {
        const float s = std::max(std::sin(a),0.F);
        switch (form) {
        case FruitForm::coconut: return s * (1.F + .21F * std::cos(a));
        case FruitForm::cone: return s * (1.F + .48F * std::cos(a));
        case FruitForm::catkin: return std::sqrt(s);
        default: return s;
        }
    };
    const auto add = [&](glm::vec3 p, glm::vec3 normal, glm::vec3 tangent, float u, float t) {
        return mesh.add_vertex(p,normal,{glm::mix(uv.u0,uv.u1,u),glm::mix(uv.v_base,uv.v_tip,t)},
                               compute_tangent_from_normal(normal,tangent));
    };
    const auto lo = add(c.center, -axis, x, .5F, 0.F);
    const auto hi = add(c.center + axis*length, axis, x, .5F, 1.F);
    for (unsigned i = 1; i < rings; ++i) {
        const float a = kPi * float(i) / float(rings);
        const float t = .5F - .5F*std::cos(a);
        const float slope = (shape(a+.005F) - shape(a-.005F)) * c.half_extent /
                            (.005F*length*std::sin(a));
        const auto first = static_cast<unsigned>(mesh.vertices.size());
        for (unsigned j = 0; j <= sides; ++j) {
            const float u = float(j)/float(sides);
            const float angle = (j == sides ? 0.F : kTwoPi*u) + c.roll_angle;
            const auto radial = x*std::cos(angle) + z*std::sin(angle);
            const float ridge = form == FruitForm::coconut ? 1.F+.078F*std::cos(3.F*angle) : 1.F;
            const auto normal = safe_normalize(radial-axis*slope,radial);
            add(c.center + axis*(length*t) + radial*(shape(a)*c.half_extent*ridge),
                normal,glm::cross(axis,radial),u,t);
            if (!j) continue;
            const auto b = first+j;
            if (i == 1) mesh.add_triangle_ccw(lo,b,b-1);
            else {
                const auto prev = b - sides - 1;
                mesh.add_triangle_ccw(prev-1,prev,b);
                mesh.add_triangle_ccw(prev-1,b,b-1);
            }
            if (i + 1 == rings) mesh.add_triangle_ccw(b-1,b,hi);
        }
    }
}

// The stalk and the velvet head occupy different bands of one atlas tile.
// Wrapping the surface keeps the spike visible edge-on without another draw.
void append_cattail(MeshAccumulator& mesh, const FoliageClusterSpec& c, const AtlasTileUv& uv,
                    std::span<const glm::vec3> path, unsigned lod) {
    const auto segments = unsigned(path.size()-1);
    const auto sides = std::max(3U,c.card_cols >> lod);
    const auto neck = .765F + .052F*std::sin(c.roll_angle*4.F);
    const auto width = c.half_extent * .245F * c.source.scale;
    const auto point = [&](float t) {
        const float scaled = t*float(segments);
        const auto i = std::min(unsigned(scaled),segments-1);
        return glm::mix(path[i],path[i+1],scaled-float(i));
    };
    const auto axis = safe_normalize(path.back()-point(neck),c.forward_dir);
    const auto hint = std::abs(axis.x) < .9F ? glm::vec3(1,0,0) : glm::vec3(0,0,1);
    const auto x = glm::normalize(glm::cross(hint,axis)), z = glm::cross(axis,x);
    const auto add = [&](glm::vec3 p, glm::vec3 normal, glm::vec3 tangent, float u, float t) {
        return mesh.add_vertex(p,normal,{glm::mix(uv.u0,uv.u1,u),glm::mix(uv.v_base,uv.v_tip,t)},
                               compute_tangent_from_normal(normal,tangent));
    };
    const auto ring = [&](float t, float r, float v, float slope) {
        const auto center = point(t);
        const auto first = unsigned(mesh.vertices.size());
        for (unsigned j=0; j<=sides; ++j) {
            const float u = float(j)/float(sides);
            const float a = j == sides ? 0.F : kTwoPi*u;
            const auto radial = x*std::cos(a)+z*std::sin(a);
            add(center+r*radial,glm::normalize(radial+axis*slope),glm::cross(axis,radial),u,v);
            if (!j || t == 0.F) continue;
            const auto b = first+j, a0 = b-sides-2U;
            mesh.add_triangle_ccw(a0,a0+1,b);
            mesh.add_triangle_ccw(a0,b,b-1);
        }
    };
    for (unsigned k=0; k<=segments; ++k) {
        const float t = float(k)/float(segments);
        ring(neck*t,c.half_extent*(.102F-.057F*t),t*.49F,0);
    }
    ring(neck+.008F,width*.94F,.547F,-.39F);
    ring(.989F,width,.947F,.27F);
    ring(.998F,width*.68F,.981F,1.16F);
    const auto tip = add(path.back(),axis,x,.5F,1);
    for (unsigned j=0; j<sides; ++j) mesh.add_triangle_ccw(tip-sides-1+j,tip-sides+j,tip);
}

void append_foliage_cluster_geometry(
    MeshAccumulator& foliage_mesh,
    const FoliageClusterSpec& spec,
    const std::uint32_t lod,
    const std::uint32_t atlas_resolution,
    const float lod_size_boost,
    bool palm_atlas, const std::array<FrondProfile,8>& wings,
    const std::array<SprigProfile,16>& profiles) {
    if (spec.source.is_fruit()) {
        append_fruit_geometry(foliage_mesh,spec,tile_uv_bounds(spec.tile_index,atlas_resolution,palm_atlas),lod);
        return;
    }
    if (spec.is_palm_frond) {
        append_palm_frond_geometry(foliage_mesh, spec, lod, atlas_resolution, wings.at(spec.tile_index));
        return;
    }

    const AtlasTileUv tile_uv = tile_uv_bounds(spec.tile_index, atlas_resolution, false);
    const glm::vec3 fwd = safe_normalize(spec.forward_dir, glm::vec3(0.0F, 1.0F, 0.0F));
    const glm::vec3 up_h = safe_normalize(spec.up_hint, glm::vec3(0.0F, 1.0F, 0.0F));

    if (spec.is_ribbon_frond) {
        const float len = spec.half_extent * 2.0F * spec.length_ratio * (1.0F + 0.05F * static_cast<float>(lod));
        const float hw = spec.half_extent * lod_size_boost;
        const std::uint32_t segs = std::clamp(spec.ribbon_segs,1U,unsigned(max_axis_samples-1));
        glm::vec3 horiz = safe_normalize(glm::vec3(fwd.x, 0.0F, fwd.z), glm::vec3(1.0F, 0.0F, 0.0F));
        glm::vec3 side = safe_normalize(glm::cross(horiz, glm::vec3(0.0F, 1.0F, 0.0F)), glm::vec3(0.0F, 0.0F, 1.0F));
        const float ct = std::cos(spec.roll_angle);
        const float st = std::sin(spec.roll_angle);
        const glm::vec3 rolled_side = safe_normalize(side * ct + glm::vec3(0.0F, 1.0F, 0.0F) * st, side);

        std::array<glm::vec3,max_axis_samples> pts, sides;
        std::array<float,max_axis_samples> hws;
        if (spec.is_sedge) {
            // Integrate the tangent instead of clipping a parabola at soil
            // level. The sheath is upright, the unsupported tip bends most.
            // A single strip spends its triangles along the arc. Texture
            // slopes and interpolated edge normals supply the cross fold.
            const bool rooted = spec.center.y <= .0001F;
            const float arch = spec.arch_camber * kPi / len;
            const float pitch = std::asin(glm::clamp(fwd.y,-1.F,1.F));
            const float start = std::clamp(pitch + arch, rooted ? .41F : -1.5F, 1.6F);
            const float end = std::clamp(pitch - arch - 2.F*spec.gravity_droop,
                                         rooted ? -.61F*start : -1.55F, 1.56F);
            const auto tangent = [&](float t) {
                const float angle = glm::mix(start,end,t*(.74F+.26F*t));
                return safe_normalize(horiz*std::cos(angle) + glm::vec3(0,std::sin(angle),0) +
                                      side*(spec.side_curve*2.F*t),fwd);
            };
            const float step = 1.F / float(segs);
            pts[0] = spec.center;
            if (rooted) pts[0].y -= .026F*len;
            for (unsigned i=0; i<=segs; ++i) {
                const float t = float(i)*step;
                if (i) pts[i] = pts[i-1] + tangent(t-.5F*step)*(len*step);
                const float twist = spec.roll_angle*(rooted ? .29F+.71F*t : 1.F) + .6F*spec.tip_twist*t*t;
                sides[i] = side*std::cos(twist) + glm::cross(tangent(t),side)*std::sin(twist);
                hws[i] = hw*(1.F-.18F*t*t);
            }
            if (spec.source.style == cattail_style) {
                append_cattail(foliage_mesh,spec,tile_uv,std::span(pts).first(segs+1U),lod);
                return;
            }
            foliage_mesh.append_curved_ribbon(std::span(pts).first(segs+1U),
                std::span(sides).first(segs+1U),std::span(hws).first(segs+1U),
                0.F,spec.lobe_center,spec.spherize_weight,1U,tile_uv,true);
            return;
        }
        for (std::uint32_t i = 0U; i <= segs; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(segs);
            const float arch = spec.arch_camber * std::sin(t * kPi);
            const float drop = spec.gravity_droop * len * (t * t);
            glm::vec3 pt = spec.center + fwd * (len * t) + glm::vec3(0.0F, arch - drop, 0.0F);
            if (i > 0U) {
                pt.y = std::max(0.015F * std::min(1.0F, t * 2.0F), pt.y);
            }
            pts[i] = pt + side * (spec.side_curve * len * t * t);
            const float twist = spec.roll_angle + spec.tip_twist * t * t;
            sides[i] = spec.tip_twist == 0.0F ? rolled_side
                : side * std::cos(twist) + glm::cross(fwd, side) * std::sin(twist);
            hws[i] = hw * (1.0F - 0.12F * t * t);
        }
        foliage_mesh.append_curved_ribbon(
            std::span(pts).first(segs+1U),
            std::span(sides).first(segs+1U),
            std::span(hws).first(segs+1U),
            spec.lateral_cup,
            spec.lobe_center,
            spec.spherize_weight,
            (lod == 0U) ? 2U : 1U,
            tile_uv);
        return;
    }

    // Draped arched botanical sprig sheet anchored at petiole base (spec.center)
    glm::vec3 right = glm::cross(fwd, up_h);
    if (glm::dot(right, right) < 1.0e-5F) {
        right = glm::cross(fwd, glm::vec3(1.0F, 0.0F, 0.0F));
    }
    right = safe_normalize(right, glm::vec3(1.0F, 0.0F, 0.0F));
    const glm::vec3 ortho_up = safe_normalize(glm::cross(right, fwd), up_h);
    const float cr = std::cos(spec.roll_angle);
    const float sr = std::sin(spec.roll_angle);
    const glm::vec3 rolled_u = safe_normalize(right * cr + ortho_up * sr, right);

    const float hw = spec.half_extent * lod_size_boost;
    const float length = spec.half_extent * 2.0F * spec.length_ratio * lod_size_boost;
    const std::uint32_t cols = (lod == 0U) ? std::max(1U, spec.card_cols) : ((lod == 1U && !spec.procedural) ? 2U : 1U);
    const unsigned rows = lod == 0 ? std::max(1U,spec.card_rows) :
        spec.procedural ? (lod == 1 ? std::min(2U,spec.card_rows) : 1U) : lod <= 2 ? 2U : 1U;

    foliage_mesh.append_draped_sprig_card(
        spec.center,
        rolled_u,
        fwd,
        hw,
        length,
        spec.arch_camber * lod_size_boost,
        spec.gravity_droop * lod_size_boost,
        spec.lateral_cup * lod_size_boost,
        spec.lobe_center,
        spec.spherize_weight,
        cols,
        rows,
        tile_uv,
        spec.procedural,
        profiles.at(spec.tile_index).strip(rows));
}

struct TileCanvas final {
    std::uint32_t w = 0U;
    std::uint32_t h = 0U;
    std::vector<float> alpha{};
    std::vector<float> height{};
    std::vector<float> ao{};
    std::vector<float> rough{};
    std::vector<glm::vec3> color{};
    // A leaf has its own curved surface. Differentiating the whole stack of
    // overlapping blades would instead bevel every alpha edge and junction.
    std::vector<glm::vec2> leaf_slope{};

    void reset(const std::uint32_t width, const std::uint32_t height_px) {
        w = width;
        h = height_px;
        const std::size_t n = static_cast<std::size_t>(w) * h;
        alpha.assign(n, 0.0F);
        height.assign(n, 0.0F);
        ao.assign(n, 1.0F);
        rough.assign(n, 0.62F);
        color.assign(n, glm::vec3(0.0F));
        leaf_slope.clear();
    }

    void stamp_pixel(
        const std::uint32_t x,
        const std::uint32_t y,
        const float cov,
        const float z_height,
        const glm::vec3 col,
        const float pixel_rough,
        const float pixel_ao,
        const bool is_leaf_shadow_caster) {
        if (cov <= 0.005F) {
            return;
        }
        const std::size_t idx = static_cast<std::size_t>(y) * w + x;
        const float old_a = alpha[idx];
        const float out_a = std::max(old_a, cov);
        if (old_a < 0.05F) {
            color[idx] = col;
            height[idx] = z_height;
            rough[idx] = pixel_rough;
            ao[idx] = pixel_ao;
            alpha[idx] = cov;
            return;
        }
        // Soft edge composite with ambient occlusion contact darkening under upper leaves
        const glm::vec3 underlying = color[idx] * (is_leaf_shadow_caster ? (1.0F - 0.16F * cov) : 1.0F);
        color[idx] = glm::mix(underlying, col, cov);
        height[idx] = std::max(height[idx] * (1.0F - 0.65F * cov), z_height);
        rough[idx] = glm::mix(rough[idx], pixel_rough, cov);
        ao[idx] = std::min(ao[idx], pixel_ao);
        alpha[idx] = out_a;
    }
};

void draw_capsule_segment_on_tile(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const glm::vec2 p0,
    const glm::vec2 p1,
    const float r0,
    const float r1,
    const glm::vec3 col0,
    const glm::vec3 col1,
    const float base_height,
    const float pixel_rough,
    const float pixel_ao,
    const glm::vec2 needle_tilt = glm::vec2(0)) {
    const float fw = static_cast<float>(canvas.w);
    const float fh = static_cast<float>(canvas.h);
    const float max_r = std::max(r0, r1) + 2.5F / std::min(fw, fh);
    const std::int32_t xmin = std::max<std::int32_t>(static_cast<std::int32_t>(gx0), static_cast<std::int32_t>(std::floor((std::min(p0.x, p1.x) - max_r) * fw)));
    const std::int32_t xmax = std::min<std::int32_t>(static_cast<std::int32_t>(gx1), static_cast<std::int32_t>(std::ceil((std::max(p0.x, p1.x) + max_r) * fw)));
    const std::int32_t ymin = std::max<std::int32_t>(static_cast<std::int32_t>(gy0), static_cast<std::int32_t>(std::floor((1.0F - std::max(p0.y, p1.y) - max_r) * fh)));
    const std::int32_t ymax = std::min<std::int32_t>(static_cast<std::int32_t>(gy1), static_cast<std::int32_t>(std::ceil((1.0F - std::min(p0.y, p1.y) + max_r) * fh)));
    if (xmax < xmin || ymax < ymin) {
        return;
    }

    const glm::vec2 ab = p1 - p0;
    const float ab_len_sq = std::max(1.0e-8F, glm::dot(ab, ab));
    const float aa_px = 1.4F / std::min(fw, fh);
    const bool needle = !canvas.leaf_slope.empty() && needle_tilt != glm::vec2(0);
    const auto across = needle ? glm::vec2(ab.y,-ab.x)/std::sqrt(ab_len_sq) : glm::vec2(0);

    for (std::int32_t py = ymin; py <= ymax; ++py) {
        const float vy = 1.0F - (static_cast<float>(py) + 0.5F) / fh;
        for (std::int32_t px = xmin; px <= xmax; ++px) {
            const float ux = (static_cast<float>(px) + 0.5F) / fw;
            const glm::vec2 ap = glm::vec2(ux, vy) - p0;
            const float t = std::clamp(glm::dot(ap, ab) / ab_len_sq, 0.0F, 1.0F);
            const glm::vec2 dvec = ap - ab * t;
            const float d = glm::length(dvec);
            const float r = r0 + (r1 - r0) * t;
            if (d > r + aa_px) {
                continue;
            }
            const float cov = needle ? std::clamp(.5F+(r-d)*fw,0.F,1.F) :
                std::clamp((r + aa_px - d) / (aa_px * 1.4F), 0.0F, 1.0F);
            const float cyl = std::sqrt(std::max(0.0F, 1.0F - std::min(1.0F, (d / std::max(1.0e-4F, r)) * (d / std::max(1.0e-4F, r)))));
            glm::vec3 c = glm::mix(col0, col1, t) * (0.76F + 0.34F * cyl);
            if (needle) {
                const auto p = std::size_t(py)*canvas.w+unsigned(px);
                const float edge = glm::dot(dvec,across)/std::max(.65F/fw,r);
                const auto slope = needle_tilt + across*(edge*.74F);
                canvas.leaf_slope[p] = glm::mix(canvas.leaf_slope[p],slope,
                    canvas.alpha[p] <= .05F ? 1.F : cov);
                c *= .96F + .123F*edge;
            }
            canvas.stamp_pixel(
                static_cast<std::uint32_t>(px),
                static_cast<std::uint32_t>(py),
                cov,
                base_height + 0.25F * cyl,
                c,
                pixel_rough,
                pixel_ao * (0.82F + 0.18F * cyl),
                false);
        }
    }
}

void draw_botanical_leaf_on_tile(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const BotanicalSpecies species,
    const glm::vec2 base_pos, // Normalized tile coords: x right [0..1], y up [0..1]
    const float angle_rad,    // 0 = straight up (+y)
    const float length,
    const float half_width,
    const float z_layer,
    const glm::vec3 blade_col,
    const glm::vec3 tip_col,
    const glm::vec3 vein_col,
    const float dryness,
    const float seed_jitter,
    const LeafSource* source = nullptr) {
    const bool grown = source != nullptr;
    const auto* outline = source && source->style == custom_leaf_style ? &source->outline : nullptr;
    const float fw = static_cast<float>(canvas.w);
    const float fh = static_cast<float>(canvas.h);
    const glm::vec2 dir(std::sin(angle_rad), std::cos(angle_rad));
    const glm::vec2 right(std::cos(angle_rad), -std::sin(angle_rad));

    const float pad = half_width * 0.35F + 0.03F;
    const glm::vec2 c0 = base_pos - dir * (length * 0.12F) - right * (half_width + pad);
    const glm::vec2 c1 = base_pos - dir * (length * 0.12F) + right * (half_width + pad);
    const glm::vec2 c2 = base_pos + dir * (length * 1.12F) - right * (half_width + pad);
    const glm::vec2 c3 = base_pos + dir * (length * 1.12F) + right * (half_width + pad);
    const float min_ux = std::min({c0.x, c1.x, c2.x, c3.x});
    const float max_ux = std::max({c0.x, c1.x, c2.x, c3.x});
    const float min_vy = std::min({c0.y, c1.y, c2.y, c3.y});
    const float max_vy = std::max({c0.y, c1.y, c2.y, c3.y});

    const std::int32_t xmin = std::max<std::int32_t>(static_cast<std::int32_t>(gx0), static_cast<std::int32_t>(std::floor(min_ux * fw)));
    const std::int32_t xmax = std::min<std::int32_t>(static_cast<std::int32_t>(gx1), static_cast<std::int32_t>(std::ceil(max_ux * fw)));
    const std::int32_t ymin = std::max<std::int32_t>(static_cast<std::int32_t>(gy0), static_cast<std::int32_t>(std::floor((1.0F - max_vy) * fh)));
    const std::int32_t ymax = std::min<std::int32_t>(static_cast<std::int32_t>(gy1), static_cast<std::int32_t>(std::ceil((1.0F - min_vy) * fh)));
    if (xmax < xmin || ymax < ymin) {
        return;
    }

    const float aa_px = grown ? std::min(.26F,.72F / std::max(1.F,fw * half_width)) :
        1.6F / std::max(24.0F, fw * std::max(0.05F, half_width));
    const unsigned tissue_seed = grown ? unsigned(seed_jitter*65535.F) : 0U;
    const float phase = seed_jitter * (2.F * kPi);
    const float roll = grown ? .57F*std::sin(phase) : 0.F;
    const float tilt = grown ? .49F*std::cos(phase*3.F) : 0.F;
    const float fold = grown ? .26F+.135F*std::cos(phase*5.F) : 0.F;
    const float asymmetry = grown ? std::sin(phase*3.F) : 0.F;
    const float shoulder = .716F+.097F*asymmetry;
    const bool narrow = half_width < .21F*length;
    const auto& tissue_map = load_botanical_texture_library().foliages[6];

    for (std::int32_t py = ymin; py <= ymax; ++py) {
        const float vy = 1.0F - (static_cast<float>(py) + 0.5F) / fh;
        for (std::int32_t px = xmin; px <= xmax; ++px) {
            const float ux = (static_cast<float>(px) + 0.5F) / fw;
            const glm::vec2 d = glm::vec2(ux, vy) - base_pos;
            const float ly = glm::dot(d, dir) / std::max(0.02F, length);
            if (ly < -0.04F || ly > 1.03F) {
                continue;
            }
            const float curve_offset = grown ? .204F*std::sin(phase*2.F)*std::sin(ly*kPi) :
                0.06F * std::sin(ly * kPi + seed_jitter * 2.0F);
            const float lx = (glm::dot(d, right) / std::max(0.015F, half_width)) - curve_offset;

            float sd = 1.0F; // <= 0 means inside leaf
            float vein_mask = 0.0F;
            float pillow = 0.0F;

            if (outline) {
                if (ly <= 0.F || ly >= 1.F) continue;
                const float side = lx < 0.F ? -1.F : 1.F;
                const float width = outline->half_width(ly,side);
                const float x = std::abs(lx);
                sd = x-width;
                const float fraction = x / std::max(.035F,width);
                const float vein = ly*float(outline->vein_pairs)+.044F*side-.46F*fraction;
                const float rib = std::exp(-std::abs(vein-std::round(vein))*19.F);
                vein_mask = std::max(std::exp(-x*29.F), .7F*rib*std::max(0.F,1.F-.62F*fraction));
                pillow = std::max(0.F, 1.F-fraction*fraction);
            } else if (grown && species == BotanicalSpecies::sugar_maple) {
                // A palmate blade has radiating ribs, with the longest
                // directed towards the apex and a notch at the petiole.
                const glm::vec2 p(lx * .46F, ly - .235F);
                const float a = std::atan2(std::abs(p.x), p.y);
                float radius = .18F;
                for (const auto rib : {glm::vec2(0,.75F),glm::vec2(.89F,.585F),glm::vec2(1.78F,.38F)}) {
                    const float da = std::abs(a - rib.x);
                    const float spike = std::max(0.F, 1.F - da * 2.04F);
                    radius = std::max(radius, glm::mix(.23F, rib.y, spike * (.77F + .23F * spike)));
                    const glm::vec2 v(std::sin(rib.x), std::cos(rib.x));
                    const glm::vec2 q(std::abs(p.x),p.y);
                    const float projected = std::clamp(glm::dot(v,q),0.F,rib.y);
                    vein_mask = std::max(vein_mask, std::exp(-glm::length(q - v*projected) * 115.F) * (1.F-projected));
                }
                radius *= (1.F + .065F * std::sin(31.F*a + seed_jitter) + .025F * std::sin(67.F*a));
                radius *= 1.F - .44F * glm::smoothstep(2.24F,3.13F,a);
                sd = 2.F * (glm::length(p) - radius);
                pillow = std::clamp(-sd * 3.F,0.F,1.F);
            } else if (species == BotanicalSpecies::sugar_maple) {
                // 5-lobed palmate maple outline anchored at sinus origin (0, 0.22)
                const float mx = lx * 0.92F;
                const float my = (ly - 0.24F) * 1.15F;
                const float r = std::sqrt(mx * mx + my * my);
                const float theta = std::atan2(mx, my); // 0 is apical lobe, +-pi is petiole base
                if (std::abs(theta) > 2.38F && ly < 0.14F) {
                    sd = 0.5F;
                } else {
                    const float cos3 = std::pow(std::max(0.0F, std::cos(theta * 2.15F)), 1.55F);
                    const float env_base = (std::abs(theta) < 1.95F) ? (0.42F + 0.54F * cos3) : 0.28F;
                    const float teeth = 0.045F * std::sin(theta * 18.0F + seed_jitter * 4.0F) * std::max(0.0F, env_base - 0.35F);
                    const float r_max = (env_base + teeth) * 0.92F;
                    sd = (r - r_max) / 0.85F;
                    // 5 radiating palmate primary ribs + secondary chevrons
                    for (const float la : {0.0F, -0.78F, 0.78F, -1.48F, 1.48F}) {
                        const glm::vec2 va(std::sin(la), std::cos(la));
                        const glm::vec2 p_loc(mx, my);
                        const float proj = std::clamp(glm::dot(p_loc, va), 0.0F, 0.78F);
                        const float dv = glm::length(p_loc - va * proj);
                        vein_mask = std::max(vein_mask, std::exp(-dv * 38.0F) * (1.0F - proj));
                    }
                    pillow = std::clamp(1.0F - (r / std::max(0.15F, r_max)), 0.0F, 1.0F);
                }
            } else if (grown && species == BotanicalSpecies::ancient_oak) {
                if (ly <= 0.F || ly >= 1.F) continue;
                const float side = lx < 0.F ? -1.F : 1.F;
                const float rib = ly*(5.15F+.22F*seed_jitter) - .51F*std::abs(lx)
                                + side*(.12F+.065F*std::sin(phase));
                const float bulge = std::pow(std::max(0.F,.5F+.5F*std::cos(2.F*kPi*rib)),.32F);
                const float width = std::pow(std::max(0.F,std::sin(kPi*ly)),.44F) *
                    (.71F + .47F*ly)*(.55F+.45F*bulge);
                sd = std::abs(lx)-width;
            } else if (grown && species == BotanicalSpecies::silver_birch) {
                if (ly <= 0.F || ly >= 1.F) continue;
                // The two ranks of teeth follow the secondaries. Round the
                // shoulders, then draw the point out beyond the last pair.
                const float side = lx < 0.F ? -1.F : 1.F;
                const float rib = ly*(11.F+2.F*asymmetry) + side*.16F + .16F*std::sin(ly*11.F+phase);
                const float tooth = rib - std::floor(rib);
                const float teeth = std::min(tooth*1.21F,(1.F-tooth)*5.85F) +
                                    .23F*std::cos(6.F*kPi*tooth);
                const float dome = std::max(0.F,std::sin(kPi*std::pow(ly,narrow ? .91F : shoulder)));
                const float edge = .044F*std::sin(ly*16.F+phase*2.F+side) +
                    .047F*side*std::sin(phase)+.020F*std::sin(ly*48.F+side*phase);
                const float width = std::pow(dome,.53F+.42F*ly)*(.933F+edge+(narrow ? .016F : .113F)*teeth)
                    * (1.F-.20F*glm::smoothstep(.62F,.91F,ly));
                sd = std::abs(lx)-width;
            } else if (species == BotanicalSpecies::ancient_oak) {
                // Obovate wavy-lobed oak silhouette: 4 rounded lobes per side
                const float t = std::clamp(ly, 0.0F, 1.0F);
                const float base_env = std::sin(std::pow(t, 0.78F) * kPi) * (0.68F + 0.38F * t);
                const float lobe_wave = 0.72F + 0.28F * std::sin(t * kPi * 7.5F - 1.1F + seed_jitter * 0.4F);
                const float w_half = std::max(0.06F, base_env * lobe_wave);
                sd = std::abs(lx) - w_half;
                const float midrib = std::exp(-std::abs(lx) * 26.0F) * (1.0F - t * 0.3F);
                const float lat_phase = (t * 6.5F - std::abs(lx) * 1.45F);
                const float lat_dist = std::abs(lat_phase - std::round(lat_phase));
                const float lateral_v = std::exp(-lat_dist * 14.0F) * std::max(0.0F, 1.0F - std::abs(lx) / w_half) * (1.0F - t * 0.4F);
                vein_mask = std::max(midrib, lateral_v * 0.55F);
                pillow = std::max(0.0F, 1.0F - (lx * lx) / std::max(0.04F, w_half * w_half));
            } else if (species == BotanicalSpecies::arid_scrub) {
                // Small thick xerophytic obovate-elliptic leaf
                const float t = std::clamp(ly, 0.0F, 1.0F);
                const float w_half = std::max(0.04F, std::sin(std::pow(t, 0.65F) * kPi) * 0.92F);
                sd = std::abs(lx) - w_half;
                vein_mask = std::exp(-std::abs(lx) * 22.0F) * (1.0F - t * 0.35F);
                pillow = std::max(0.0F, 1.0F - (lx * lx) / std::max(0.04F, w_half * w_half));
            } else {
                // Cordate-serrate (hazel) or ovate-serrate (birch) leaf with pointed apex & herringbone veins
                const float t = std::clamp(ly, 0.0F, 1.0F);
                const float pow_t = (species == BotanicalSpecies::hazel_shrub) ? 0.62F : 0.72F;
                const float cordate_bump = (species == BotanicalSpecies::hazel_shrub)
                    ? (0.28F * std::exp(-std::pow((t - 0.14F) * 5.0F, 2.0F)))
                    : 0.0F;
                const float serrate = 0.055F * (0.5F + 0.5F * std::sin(t * 40.0F + seed_jitter * 6.0F)) *
                                      std::sin(t * kPi);
                const float w_half = std::max(0.025F, std::sin(std::pow(t, pow_t) * kPi) * 0.92F + cordate_bump + serrate);
                sd = std::abs(lx) - w_half;
                const float midrib = std::exp(-std::abs(lx) * 26.0F) * (1.0F - t * 0.25F);
                const float lat_phase = (t * 8.5F - std::abs(lx) * 1.65F);
                const float lat_dist = std::abs(lat_phase - std::round(lat_phase));
                const float lateral_v = std::exp(-lat_dist * 15.0F) * std::max(0.0F, 1.0F - std::abs(lx) / w_half) * (1.0F - t * 0.3F);
                vein_mask = std::max(midrib, lateral_v * 0.50F);
                pillow = std::max(0.0F, 1.0F - (lx * lx) / std::max(0.04F, w_half * w_half));
            }

            if (sd > aa_px) {
                continue;
            }
            if (grown) {
                const float cov = glm::smoothstep(-aa_px,aa_px,-sd);
                const float x = std::abs(lx), t = std::clamp(ly,0.F,1.F);
                const float across = std::min(1.F,x/std::max(.06F,x-sd));
                const float side = lx/std::max(.046F,x);
                const bool palmate = species == BotanicalSpecies::sugar_maple && !outline;
                const float pairs = outline ? float(outline->vein_pairs) :
                                    species == BotanicalSpecies::ancient_oak ? 5.25F : 7.3F;
                const float rank = t*pairs - x*(.79F+.76F*t+.53F*x) +
                                   side*(.078F+.12F*std::sin(phase)) + .113F*std::sin(12.F*t+phase);
                const float distance = std::abs(rank-std::round(rank));
                const float lateral = std::exp(-distance*distance*169.F) * (1.F-t*.39F) * (1.F-.46F*across);
                const float mid = std::exp(-x*(24.F+31.F*t));
                const float fork = x*11.F+rank*.55F+distance*.87F;
                const float tertiary = std::exp(-std::abs(fork-std::round(fork))*13.F)*distance;
                const float ribs = palmate ? std::max(vein_mask,.21F*lateral) :
                    std::max(mid*(1.F-.53F*t),.69F*lateral+.27F*tertiary);
                const float fluting = std::sin(rank*(2.F*kPi));
                const float rim = std::exp(-std::abs(sd)*32.F);
                const float grain = hash2d_01(px,py,tissue_seed)-.5F;
                const float mottling = smooth_value_noise_periodic(ux,vy,43,47,tissue_seed)-.5F;
                const float pores = smooth_value_noise_periodic(ux,vy,113,109,tissue_seed+107U)-.5F;
                const float age = glm::smoothstep(.25F,.49F,pores+.46F*mottling+.105F*across+.08F*asymmetry
                    + .56F*(source->weathering-.25F)) * std::min(1.F,source->weathering*4.F);
                // Reuse only the fine tissue from the studio's broad blade.
                // Follow each new midrib, leaving the edge, lobes, branching,
                // season and colour under the generator's control.
                const float v = .709F-.588F*t+.052F*asymmetry;
                const float u = .503F+side*(.014F+std::min(.284F,.58F*v)*across*.93F);
                const auto sample = sample_photo_rgba(tissue_map,u,v,false);
                const float tissue = sample.a > .98F ? std::clamp((sample.g-.405F)*2.27F,-.33F,.41F) : 0.F;
                auto color = glm::mix(blade_col,tip_col,.15F+.78F*t);
                const float ridge = std::cos(2.F*kPi*rank);
                color *= .984F+.123F*side*std::sin(phase)+.067F*across-.045F*ridge
                    + .214F*mottling+.134F*pores+.14F*grain+.86F*tissue;
                color = glm::mix(color,vein_col,std::min(1.F,ribs*source->vein_contrast));
                color += glm::vec3(.089F,.071F,.036F)*rim;
                color = glm::mix(color,glm::vec3(.48F,.302F,.103F),
                    std::min(1.F,(.45F+.71F*dryness)*age + dryness*glm::smoothstep(.75F,1.F,across)));
                const auto idx = std::size_t(py)*canvas.w+unsigned(px);
                const float roll_x = roll + source->leaf_curl*(side*(fold-.47F*across*across) +
                                     .16F*fluting*side) + .14F*mottling+.068F*grain;
                const float roll_y = tilt + source->leaf_curl*(.85F*(t-.44F) - .17F*fluting +
                                     .33F*lx*std::sin(phase*4.F)) + .145F*pores;
                const auto slope = right*roll_x+dir*roll_y;
                canvas.leaf_slope[idx] = glm::mix(canvas.leaf_slope[idx],slope,
                    canvas.alpha[idx] <= .05F ? 1.F : cov);
                const float occlusion = .71F+.25F*glm::smoothstep(0.F,.66F,t)+.037F*across;
                canvas.stamp_pixel(unsigned(px),unsigned(py),cov,z_layer+.18F*(1.F-across)+.06F*ribs,
                    color,.38F+.098F*ribs+.22F*dryness+.11F*mottling+.066F*pores-.23F*tissue,
                    occlusion,true);
                continue;
            }
            const float cov = std::clamp((aa_px - sd) / (aa_px * 1.5F), 0.0F, 1.0F);
            const float t_clamp = std::clamp(ly, 0.0F, 1.0F);
            const float edge_01 = std::clamp(-sd * 3.5F, 0.0F, 1.0F);

            glm::vec3 col = glm::mix(blade_col, tip_col, 0.35F + 0.55F * t_clamp);
            col = glm::mix(col, vein_col, std::clamp(vein_mask * 0.65F, 0.0F, 0.85F));
            // Subtle sunlit edge translucency vs dry margin browning
            if (dryness > 0.15F) {
                const float margin_dry = std::clamp((1.0F - edge_01) * dryness * 1.4F, 0.0F, 1.0F);
                col = glm::mix(col, glm::vec3(0.46F, 0.34F, 0.16F), margin_dry);
            }
            col *= (0.88F + 0.16F * pillow);
            const float leaf_rough = std::clamp(0.48F + 0.22F * vein_mask + 0.30F * dryness, 0.42F, 0.92F);
            const float leaf_ao = 0.72F + 0.28F * (0.5F * t_clamp + 0.5F * pillow);
            canvas.stamp_pixel(
                static_cast<std::uint32_t>(px),
                static_cast<std::uint32_t>(py),
                cov,
                z_layer + 0.22F * pillow + 0.10F * vein_mask,
                col,
                leaf_rough,
                leaf_ao,
                true);
        }
    }
}

// Build an asymmetric, five-petalled cup and a ring of fine stamens. Each
// flower keeps its own tangent-space tilt even when drawn on the same twig.
void draw_cherry_bloom(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                       glm::vec2 center, float radius, glm::vec3 color, Pcg32& rng) {
    const float azimuth = rng.range(-kPi,kPi);
    const float stretch = rng.range(.53F,1.F);
    const auto x_axis = glm::vec2(std::cos(azimuth),std::sin(azimuth));
    const auto y_axis = glm::vec2(-x_axis.y,x_axis.x);
    const auto tilt = y_axis*((1.F-stretch)*2.1F);
    const auto throat = color*glm::vec3(.93F,.38F,.44F);
    const auto rim = glm::mix(color,glm::vec3(1.F,.985F,.886F),rng.range(.21F,.89F));
    const float phase = rng.range(-.7F,.7F);
    const float width = float(tile.w), height = float(tile.h);
    const float reach = radius*1.17F+1.F/width;
    const auto left = std::max(int(x0),int((center.x-reach)*width));
    const auto right = std::min(int(x1),int((center.x+reach)*width));
    const auto top = std::max(int(y0),int((1.F-center.y-reach)*height));
    const auto bottom = std::min(int(y1),int((1.F-center.y+reach)*height));
    for (int y = top; y <= bottom; ++y) for (int x = left; x <= right; ++x) {
        const glm::vec2 offset = (glm::vec2((float(x)+.5F)/width,1.F-(float(y)+.5F)/height)-center)/radius;
        const glm::vec2 uv(glm::dot(offset,x_axis),glm::dot(offset,y_axis)/stretch);
        const float r = glm::length(uv);
        if (r > 1.16F) continue;
        const float a = std::atan2(uv.y,uv.x)+phase;
        const float lobe = std::cos(a*5.F);
        const float notch = .088F*glm::smoothstep(.86F,1.F,lobe);
        const float flow = .044F*std::cos(a*3.F)+.036F*std::sin(a*7.F)+.027F*std::cos(a*9.F);
        const float edge = .42F+.63F*std::sqrt(std::max(0.F,.5F+.5F*lobe))-notch+flow;
        const float coverage = glm::clamp(.5F+(edge-r)*radius*width,0.F,1.F);
        if (coverage <= .005F) continue;
        const float vein = std::cos(31.F*a+4.F*r+std::sin(26.F*a+phase));
        const float roll = .14F*std::sin(a*5.F)-.13F*vein;
        const auto col = glm::mix(throat,rim,glm::smoothstep(.06F,.84F,r)) *
                         (.95F+.063F*lobe+.043F*vein+.064F*std::sin(a*2.F));
        const auto slope = tilt + (.34F-.87F*r)*offset + roll*glm::vec2(-offset.y,offset.x);
        const auto p = std::size_t(y)*tile.w+unsigned(x);
        tile.leaf_slope[p] = glm::mix(tile.leaf_slope[p],slope,coverage);
        tile.stamp_pixel(unsigned(x),unsigned(y),coverage,.32F+.21F*r,col,.59F+.08F*vein,.76F+.21F*r,true);
    }
    const glm::vec3 pollen(.99F,.71F,.19F);
    for (unsigned j = 0; j < 12; ++j) {
        const float a = float(j)*2.39996323F;
        const auto end = center+radius*rng.range(.18F,.46F)*
            (x_axis*std::cos(a)+y_axis*(stretch*std::sin(a)));
        const float s = .017F*radius;
        const auto root = glm::mix(center,end,.36F);
        draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,root,end,s,s*.61F,
            throat,glm::vec3(1.F,.96F,.78F),.47F,.61F,.91F,tilt+x_axis*.21F);
        draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,end,glm::mix(end,root,.128F),s*2.F,s*1.91F,
            pollen,pollen*.76F,.59F,.72F,1.F,tilt+y_axis*.34F);
    }
}

// Evaluate the taper in blade coordinates. Isotropic end caps in a tall,
// narrow UV strip give every sedge the same blunt, square-cut summit.
void grow_sedge(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                const AtlasTileStyle& style, glm::vec3 tip, bool meadow, Pcg32& rng) {
    tile.leaf_slope.assign(tile.alpha.size(),glm::vec2(0));
    const unsigned count = meadow ? 3 : 2;
    const auto base = style.color_srgb;
    const glm::vec3 straw(.702F,.59F,.296F);
    for (unsigned i=0; i<count; ++i) {
        const float f = (float(i)+.5F)/float(count)-.5F;
        const float root = .5F+f*.71F+rng.range(-.048F,.048F);
        const float end = .5F+f*rng.range(.56F,1.F)+rng.range(-.056F,.056F);
        const float top = rng.range(.68F,.928F);
        const float curve = rng.range(-.134F,.134F);
        const float radius = meadow ? rng.range(.10F,.159F) : rng.range(.138F,.202F);
        const float roll = rng.range(-1.F,1.F);
        const float dry = std::min(1.F,style.dryness+(rng.next_01() < .113F ? .71F : 0.F));
        const float size = float(tile.w);
        const auto fresh = glm::mix(tip,glm::vec3(.45F,.68F,.25F),meadow ? .46F : .15F);
        const auto pigment = glm::mix(fresh,straw,dry)*rng.range(.83F,1.19F);
        const auto sheath = glm::mix(base*.67F,glm::vec3(.357F,.217F,.102F),.63F);
        for (unsigned y=y0; y<=y1; ++y) {
            const float t = (1.F-(float(y)+.5F)/float(tile.h))/top;
            if (t >= 1.F) continue;
            const float width = radius*(1.F-t*t*(.44F+.56F*t))*(1.F-.24F*std::abs(roll));
            const float center = glm::clamp(glm::mix(root,end,t)+curve*4.F*t*(1.F-t),
                                             .0625F+width,.9375F-width);
            const int left = std::max(int(x0),int((center-width)*size)-1);
            const int right = std::min(int(x1),int((center+width)*size)+1);
            const auto c = glm::mix(sheath,pigment,glm::smoothstep(.037F,.81F,t));
            for (int x=left; x<=right; ++x) {
                const float dx = (float(x)+.5F)/size-center;
                const float coverage = std::clamp(.51F+(width-std::abs(dx))*size,0.F,1.F);
                if (coverage < .01F) continue;
                const float u = std::clamp(dx/std::max(.6F/size,width),-1.F,1.F);
                const float rib = std::exp(-std::abs(u)*14.F);
                const float fiber = std::cos(21.F*u+roll*4.1F+1.4F*t);
                const float rim = glm::smoothstep(.64F,1.F,std::abs(u));
                const auto vein = glm::vec3(.154F,.119F,.047F)*std::max(rib,.62F*rim);
                const auto color = c*(.94F+.097F*u+.061F*fiber+.11F*t)+vein;
                const auto p = std::size_t(y)*tile.w+unsigned(x);
                const auto slope = glm::vec2(roll*(t-.37F)+.63F*u+.074F*fiber,curve+t*.26F);
                tile.leaf_slope[p] = glm::mix(tile.leaf_slope[p],slope,coverage);
                tile.stamp_pixel(unsigned(x),y,coverage,.24F+.11F*rib,color,
                                 .37F+.18F*dry+.09F*rim,.51F+.47F*t,true);
            }
        }
    }
}

void draw_cattail_skin(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                       const AtlasTileStyle& style, unsigned seed) {
    for (unsigned y=y0; y<=y1; ++y) {
        const float t = float(y1-y)/float(y1-y0);
        const auto stalk = glm::vec3(.436F,.429F,.145F)*(.47F+1.36F*t);
        for (unsigned x=x0; x<=x1; ++x) {
            const float grain = hash2d_01(int(x),int(y),seed);
            const float rows = std::cos((t-.5F)*float(style.source.leaflets)*2.F*kTwoPi+2.F*grain);
            const float velvet = .69F+.61F*grain+.081F*rows;
            const float head = glm::smoothstep(.493F,.528F,t);
            const auto pigment = glm::mix(stalk,style.color_srgb*velvet,head);
            tile.stamp_pixel(x,y,1.F,.31F+head*(.46F*grain+.078F*rows),pigment,
                             .47F+.41F*head,.65F+std::min(.35F,.74F*t),true);
        }
    }
}

// A grass panicle opens into many seed-bearing spikelets.
void grow_seed_head(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                    const AtlasTileStyle& style, bool meadow, Pcg32& rng) {
    tile.leaf_slope.assign(tile.alpha.size(),glm::vec2(0));
    const auto count = style.source.leaflets;
    const auto pigment = style.color_srgb;
    const float curvature = rng.range(-.075F,.075F);
    const float top = rng.range(.839F,.912F);
    const float neck = top-(meadow ? rng.range(.22F,.34F) : rng.range(.147F,.248F));
    const auto center = [=](float t) { return .5F+curvature*t*t; };
    const auto stalk = glm::vec3(.436F,.429F,.145F);
    const unsigned seed = unsigned(rng.next_01()*65535.F);
    for (unsigned y=y0; y<=y1; ++y) {
        const float t = 1.F-(float(y)+.5F)/float(tile.h);
        const float s = (t-neck)/(top-neck);
        if (t > top+.021F) continue;
        const bool head = !meadow && s > 0.F && s < 1.F;
        const float envelope = glm::smoothstep(0.F,.082F,std::min(s,1.F-s));
        const float width = head ? .029F + .116F*style.source.scale*envelope : .052F-.036F*t;
        const float axis = center(t);
        for (unsigned x=x0; x<=x1; ++x) {
            const float u = ((float(x)+.5F)/float(tile.w)-axis)/width;
            const float grain = hash2d_01(int(x),int(y),seed);
            const float cov = glm::clamp(.5F+(1.F-std::abs(u))*width*float(tile.w)+
                (head ? .84F*(grain-.5F) : 0.F),0.F,1.F);
            if (cov < .005F) continue;
            const float rows = std::cos(s*float(count)*kTwoPi+grain);
            const float profile = std::sqrt(std::max(0.F,1.F-u*u));
            const auto col = head ? pigment*(.64F+.35F*profile+.31F*grain+.068F*rows) :
                                    stalk*(.48F+.61F*t+.28F*profile);
            tile.leaf_slope[std::size_t(y)*tile.w+x] = {u,.18F*rows};
            tile.stamp_pixel(x,y,cov,.27F+.14F*profile,col,.59F,.67F+.29F*t,true);
        }
    }
    if (!meadow) return;
    for (unsigned i=0; i<count; ++i) {
        const float s = (float(i)+.5F)/float(count);
        const float t = glm::mix(neck,top,s);
        const float side = (i%2U) ? -1.F : 1.F;
        const auto joint = glm::vec2(center(t),t);
        const float spread = std::min(.32F,rng.range(.126F,.327F)*(1.F-.58F*s)*style.source.scale);
        const auto end = joint+glm::vec2(side*spread,rng.range(.012F,.047F)*(1.F-.49F*s));
        const auto c = glm::mix(pigment,glm::vec3(.92F,.791F,.467F),rng.range(.25F,.90F));
        const glm::vec2 tilt(side*.46F,rng.range(-.41F,.41F));
        draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,joint,end,.009F,.001F,
            stalk,c,.31F,.56F,.95F,tilt);
        draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,glm::mix(joint,end,.41F),end,.013F,.002F,
            c*.74F,c*1.06F,.38F,.52F,.92F,tilt);
    }
}

void grow_inflorescence(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                        const AtlasTileStyle& style, Pcg32& rng) {
    const auto stroke = [&](glm::vec2 a, glm::vec2 b, float ra, float rb, glm::vec3 ca, glm::vec3 cb, float h) {
        draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,a,b,ra,rb,ca,cb,h,.68F,.88F);
    };
    const auto count = style.source.leaflets;
    const auto c = style.color_srgb;
    const glm::vec3 stem(.31F,.29F,.095F);
    const glm::vec2 collar(.5F,.055F), top(rng.range(.435F,.565F),.79F);
    const auto bark = glm::vec3(.313F,.152F,.085F);
    const float bow = rng.range(-.096F,.096F);
    const auto leader = [&](float f) { return glm::mix(collar,top,f)+glm::vec2(bow*std::sin(f*kPi),0); };
    for (unsigned j=0;j<7;++j) {
        const float t = float(j)/7.F;
        stroke(leader(t),leader(t+1.F/7.F),.0081F-.0051F*t,.007F-.0051F*t,bark,bark*1.3F,.14F);
    }
    std::array<glm::vec2,64> centers{};
    const auto spurs = std::min(count,std::clamp((count+2)/3U,2U,12U));
    for (unsigned i=0; i<spurs; ++i) {
        const float v = (float(i)+rng.next_01()) / float(spurs);
        const auto joint = leader(.12F+.76F*v);
        const float sign = i % 2 == 0 ? -1.F : 1.F;
        const auto end = joint+glm::vec2(sign*rng.range(.117F,.246F)*(1.1F-.56F*v),rng.range(.053F,.142F));
        stroke(joint,end,.0043F,.0018F,bark,stem,.17F);
        for (unsigned j=i, rank=0; j<count; j+=spurs,++rank) {
            const float a = float(rank)*2.39996323F+rng.range(-.6F,.6F);
            const auto axis = glm::vec2(sign*std::cos(a),std::sin(a));
            const auto base = glm::mix(joint,end,rng.range(.44F,1.F));
            centers.at(j) = glm::clamp(base+axis*rng.range(.038F,.131F),glm::vec2(.162F),glm::vec2(.838F));
            stroke(base,centers[j],.0023F,.0014F,stem,bark*1.75F,.23F);
        }
    }
    tile.leaf_slope.assign(tile.alpha.size(),glm::vec2(0));
    for (unsigned i=0; i<count; ++i) {
        const float r = rng.range(.041F,.079F)*style.source.scale;
        const auto p = centers[i];
        const float margin = std::min({p.x,p.y,1.F-p.x,1.F-p.y})-.066F;
        draw_cherry_bloom(tile,x0,y0,x1,y1,p,std::min(r,margin*.86F),c,rng);
    }
}

void grow_leaf_spray(TileCanvas& canvas, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                     const AtlasTileStyle& style, const VegetationRecipe& r,
                     glm::vec3 tip, glm::vec3 vein, Pcg32& random) {
    const auto& source = style.source;
    const bool shaped = source.style == custom_leaf_style, willow = source.style == 19;
    const auto kind = source.style == 15 ? BotanicalSpecies::ancient_oak :
                      source.style == 16 ? BotanicalSpecies::sugar_maple : BotanicalSpecies::silver_birch;
    const unsigned count = source.leaflets;
    const float aspect = shaped ? source.outline.width_ratio * .5F :
                         willow ? .148F : source.style == 16 ? .51F : source.style == 15 ? .39F : .47F;
    const float size = std::clamp(std::sqrt(21.F/float(count)),.54F,1.62F) *
        (willow ? .211F : source.style == 15 ? .161F : source.style == 16 ? .158F : .143F);
    const auto wood = glm::mix(r.bark_color_srgb,glm::vec3(.287F,.177F,.081F),.89F);
    const auto bud = glm::mix(vein,wood,.56F);
    const auto stroke = [&](glm::vec2 a, glm::vec2 b, float ra, float rb, glm::vec3 ca, glm::vec3 cb) {
        draw_capsule_segment_on_tile(canvas,x0,y0,x1,y1,a,b,ra,rb,ca,cb,.17F,.77F,.87F);
    };
    struct Blade {
        glm::vec2 base;
        float angle, length, width;
    };
    std::array<Blade,64> blades{};
    unsigned used = 0;
    const auto attach = [&](glm::vec2 node, float angle, float length, float stalk) {
        const glm::vec2 d(std::sin(angle),std::cos(angle));
        const auto base = node + d*stalk;
        const float shank = count == 1 ? .011F : .00195F;
        const auto offset = glm::vec2(d.y,-d.x)*stalk*random.range(-.16F,.16F);
        auto from = node;
        for (unsigned j = 1; j <= 3; ++j) {
            const float t = float(j)/3.F;
            const auto to = glm::mix(node,base,t)+offset*(4.F*t*(1.F-t));
            stroke(from,to,shank*(1.09F-.35F*t),shank*(1.F-.35F*t),
                   glm::mix(bud,vein*.71F,t-.32F),glm::mix(bud,vein*.71F,t));
            from = to;
        }
        const float w = aspect*random.range(.73F,1.07F);
        // The maximum width lies between the base and the apex. Bound the
        // shoulder and the tip separately to keep them inside the UV guard.
        for (glm::length_t k : {0,1}) {
            const float room = d[k] > 0 ? .926F-base[k] : base[k]-.074F;
            const float span = std::max(std::abs(d[k]),.48F*std::abs(d[k])+w*std::abs(d[1-k])*1.16F);
            length = std::min(length,room/std::max(.04F,span));
        }
        length = std::max(.023F,length);
        blades.at(used++) = {base,angle,length,std::max(.012F,length*w)};
    };
    const glm::vec2 start(.5F,.06F);
    if (count == 1) {
        attach(start,random.range(-.045F,.045F),.74F*source.scale,.126F);
    } else {
        // Alternate real lateral shoots along an arched leader. Spacing
        // scales with the number of buds, so a dense twig still admits sky.
        const auto per_shoot = unsigned(random.range(3.02F,5.99F));
        const auto shoots = std::clamp((count+per_shoot/2U)/per_shoot,1U,std::min(count-1U,9U));
        const float bow = random.range(-.057F,.057F);
        const float drift = random.range(-.064F,.064F);
        const float apex = willow ? .71F : .777F;
        const auto main = [&](float t) {
            return glm::vec2(.5F+bow*std::sin(kPi*t)+drift*t+
                drift*.183F*std::sin(4.F*kPi*t),glm::mix(start.y,apex,t));
        };
        for (unsigned i = 0; i < 8; ++i) {
            const float a = float(i)*.125F, b = a+.125F;
            stroke(main(a),main(b),.0048F-.0036F*a,.0048F-.0036F*b,glm::mix(wood,bud,a),glm::mix(wood,bud,b));
        }
        const float side = random.next_01() < .5F ? -1.F : 1.F;
        for (unsigned i = 0; i < shoots; ++i) {
            const auto leaves = (count-1U)/shoots + unsigned(i < (count-1U)%shoots);
            const float u = (float(i)+random.range(.21F,.73F))/float(shoots);
            const float sign = (i & 1U) ? -side : side;
            const auto fork = main(.093F+u*.73F);
            const auto span = glm::vec2(sign*random.range(.171F,.278F)*(1.12F-.56F*u*u),
                                         random.range(.062F,.188F) + .031F*u);
            const float bend = sign*random.range(-.028F,.063F);
            const auto twig = [&](float t) { return fork+span*t+glm::vec2(bend,-.016F)*std::sin(t*kPi); };
            for (unsigned k = 0; k < 4; ++k) {
                const float a = float(k)*.25F, b = a+.25F;
                stroke(twig(a),twig(b),.0028F-.0017F*a,.0028F-.0017F*b,glm::mix(wood,bud,a),glm::mix(wood,bud,b));
            }
            const float heading = std::atan2(span.x,span.y);
            for (unsigned j = 0; j < leaves; ++j) {
                const bool terminal = j+1 == leaves;
                const float t = terminal ? 1.F : .11F+.76F*(float(j)+random.range(.20F,.74F))/float(leaves-1U);
                const float offset = terminal ? 0.F : sign*((j & 1U) ? -1.F : 1.F)*(1.48F-.41F*t);
                const float angle = heading+offset*(willow ? .70F : 1.F)+random.range(-.38F,.38F);
                const float length = size*source.scale*random.range(.77F,1.165F);
                attach(twig(t),angle,length,random.range(.014F,.041F));
            }
        }
        attach(main(1.F),random.range(-.37F,.37F),size*source.scale,.019F);
    }
    // Finish the wood first. A neighbouring petiole must never be drawn
    // straight across an opaque leaf on a different shoot.
    canvas.leaf_slope.assign(canvas.alpha.size(),glm::vec2(0));
    for (unsigned i = 0; i < used; ++i) {
        const auto& b = blades[i];
        const float hue = random.range(-.21F,.23F)*r.color_variation;
        const float age = random.range(.77F,1.17F);
        auto pigment = style.color_srgb*age + glm::vec3(hue,.39F*hue,-.39F*hue);
        pigment = glm::clamp(pigment,glm::vec3(.012F),glm::vec3(.97F));
        const auto fresh = glm::mix(pigment*1.14F,tip,.18F);
        const auto rib = glm::mix(fresh,vein,.53F)+glm::vec3(.21F,.136F,.128F);
        draw_botanical_leaf_on_tile(canvas,x0,y0,x1,y1,kind,b.base,b.angle,b.length,b.width,
            .26F+.24F*b.base.y,pigment*.85F,fresh,rib,style.dryness,random.next_01(),&source);
    }
}

void draw_fern_frond_on_tile(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const glm::vec3 base_col,
    const glm::vec3 tip_col,
    const float dryness,
    const std::uint32_t seed) {
    // Crisp separated feathery serrated fern pinnae along arching central rachis
    const glm::vec3 rachis_col = glm::mix(base_col * 0.75F, glm::vec3(0.28F, 0.26F, 0.12F), 0.35F + 0.45F * dryness);
    const auto stem_x_at = [seed](const float t_y) {
        return 0.50F + 0.015F * std::sin(t_y * 5.0F + static_cast<float>(seed));
    };
    for (int s = 0; s < 10; ++s) {
        const float t0 = static_cast<float>(s) / 10.0F;
        const float t1 = static_cast<float>(s + 1) / 10.0F;
        const float y0 = 0.03F + 0.90F * t0;
        const float y1 = 0.03F + 0.90F * t1;
        draw_capsule_segment_on_tile(
            canvas, gx0, gy0, gx1, gy1,
            glm::vec2(stem_x_at(t0), y0),
            glm::vec2(stem_x_at(t1), y1),
            0.013F * (1.0F - 0.78F * t0),
            0.013F * (1.0F - 0.78F * t1),
            rachis_col, rachis_col, 0.30F, 0.78F, 0.75F);
    }

    constexpr int kPinnaPairs = 15;
    for (int p = 0; p < kPinnaPairs; ++p) {
        const float t = (static_cast<float>(p) + 0.35F) / static_cast<float>(kPinnaPairs);
        const float y_attach = 0.09F + 0.82F * t;
        const float env = std::sin(std::pow(t, 0.60F) * kPi * 0.95F + 0.14F);
        const float pinna_len = 0.43F * env;
        const float sweep_angle = glm::mix(1.24F, 0.46F, t); // Radians from +Y
        const float x_stem = stem_x_at(t);
        const float r_base = 0.0145F * (0.55F + 0.45F * env);
        const glm::vec3 p_col_base = glm::mix(base_col, tip_col, 0.25F + 0.50F * t);
        const glm::vec3 p_col_tip = glm::mix(
            glm::mix(tip_col, glm::vec3(0.58F, 0.72F, 0.26F), 0.25F),
            glm::vec3(0.50F, 0.40F, 0.18F),
            dryness * 0.55F);

        for (const float side : {-1.0F, 1.0F}) {
            const float jitter = (hash2d_01(p, side > 0.0F ? 1 : 2, seed) - 0.5F) * 0.06F;
            const float y_off = (side > 0.0F) ? 0.010F : 0.0F;
            const float ang = side * (sweep_angle + jitter);
            const glm::vec2 p_dir(std::sin(ang), std::cos(ang));
            const glm::vec2 p_ortho(p_dir.y, -p_dir.x);
            const glm::vec2 p_start(x_stem, y_attach + y_off);

            constexpr int kPinnaSegs = 5;
            glm::vec2 prev_pt = p_start;
            for (int k = 1; k <= kPinnaSegs; ++k) {
                const float kt0 = static_cast<float>(k - 1) / static_cast<float>(kPinnaSegs);
                const float kt1 = static_cast<float>(k) / static_cast<float>(kPinnaSegs);
                const float bow = -side * 0.022F * env * (kt1 * kt1);
                const glm::vec2 cur_pt = p_start + p_dir * (pinna_len * kt1) + p_ortho * bow;
                const float r0 = r_base * glm::mix(1.0F, 0.22F, kt0);
                const float r1 = r_base * glm::mix(1.0F, 0.22F, kt1);
                draw_capsule_segment_on_tile(
                    canvas, gx0, gy0, gx1, gy1,
                    prev_pt, cur_pt, r0, r1,
                    glm::mix(p_col_base, p_col_tip, kt0),
                    glm::mix(p_col_base, p_col_tip, kt1),
                    0.36F + 0.06F * t + 0.04F * kt1,
                    0.50F + 0.18F * dryness,
                    0.62F + 0.34F * kt1);

                // Tiny alternating pinnule serration teeth
                const float lobe_len = (0.022F + 0.026F * env) * (1.0F - 0.55F * kt0);
                const float tooth_side = (k % 2 == 0) ? 1.0F : -1.0F;
                const glm::vec2 tooth_dir = safe_normalize(glm::vec3(p_dir * 0.55F + p_ortho * (tooth_side * 0.85F), 0.0F), glm::vec3(0.0F, 1.0F, 0.0F));
                const glm::vec2 tooth_tip = prev_pt + tooth_dir * lobe_len;
                draw_capsule_segment_on_tile(
                    canvas, gx0, gy0, gx1, gy1,
                    prev_pt, tooth_tip, 0.0065F * (1.0F - 0.35F * kt0), 0.0022F,
                    glm::mix(p_col_base, p_col_tip, kt0),
                    p_col_tip,
                    0.38F + 0.06F * t,
                    0.48F + 0.18F * dryness,
                    0.70F + 0.26F * kt1);

                prev_pt = cur_pt;
            }
        }
    }

    // Slender pointed terminal apex pinna
    draw_capsule_segment_on_tile(
        canvas, gx0, gy0, gx1, gy1,
        glm::vec2(stem_x_at(0.95F), 0.89F),
        glm::vec2(stem_x_at(1.0F), 0.97F),
        0.011F, 0.0025F,
        glm::mix(base_col, tip_col, 0.75F), tip_col,
        0.44F, 0.48F + 0.16F * dryness, 0.96F);
}

void draw_reed_tile(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const glm::vec3 base_col,
    const glm::vec3 tip_col,
    const float dryness,
    const std::uint32_t tile_idx,
    const std::uint32_t seed) {
    // Cluster of wide sword-like striated cattail / sedge blades
    const int blades = 5;
    for (int b = 0; b < blades; ++b) {
        const float frac = static_cast<float>(b) / static_cast<float>(blades - 1);
        const float bx = 0.36F + 0.28F * frac;
        const float sway = (frac - 0.5F) * 0.22F + (hash2d_01(b, static_cast<int>(tile_idx), seed) - 0.5F) * 0.10F;
        const float h_top = 0.80F + 0.17F * hash2d_01(b + 11, 3, seed);
        const glm::vec3 c0 = glm::mix(base_col * 0.72F, base_col, 0.65F);
        const glm::vec3 c1 = glm::mix(tip_col, glm::vec3(0.66F, 0.56F, 0.24F), 0.25F + 0.55F * dryness);
        constexpr int kSteps = 6;
        for (int s = 0; s < kSteps; ++s) {
            const float t0 = static_cast<float>(s) / static_cast<float>(kSteps);
            const float t1 = static_cast<float>(s + 1) / static_cast<float>(kSteps);
            const glm::vec2 p0(bx + sway * t0 * t0, 0.03F + (h_top - 0.03F) * t0);
            const glm::vec2 p1(bx + sway * t1 * t1, 0.03F + (h_top - 0.03F) * t1);
            const float r0 = 0.036F * (1.0F - 0.82F * t0);
            const float r1 = 0.036F * (1.0F - 0.82F * t1);
            draw_capsule_segment_on_tile(
                canvas, gx0, gy0, gx1, gy1,
                p0, p1, r0, r1,
                glm::mix(c0, c1, t0), glm::mix(c0, c1, t1),
                0.28F + 0.08F * static_cast<float>(b % 3),
                0.56F + 0.24F * t0,
                0.68F + 0.32F * t0);
        }
    }
}

// Grow the woody framework first. The same seed controls the bends of a
// shoot and the attachment of each fascicle to its local tangent.
void grow_conifer_spray(TileCanvas& tile, unsigned x0, unsigned y0, unsigned x1, unsigned y1,
                        const AtlasTileStyle& style, glm::vec3 tip, glm::vec3 wood, Pcg32& random) {
    const auto pine = style.source.style == 17;
    const auto base = style.color_srgb;
    const auto bark = glm::mix(wood,glm::vec3(.41F,.237F,.126F),.53F);
    const auto sheath = glm::vec3(.61F,.393F,.196F);
    const float scale = style.source.scale;
    const float px = 1.F/float(tile.w);
    const unsigned count = style.source.leaflets;
    struct Shoot {
        glm::vec2 start, span, bow;
        float radius;
        glm::vec2 at(float t) const { return start + span*t + bow*(4.F*t*(1.F-t)); }
        glm::vec2 tangent(float t) const { return span + bow*(4.F-8.F*t); }
    };
    const unsigned sides = pine ? unsigned(random.range(5.F,8.99F)) : unsigned(random.range(8.F,12.99F));
    // At most twelve laterals with one spur each, plus the leader.
    std::array<Shoot,25> shoots{};
    auto& leader = shoots[0];
    leader = {{.5F,.055F},{random.range(-.069F,.069F),pine ? .704F : .786F},
              {random.range(-.054F,.054F),0.F},pine ? .009F : .0063F};
    unsigned used = 1;
    const float first_side = random.next_01() < .5F ? -1.F : 1.F;
    for (unsigned i = 0; i < sides; ++i) {
        const float t = (float(i)+random.range(.18F,.84F))/float(sides);
        const float sign = (i & 1U) ? first_side : -first_side;
        const auto start = leader.at(.093F+.69F*t);
        const float spread = random.range(.244F,.334F)*(1.06F-.42F*t*t);
        const float rise = random.range(.11F,.242F)*(pine ? 1.06F : .85F);
        const auto bend = glm::vec2(sign*random.range(-.023F,.04F),random.range(-.071F,.016F));
        const auto index = used++;
        shoots[index] = {start,{sign*spread,std::min(.814F-start.y,rise)},bend,leader.radius*.66F};
        if (t < .69F && random.next_01() < (pine ? .42F : .71F)) {
            shoots.at(used++) = {shoots[index].at(random.range(.35F,.63F)),
                {sign*random.range(.047F,.117F),random.range(.089F,.17F)},-bend*.42F,leader.radius*.40F};
        }
    }
    for (const auto& s : std::span(shoots).first(used)) {
        const unsigned chords = s.radius == leader.radius ? 9 : 5;
        for (unsigned i = 0; i < chords; ++i) {
            const float t = float(i)/float(chords), u = float(i+1)/float(chords);
            const auto c = glm::mix(bark,sheath,t*.53F);
            draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,s.at(t),s.at(u),
                s.radius*(1.F-.69F*t),s.radius*(1.F-.69F*u),c*.82F,c,.16F,.77F,.78F);
        }
    }
    tile.leaf_slope.assign(tile.alpha.size(),glm::vec2(0));
    for (const auto& s : std::span(shoots).first(used)) {
        const bool main = s.radius == leader.radius;
        const bool spur = s.radius < leader.radius*.49F;
        const float age = random.range(.78F,1.19F);
        const float phase = random.range(-kPi,kPi);
        const float spacing = main ? 1.85F : spur ? .57F : 1.F;
        const auto bundles = std::max(1U,unsigned(std::round(spacing*float(count))));
        const float bias = !pine ? .04F : main ? .52F : .16F;
        for (unsigned i = 0; i < bundles; ++i) {
            const float t = glm::mix(bias,1.F,(float(i)+random.range(.06F,.94F))/float(bundles));
            const auto point = s.at(t), axis = s.tangent(t);
            const float theta = std::atan2(axis.x,axis.y);
            const float az = phase+float(i)*2.39996323F;
            const float sign = std::sin(az) > 0.F ? 1.F : -1.F;
            const float depth = std::cos(az);
            const float spread = pine ? random.range(.27F,1.49F)*(1.16F-.62F*t) :
                random.range(.68F,1.52F)*(1.02F-.29F*t);
            const float pitch = theta+sign*spread;
            const auto tone = glm::mix(base,tip,t*.6F+.34F)*age*random.range(.82F,1.23F);
            const float drought = std::min(1.F,style.dryness + (random.next_01() < .041F && t < .62F ? .83F : 0.F));
            const float length = (pine ? .151F : .076F)*scale*random.range(.63F,1.17F) *
                (1.F-.22F*t)*(spur ? .80F : 1.F);
            const float width = (pine ? .00216F : .00298F)*random.range(.74F,1.18F);
            const auto root = glm::mix(tone*.51F,bark,.19F);
            // Pine needles emerge in pairs. Spruce needles spiral around
            // the shoot, with a shorter layer foreshortened towards the eye.
            for (unsigned j = 0; j < 2; ++j) {
                const float a = j == 0 ? pitch : pine ? pitch+sign*random.range(.069F,.226F) :
                    theta-sign*random.range(.19F,1.29F);
                const auto d = glm::vec2(std::sin(a),std::cos(a));
                const auto side = glm::vec2(d.y,-d.x);
                const float projected = j == 0 ? 1.F : pine ? random.range(.79F,1.19F) : random.range(.57F,.93F);
                float len = length*projected;
                const float margin = random.range(.079F,.111F);
                for (int k = 0; k != 2; ++k) {
                    const float room = d[k] > 0 ? 1.F-margin-point[k] : point[k]-margin;
                    len = std::min(len,room/std::max(.001F,std::abs(d[k])));
                }
                if (len < .011F) continue;
                const auto end = point + d*len;
                const auto arc = side*len*(pine ? random.range(-.047F,.102F) : random.range(-.04F,.057F))*sign;
                const auto mid = glm::mix(point,end,.49F)+arc;
                const auto slope = side*(depth*.65F+random.range(-.31F,.31F)) + d*(.23F+.18F*depth);
                const auto pigment = glm::mix(tone*(.98F+.18F*depth),sheath,drought);
                const auto fresh = pigment*1.17F + (pine ? glm::vec3(.067F,.084F,.019F) :
                                                             glm::vec3(.048F,.079F,.076F));
                const float r = std::max(width,.29F*px);
                const float ao = .73F+.19F*t;
                const float rough = .42F+.14F*drought;
                draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,point,mid,r*.76F,r,
                    root,pigment,.31F,rough,ao,slope);
                draw_capsule_segment_on_tile(tile,x0,y0,x1,y1,mid,end,r,.17F*r,
                    pigment,fresh,.38F,rough,ao+.054F,slope+side*(.09F*sign));
            }
        }
    }
}

void draw_conifer_tile(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const BotanicalSpecies species,
    const glm::vec3 base_col,
    const glm::vec3 tip_col,
    const glm::vec3 bark_col,
    const float dryness,
    const std::uint32_t tile_idx,
    const std::uint32_t seed) {
    const glm::vec3 twig_c = glm::mix(bark_col, glm::vec3(0.36F, 0.22F, 0.12F), 0.5F);
    const glm::vec3 sheath_c(0.56F, 0.42F, 0.24F);
    const bool is_pine = (species == BotanicalSpecies::nordic_pine);

    // Expanded 6-segment woody shoot skeleton with lower lateral twigs + upper 3-way fan
    const glm::vec2 root(0.50F, 0.04F);
    const glm::vec2 low_fork(0.50F, 0.20F);
    const glm::vec2 low_l(0.26F, 0.48F);
    const glm::vec2 low_r(0.74F, 0.46F);
    const glm::vec2 fork_pt(0.50F + (hash2d_01(static_cast<int>(tile_idx), 1, seed) - 0.5F) * 0.06F, 0.42F);
    const glm::vec2 shoot_l(0.24F, 0.82F);
    const glm::vec2 shoot_m(0.50F, 0.88F);
    const glm::vec2 shoot_r(0.76F, 0.80F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, root, fork_pt, 0.022F, 0.015F, twig_c, twig_c, 0.25F, 0.88F, 0.65F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, low_fork, low_l, 0.014F, 0.006F, twig_c, twig_c, 0.24F, 0.88F, 0.66F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, low_fork, low_r, 0.014F, 0.006F, twig_c, twig_c, 0.24F, 0.88F, 0.66F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, fork_pt, shoot_l, 0.013F, 0.006F, twig_c, twig_c, 0.24F, 0.88F, 0.68F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, fork_pt, shoot_m, 0.014F, 0.006F, twig_c, twig_c, 0.25F, 0.88F, 0.70F);
    draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, fork_pt, shoot_r, 0.013F, 0.006F, twig_c, twig_c, 0.24F, 0.88F, 0.68F);

    const std::array<std::pair<glm::vec2, glm::vec2>, 6U> shoots{{
        {root, fork_pt},
        {low_fork, low_l},
        {low_fork, low_r},
        {fork_pt, shoot_l},
        {fork_pt, shoot_m},
        {fork_pt, shoot_r},
    }};
    const int needles_per_shoot = is_pine ? 36 : 42;
    const float needle_len = is_pine ? 0.26F : 0.165F;
    const float needle_rad = is_pine ? 0.0155F : 0.0145F;

    for (std::size_t s = 0U; s < shoots.size(); ++s) {
        const glm::vec2 sa = shoots[s].first;
        const glm::vec2 sb = shoots[s].second;
        const glm::vec2 sdir = safe_normalize(glm::vec3(sb - sa, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F));
        const float base_ang = std::atan2(sdir.x, sdir.y);
        for (int n = 0; n < needles_per_shoot; ++n) {
            const float nt = (static_cast<float>(n) + 0.5F) / static_cast<float>(needles_per_shoot);
            if (s == 0U && nt < 0.30F) {
                continue;
            }
            const glm::vec2 anchor = sa + (sb - sa) * nt;
            const float side = (n % 2 == 0) ? 1.0F : -1.0F;
            const float h_rnd = hash2d_01(static_cast<int>(s) * 40 + n, static_cast<int>(tile_idx), seed);
            const float spread = is_pine ? glm::mix(0.32F, 0.92F, h_rnd) : glm::mix(0.45F, 1.05F, h_rnd);
            const float ang = base_ang + side * spread;
            const float len = needle_len * (0.72F + 0.44F * hash2d_01(n + 91, static_cast<int>(s), seed)) * (1.0F - 0.18F * nt);
            const glm::vec2 tip = anchor + glm::vec2(std::sin(ang), std::cos(ang)) * len;
            if (tip.x < 0.03F || tip.x > 0.97F || tip.y < 0.03F || tip.y > 0.97F) {
                continue;
            }
            const glm::vec3 nc0 = is_pine
                ? glm::mix(sheath_c, base_col * 0.72F, 0.55F)
                : (base_col * 0.68F);
            const glm::vec3 nc1 = glm::mix(base_col, tip_col, 0.45F + 0.55F * nt) *
                                  (0.88F + 0.22F * h_rnd);
            const glm::vec3 dry_tip = glm::mix(nc1, glm::vec3(0.55F, 0.44F, 0.22F), dryness * 0.65F);
            draw_capsule_segment_on_tile(
                canvas, gx0, gy0, gx1, gy1,
                anchor, tip, needle_rad, needle_rad * 0.28F,
                nc0, dry_tip,
                0.30F + 0.12F * nt,
                is_pine ? 0.58F : 0.48F,
                0.56F + 0.44F * nt);
        }
    }
}

void draw_palm_frond_strip(
    TileCanvas& canvas,
    const std::uint32_t gx0,
    const std::uint32_t gy0,
    const std::uint32_t gx1,
    const std::uint32_t gy1,
    const BotanicalSpecies species,
    const AtlasTileStyle& style,
    const std::uint32_t strip_idx,
    const std::uint32_t seed) {
    const bool is_date = (species == BotanicalSpecies::date_palm);
    const glm::vec3 rachis_base = style.dry_skirt
        ? glm::vec3(0.46F, 0.34F, 0.18F)
        : glm::mix(style.color_srgb * 0.82F, glm::vec3(0.42F, 0.46F, 0.22F), 0.42F);
    const glm::vec3 leaf_mid = style.color_srgb;
    const glm::vec3 leaf_tip = style.dry_skirt
        ? glm::mix(style.color_srgb, glm::vec3(0.60F, 0.46F, 0.24F), 0.55F)
        : glm::min(glm::vec3(0.96F), style.color_srgb * 1.18F + glm::vec3(0.05F, 0.06F, 0.01F));

    // Notice strip canvas has w = 1024, h = 128 -> normalized aspect ratio is 8 : 1
    // Adjust dx, dy carefully so capsule radius and leaflet angles look crisp horizontally
    const float aspect = static_cast<float>(canvas.w) / static_cast<float>(std::max(1U, canvas.h));
    const glm::vec3 fw_n(static_cast<float>(canvas.w), static_cast<float>(canvas.h), 0.0F);
    (void)fw_n;

    // Draw tapering woody rachis along y = 0.50 from x = 0.01 to x = 0.97
    const float fw = static_cast<float>(canvas.w);
    const float fh = static_cast<float>(canvas.h);
    const float rachis_aa = 1.4F / fh;
    for (std::uint32_t py = gy0; py <= gy1; ++py) {
        const float vy = 1.0F - (static_cast<float>(py) + 0.5F) / fh;
        for (std::uint32_t px = gx0; px <= gx1; ++px) {
            const float ux = (static_cast<float>(px) + 0.5F) / fw;
            if (ux < 0.01F || ux > 0.985F) {
                continue;
            }
            const float r_half = 0.065F * std::max(0.14F, 1.0F - 0.86F * ux);
            const float d = std::abs(vy - 0.50F);
            if (d <= r_half + rachis_aa) {
                const float cov = std::clamp((r_half + rachis_aa - d) / (rachis_aa * 1.4F), 0.0F, 1.0F);
                const float cyl = std::sqrt(std::max(0.0F, 1.0F - std::min(1.0F, (d / r_half) * (d / r_half))));
                canvas.stamp_pixel(
                    px, py, cov,
                    0.35F + 0.30F * cyl,
                    rachis_base * (0.76F + 0.32F * cyl),
                    0.78F,
                    0.70F + 0.30F * cyl,
                    false);
            }
        }
    }

    // Individual linear-lanceolate pinnae sweeping along upper (vy > 0.5) & lower (vy < 0.5) wings
    const int pairs = is_date ? 74 : 66;
    const float petiole_end = is_date ? 0.04F : 0.08F;

    for (int p = 0; p < pairs; ++p) {
        const float pt = static_cast<float>(p) / static_cast<float>(pairs - 1);
        const float x_attach = petiole_end + (0.94F - petiole_end) * pt;
        const float env = std::sin(std::pow(pt, 0.72F) * kPi * 0.96F + 0.12F);
        const bool is_basal_spine = is_date && pt < 0.08F;
        const float reach_y = (is_basal_spine ? 0.18F : (0.39F * env + 0.05F));
        const float forward_dx = reach_y * glm::mix(0.32F, 1.15F, pt) / std::max(1.0F, aspect * 0.26F);
        const float half_pinna_u = (is_date ? 0.0068F : 0.0085F) * (0.62F + 0.45F * env);

        for (const float side : {-1.0F, 1.0F}) {
            const float r01 = hash2d_01(p * 3 + (side > 0.0F ? 1 : 0), static_cast<int>(strip_idx), seed);
            const float tattered = (style.dry_skirt && r01 < 0.16F) ? 0.52F : 1.0F;
            const float tip_x = std::min(0.985F, x_attach + forward_dx * (0.88F + 0.24F * r01) * tattered);
            const float tip_y = 0.50F + side * reach_y * (0.88F + 0.16F * r01) * tattered;
            const float jitter_w = 0.85F + 0.30F * hash2d_01(p, static_cast<int>(strip_idx) + 29, seed);
            const float hw_u = half_pinna_u * jitter_w;

            const glm::vec2 p_start(x_attach, 0.50F + side * 0.025F);
            const glm::vec2 p_end(tip_x, tip_y);
            const float min_u = std::min(p_start.x, p_end.x) - hw_u * 1.8F;
            const float max_u = std::max(p_start.x, p_end.x) + hw_u * 1.8F;
            const float min_v = std::min(p_start.y, p_end.y) - 0.02F;
            const float max_v = std::max(p_start.y, p_end.y) + 0.02F;

            const std::int32_t xmin = std::max<std::int32_t>(static_cast<std::int32_t>(gx0), static_cast<std::int32_t>(std::floor(min_u * fw)));
            const std::int32_t xmax = std::min<std::int32_t>(static_cast<std::int32_t>(gx1), static_cast<std::int32_t>(std::ceil(max_u * fw)));
            const std::int32_t ymin = std::max<std::int32_t>(static_cast<std::int32_t>(gy0), static_cast<std::int32_t>(std::floor((1.0F - max_v) * fh)));
            const std::int32_t ymax = std::min<std::int32_t>(static_cast<std::int32_t>(gy1), static_cast<std::int32_t>(std::ceil((1.0F - min_v) * fh)));
            if (xmax < xmin || ymax < ymin) {
                continue;
            }

            const glm::vec2 ab = p_end - p_start;
            const float ab_y = std::abs(ab.y) > 1.0e-5F ? ab.y : (side * 0.05F);
            const float aa_u = 1.35F / fw;

            for (std::int32_t py = ymin; py <= ymax; ++py) {
                const float vy = 1.0F - (static_cast<float>(py) + 0.5F) / fh;
                const float s_t = (vy - p_start.y) / ab_y;
                if (s_t < 0.0F || s_t > 1.0F) {
                    continue;
                }
                // Slight natural tip droop along leaflet span
                const float center_u = p_start.x + ab.x * s_t + 0.003F * s_t * s_t;
                const float w_u = hw_u * std::pow(1.0F - 0.88F * s_t, 0.55F) * std::min(1.0F, s_t * 5.0F + 0.35F);
                const std::int32_t ux_min = std::max(xmin, static_cast<std::int32_t>(std::floor((center_u - w_u - aa_u) * fw)));
                const std::int32_t ux_max = std::min(xmax, static_cast<std::int32_t>(std::ceil((center_u + w_u + aa_u) * fw)));
                for (std::int32_t px = ux_min; px <= ux_max; ++px) {
                    const float ux = (static_cast<float>(px) + 0.5F) / fw;
                    const float du = std::abs(ux - center_u);
                    if (du > w_u + aa_u) {
                        continue;
                    }
                    const float cov = std::clamp((w_u + aa_u - du) / (aa_u * 1.4F), 0.0F, 1.0F);
                    const float fold = 1.0F - std::min(1.0F, du / std::max(1.0e-5F, w_u));
                    const float mid_ridge = std::exp(-du / std::max(1.0e-4F, hw_u * 0.22F));
                    glm::vec3 col = glm::mix(leaf_mid, leaf_tip, 0.25F + 0.70F * s_t);
                    col *= (0.86F + 0.16F * fold + 0.08F * mid_ridge);
                    if (style.dry_skirt || s_t > 0.82F) {
                        col = glm::mix(col, glm::vec3(0.58F, 0.46F, 0.20F), style.dry_skirt ? 0.35F : 0.20F * (s_t - 0.82F) / 0.18F);
                    }
                    canvas.stamp_pixel(
                        static_cast<std::uint32_t>(px),
                        static_cast<std::uint32_t>(py),
                        cov,
                        0.28F + 0.22F * fold + 0.06F * static_cast<float>(p % 2),
                        col,
                        style.dry_skirt ? 0.86F : (0.50F + 0.18F * s_t),
                        0.66F + 0.34F * s_t,
                        true);
                }
            }
        }
    }
}

void draw_fruit_tile(TileCanvas& canvas, const AtlasTileStyle& style, unsigned seed,
                     unsigned guard_x, unsigned guard_y) {
    // Put the wrap seam in a padded region, just like leaf tiles. The same
    // atlas and material carry the fruit, including its own roughness and AO.
    const auto form = style.source.form();
    for (unsigned y = 0; y < canvas.h; ++y) {
        const float t = 1.F-glm::clamp((float(y)-float(guard_y)) / float(canvas.h-2*guard_y-1),0.F,1.F);
        for (unsigned x = 0; x < canvas.w; ++x) {
            const float u = glm::clamp((float(x)-float(guard_x)) / float(canvas.w-2*guard_x-1),0.F,1.F);
            const float grain = smooth_value_noise_periodic(u,t,53,35,seed);
            const float stain = smooth_value_noise_periodic(u,t,11,9,seed+5);
            float value = .72F+.34F*stain+.16F*grain, h = .44F+.09F*grain, rough = .40F;
            if (form == FruitForm::cone || form == FruitForm::catkin) {
                const float f = form == FruitForm::cone ? 1.F : 1.68F;
                const float row = t * 8.F*f + .152F*stain;
                const float band = std::floor(row);
                const float cell = glm::fract(u*std::round(9.F*f) + band*.5F);
                const float scale = std::sin(kPi*cell)*std::sin(kPi*(row-band));
                h = .22F + .48F * scale + .12F * grain;
                value *= .59F + scale * (.62F + .33F * (row-band));
                rough = .77F;
            } else if (form == FruitForm::coconut) {
                const float fibre = smooth_value_noise_periodic(u,t,91,5,seed+19);
                h += .14F*fibre;
                value *= .7F+.41F*fibre+.09F*std::sin(kTwoPi*3.F*u);
                rough = .6F+.17F*grain;
            } else {
                value *= .94F+.25F*glm::smoothstep(.81F,.95F,grain);
                rough = .31F+.16F*stain;
            }
            const float scar = glm::smoothstep(.92F,1.F,t+.028F*stain);
            const auto col = glm::mix(style.color_srgb * value, glm::vec3(.17F,.12F,.045F),scar);
            canvas.stamp_pixel(x,y,1.F,h-.21F*scar,col,rough,.68F+.32F*glm::smoothstep(0.F,.47F,t),false);
        }
    }
}

void generate_foliage_textures(
    const VegetationRecipe& recipe,
    const BotanicalSpecies species,
    const std::span<const AtlasTileStyle> tiles,
    IconRgbaImage& out_albedo,
    IconRgbaImage& out_normal,
    IconRgbaImage& out_orm,
    float& out_alpha_coverage) {
    const std::uint32_t res = recipe.atlas_resolution;
    const bool is_palm = (recipe.archetype == VegetationArchetype::palm_tree);
    const std::uint32_t cols = is_palm ? 1U : 4U;
    const std::uint32_t rows = is_palm ? 8U : 4U;
    const std::uint32_t tile_w = res / cols;
    const std::uint32_t tile_h = res / rows;
    const std::uint32_t guard_x = std::max(4U, (is_palm ? tile_h : tile_w) / 16U);
    const std::uint32_t guard_y = std::max(4U, tile_h / 16U);

    out_albedo.width = res;
    out_albedo.height = res;
    out_albedo.pixels.assign(static_cast<std::size_t>(res) * res * 4U, 0U);

    out_normal.width = res;
    out_normal.height = res;
    out_normal.pixels.resize(static_cast<std::size_t>(res) * res * 4U);
    for (std::size_t i = 0U; i < static_cast<std::size_t>(res) * res; ++i) {
        out_normal.pixels[i * 4U + 0U] = 128U;
        out_normal.pixels[i * 4U + 1U] = 128U;
        out_normal.pixels[i * 4U + 2U] = 255U;
        out_normal.pixels[i * 4U + 3U] = 255U;
    }

    out_orm.width = res;
    out_orm.height = res;
    out_orm.pixels.resize(static_cast<std::size_t>(res) * res * 4U);
    const float gloss = std::clamp(recipe.foliage_gloss, 0.0F, 1.0F);
    const float base_leaf_rough = glm::mix(0.92F, 0.28F, gloss);
    const std::uint8_t default_rough_u8 = to_unorm8(base_leaf_rough);
    for (std::size_t i = 0U; i < static_cast<std::size_t>(res) * res; ++i) {
        out_orm.pixels[i * 4U + 0U] = 230U; // AO in R
        out_orm.pixels[i * 4U + 1U] = default_rough_u8; // Roughness in G (driven by foliage_gloss)
        out_orm.pixels[i * 4U + 2U] = 0U;   // Non-metallic in B
        out_orm.pixels[i * 4U + 3U] = 255U;
    }

    const BotanicalTextureLibrary& lib = load_botanical_texture_library();
    const std::size_t fol_style_idx = resolve_foliage_style(recipe, species);
    const std::size_t plant_photo = is_palm && recipe.foliage_style == 0U ? 4U : fol_style_idx;
    const bool use_specialized_shape =
        (recipe.foliage_style == 0U) &&
        (species == BotanicalSpecies::woodland_fern || species == BotanicalSpecies::wetland_reed);

    TileCanvas canvas{};
    std::vector<std::uint8_t> tile_albedo_u8(static_cast<std::size_t>(tile_w) * tile_h * 4U);
    std::vector<std::uint8_t> tile_normal_u8(static_cast<std::size_t>(tile_w) * tile_h * 4U);
    const std::uint8_t cutoff_u8 = to_unorm8(recipe.alpha_cutoff);
    std::uint64_t opaque_count = 0U;

    const std::uint32_t total_tiles = std::min(cols * rows,static_cast<unsigned>(tiles.size()));
    for (std::uint32_t t_idx = 0U; t_idx < total_tiles; ++t_idx) {
        const std::uint32_t tx = t_idx % cols;
        const std::uint32_t ty = t_idx / cols;
        const std::uint32_t ox = tx * tile_w;
        const std::uint32_t oy = ty * tile_h;
        const AtlasTileStyle style = t_idx < tiles.size() ? tiles[t_idx] : AtlasTileStyle{};
        const std::uint32_t tile_seed = recipe.seed ^ (t_idx * 2654435761U + 0x9e3779b9U);
        Pcg32 trng(tile_seed);

        canvas.reset(tile_w, tile_h);
        std::fill(canvas.rough.begin(), canvas.rough.end(), base_leaf_rough);
        const std::uint32_t gx0 = guard_x;
        const std::uint32_t gy0 = guard_y;
        const std::uint32_t gx1 = tile_w - guard_x - 1U;
        const std::uint32_t gy1 = tile_h - guard_y - 1U;

        const glm::vec3 base_c = style.color_srgb;
        const glm::vec3 tip_c = glm::min(
            glm::vec3(0.98F),
            glm::mix(base_c, glm::max(recipe.leaf_tip_srgb, base_c * 1.18F), 0.35F));
        const glm::vec3 vein_c = glm::mix(base_c * 1.16F, glm::vec3(0.72F, 0.74F, 0.30F), 0.28F);

        const auto source = style.source.style;
        const auto& photo = lib.foliages.at(source > 0 && source <= 13 ? source - 1U : plant_photo);
        const bool used_photo = source < 14 && (source || !use_specialized_shape) && photo.valid();
        if (style.source.is_fruit()) {
            draw_fruit_tile(canvas,style,tile_seed,guard_x,guard_y);
        } else if (used_photo) {
            const glm::vec3 twig_c = glm::mix(recipe.bark_color_srgb, glm::vec3(0.30F, 0.22F, 0.15F), 0.50F);
            const glm::vec3 dry_col = recipe.leaf_dry_srgb;
            const bool flip_u = (t_idx % 2U) != 0U;
            const float rot_rad = trng.range(-0.10F, 0.10F);
            const float cos_r = std::cos(rot_rad);
            const float sin_r = std::sin(rot_rad);
            const float scale_uv = trng.range(0.93F, 1.04F);
            const float u_shift = trng.range(-0.025F, 0.025F);
            const float palm_lat_scale = trng.range(0.94F, 1.05F);
            const float palm_len_scale = trng.range(0.96F, 1.02F);
            const float inv_w_span = 1.0F / static_cast<float>(std::max(1U, gx1 - gx0));
            const float inv_h_span = 1.0F / static_cast<float>(std::max(1U, gy1 - gy0));
            const glm::vec3 safe_mean = glm::max(photo.mean_leaf_rgb, glm::vec3(0.08F));

            for (std::uint32_t y = gy0; y <= gy1; ++y) {
                const float tv_img = static_cast<float>(y - gy0) * inv_h_span;
                for (std::uint32_t x = gx0; x <= gx1; ++x) {
                    const float tu = static_cast<float>(x - gx0) * inv_w_span;
                    float u_src = 0.0F;
                    float v_src = 0.0F;
                    if (is_palm) {
                        const float lat = flip_u ? (1.0F - tv_img) : tv_img;
                        u_src = 0.5F + (lat - 0.5F) * palm_lat_scale;
                        v_src = 1.0F - tu * palm_len_scale;
                    } else {
                        const float rel_u = ((flip_u ? (1.0F - tu) : tu) - 0.5F) / scale_uv;
                        const float rel_v = (tv_img - 0.98F) / scale_uv;
                        u_src = 0.5F + rel_u * cos_r - rel_v * sin_r + u_shift * (1.0F - tv_img);
                        v_src = 0.98F + rel_u * sin_r + rel_v * cos_r;
                    }

                    const glm::vec4 s = sample_photo_rgba(photo, u_src, v_src, false);
                    if (s.a <= 0.01F) {
                        continue;
                    }

                    const float green_excess = s.g - 0.5F * (s.r + s.b);
                    const float twig_w = std::clamp((0.03F - green_excess) * 14.0F, 0.0F, 1.0F);
                    const glm::vec3 detail_ratio = glm::clamp(
                        glm::vec3(s) / safe_mean,
                        glm::vec3(0.42F),
                        glm::vec3(1.68F));
                    const float t_tip = is_palm ? tu : (1.0F - tv_img);
                    const glm::vec3 leaf_grad = glm::mix(base_c, tip_c, std::clamp(t_tip, 0.0F, 1.0F));
                    glm::vec3 final_rgb = leaf_grad * detail_ratio;
                    final_rgb = glm::mix(
                        final_rgb,
                        dry_col * detail_ratio,
                        std::clamp(style.dryness * (0.35F + 0.65F * t_tip), 0.0F, 0.92F));
                    if (style.dry_skirt) {
                        final_rgb = glm::mix(final_rgb, dry_col * detail_ratio, 0.85F);
                    }
                    final_rgb = glm::mix(final_rgb, twig_c, twig_w);
                    final_rgb = glm::clamp(final_rgb, glm::vec3(0.015F), glm::vec3(0.985F));

                    const float lum = glm::dot(glm::vec3(s), glm::vec3(0.299F, 0.587F, 0.114F));
                    const float z_h = 0.30F + 0.45F * lum;
                    const float px_rough = style.dry_skirt
                        ? std::max(base_leaf_rough, 0.86F)
                        : glm::clamp(
                              base_leaf_rough + 0.10F * twig_w + 0.18F * style.dryness -
                              0.05F * (detail_ratio.g - 1.0F),
                              0.12F,
                              0.98F);
                    const float px_ao = glm::clamp(0.72F + 0.28F * detail_ratio.g, 0.45F, 1.0F);
                    const std::size_t p = static_cast<std::size_t>(y) * tile_w + x;
                    canvas.color[p] = final_rgb;
                    canvas.alpha[p] = s.a;
                    canvas.height[p] = z_h;
                    canvas.rough[p] = px_rough;
                    canvas.ao[p] = px_ao;
                }
            }
        } else if (source == 17 || source == 18) {
            grow_conifer_spray(canvas,gx0,gy0,gx1,gy1,style,tip_c,recipe.bark_color_srgb,trng);
        } else if (source == cattail_style) {
            draw_cattail_skin(canvas,gx0,gy0,gx1,gy1,style,tile_seed);
        } else if (source == 21) {
            grow_seed_head(canvas,gx0,gy0,gx1,gy1,style,recipe.grass_tile.enabled,trng);
        } else if (source == 20) {
            grow_inflorescence(canvas,gx0,gy0,gx1,gy1,style,trng);
        } else if (source >= 14) {
            grow_leaf_spray(canvas, gx0, gy0, gx1, gy1, style, recipe, tip_c, vein_c, trng);
        } else if (is_palm) {
            draw_palm_frond_strip(canvas, gx0, gy0, gx1, gy1, species, style, t_idx, tile_seed);
        } else if (species == BotanicalSpecies::woodland_fern) {
            draw_fern_frond_on_tile(canvas, gx0, gy0, gx1, gy1, base_c, tip_c, style.dryness, tile_seed);
        } else if (recipe.graph && species == BotanicalSpecies::wetland_reed) {
            grow_sedge(canvas,gx0,gy0,gx1,gy1,style,tip_c,recipe.grass_tile.enabled,trng);
        } else if (species == BotanicalSpecies::wetland_reed) {
            draw_reed_tile(canvas, gx0, gy0, gx1, gy1, base_c, tip_c, style.dryness, t_idx, tile_seed);
        } else if (species == BotanicalSpecies::nordic_pine || species == BotanicalSpecies::alpine_spruce) {
            draw_conifer_tile(canvas, gx0, gy0, gx1, gy1, species, base_c, tip_c, recipe.bark_color_srgb, style.dryness, t_idx, tile_seed);
        } else {
            // Botanical broadleaf / shrub twiglet + petioles + layered serrated/lobed leaves
            const glm::vec3 twig_c = glm::mix(recipe.bark_color_srgb, glm::vec3(0.32F, 0.24F, 0.16F), 0.55F);
            const float stem_bend = trng.range(-0.08F, 0.08F);
            const glm::vec2 p_root(0.50F, 0.04F);
            const glm::vec2 p_mid(0.50F + stem_bend, 0.42F);
            const glm::vec2 p_top(0.50F - stem_bend * 0.5F, 0.78F);
            draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, p_root, p_mid, 0.020F, 0.013F, twig_c, twig_c, 0.24F, 0.86F, 0.62F);
            draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, p_mid, p_top, 0.013F, 0.006F, twig_c, twig_c, 0.24F, 0.86F, 0.65F);
            if (species == BotanicalSpecies::arid_scrub) {
                draw_capsule_segment_on_tile(
                    canvas, gx0, gy0, gx1, gy1,
                    p_mid, glm::vec2(0.28F, 0.66F), 0.010F, 0.005F, twig_c, twig_c, 0.24F, 0.86F, 0.64F);
                draw_capsule_segment_on_tile(
                    canvas, gx0, gy0, gx1, gy1,
                    p_mid, glm::vec2(0.72F, 0.64F), 0.010F, 0.005F, twig_c, twig_c, 0.24F, 0.86F, 0.64F);
            }

            const std::uint32_t leaf_count = (species == BotanicalSpecies::arid_scrub)
                ? 28U
                : ((species == BotanicalSpecies::sugar_maple)
                    ? 8U
                    : ((species == BotanicalSpecies::ancient_oak) ? 10U : 15U));
            const float base_l = (species == BotanicalSpecies::arid_scrub)
                ? 0.25F
                : ((species == BotanicalSpecies::sugar_maple)
                    ? 0.42F
                    : ((species == BotanicalSpecies::ancient_oak) ? 0.40F : 0.32F));
            const float base_hw = (species == BotanicalSpecies::arid_scrub)
                ? 0.105F
                : ((species == BotanicalSpecies::sugar_maple)
                    ? 0.22F
                    : ((species == BotanicalSpecies::ancient_oak) ? 0.155F : 0.145F));

            for (std::uint32_t li = 0U; li < leaf_count; ++li) {
                const float frac = static_cast<float>(li) / static_cast<float>(std::max(1U, leaf_count - 1U));
                const float side = (li % 2U == 0U) ? 1.0F : -1.0F;
                const float stem_t = 0.15F + 0.78F * frac;
                const glm::vec2 node = (stem_t < 0.5F)
                    ? glm::mix(p_root, p_mid, stem_t * 2.0F)
                    : glm::mix(p_mid, p_top, (stem_t - 0.5F) * 2.0F);
                const float ang = (species == BotanicalSpecies::arid_scrub)
                    ? (side * trng.range(0.55F, 1.35F) * (1.0F - 0.32F * frac) + trng.range(-0.18F, 0.18F))
                    : (side * trng.range(0.38F, 1.18F) * (1.0F - 0.45F * frac) + trng.range(-0.18F, 0.18F));
                const float l_scale = (0.76F + 0.34F * std::sin(frac * kPi * 0.85F + 0.2F)) * trng.range(0.88F, 1.14F);
                const float l_len = base_l * l_scale;
                const float l_hw = base_hw * l_scale;
                const glm::vec2 petiole_end = node + glm::vec2(std::sin(ang), std::cos(ang)) * (l_len * 0.16F);
                draw_capsule_segment_on_tile(canvas, gx0, gy0, gx1, gy1, node, petiole_end, 0.007F, 0.005F, twig_c, twig_c, 0.25F, 0.82F, 0.68F);

                const float hue_j = trng.range(-0.08F, 0.08F) * recipe.color_variation;
                const glm::vec3 lc = glm::clamp(base_c * (0.90F + 0.18F * frac) + glm::vec3(hue_j, hue_j * 0.6F, -hue_j * 0.4F), glm::vec3(0.02F), glm::vec3(0.98F));
                const glm::vec3 tc = glm::clamp(tip_c * (0.92F + 0.14F * frac) + glm::vec3(hue_j * 0.8F, 0.02F, 0.0F), glm::vec3(0.02F), glm::vec3(0.98F));

                draw_botanical_leaf_on_tile(
                    canvas, gx0, gy0, gx1, gy1,
                    species,
                    petiole_end,
                    ang,
                    l_len,
                    l_hw,
                    0.32F + 0.16F * frac,
                    lc, tc, vein_c,
                    style.dryness,
                    trng.next_01());
            }
        }

        if (!used_photo) {
            for (float& r : canvas.rough) {
                r = glm::clamp(r + (base_leaf_rough - 0.56F), 0.12F, 0.98F);
            }
        }

        if (style.snow > 0.F) {
            for (unsigned y = gy0; y <= gy1; ++y) for (unsigned x = gx0; x <= gx1; ++x) {
                const auto p = std::size_t(y)*tile_w + x;
                if (canvas.alpha[p] < .01F) continue;
                const float u = float(x)/float(tile_w), v = float(y)/float(tile_h);
                const float field = .64F*smooth_value_noise_periodic(u,v,6,7,tile_seed) +
                                    .36F*smooth_value_noise_periodic(u,v,28,31,tile_seed+46);
                const bool needles = source == 17 || source == 18;
                const float cover = needles ?
                    glm::smoothstep(.87F,1.26F,field + .77F*style.snow + .16F*(.64F-v)) :
                    glm::smoothstep(.88F,1.16F,field + style.snow + .08F*(1.F-v));
                canvas.color[p] = glm::mix(canvas.color[p],glm::vec3(.82F,.89F,.96F)*(.83F+.22F*field),cover);
                if (!canvas.leaf_slope.empty()) canvas.leaf_slope[p] *= 1.F-.74F*cover;
                canvas.height[p] += .21F*cover;
                canvas.rough[p] = glm::mix(canvas.rough[p],.91F,cover);
            }
        }
        // Convert tile heightfield -> tangent normal map & pack tile buffers
        constexpr float kNormalStrength = 1.25F;
        for (std::uint32_t y = 0U; y < tile_h; ++y) {
            const std::uint32_t ym = (y > 0U) ? (y - 1U) : 0U;
            const std::uint32_t yp = (y + 1U < tile_h) ? (y + 1U) : (tile_h - 1U);
            for (std::uint32_t x = 0U; x < tile_w; ++x) {
                const std::uint32_t xm = (x > 0U) ? (x - 1U) : 0U;
                const std::uint32_t xp = (x + 1U < tile_w) ? (x + 1U) : (tile_w - 1U);
                const std::size_t p = static_cast<std::size_t>(y) * tile_w + x;
                const std::size_t idx = p * 4U;

                const float a = canvas.alpha[p];
                const std::uint8_t a8 = to_unorm8(a);
                tile_albedo_u8[idx + 0U] = to_unorm8(canvas.color[p].r);
                tile_albedo_u8[idx + 1U] = to_unorm8(canvas.color[p].g);
                tile_albedo_u8[idx + 2U] = to_unorm8(canvas.color[p].b);
                tile_albedo_u8[idx + 3U] = a8;
                if (a8 >= cutoff_u8) {
                    ++opaque_count;
                }

                if (a > 0.05F) {
                    const float dx = canvas.height[static_cast<std::size_t>(y) * tile_w + xp] -
                                     canvas.height[static_cast<std::size_t>(y) * tile_w + xm];
                    const float dy = canvas.height[static_cast<std::size_t>(yp) * tile_w + x] -
                                     canvas.height[static_cast<std::size_t>(ym) * tile_w + x];
                    auto slope = glm::vec2(-dx * kNormalStrength, +dy * kNormalStrength);
                    if (!canvas.leaf_slope.empty() && canvas.leaf_slope[p] != glm::vec2(0.F))
                        slope = canvas.leaf_slope[p];
                    const auto n = safe_normalize(glm::vec3(slope,1.F),glm::vec3(0,0,1));
                    tile_normal_u8[idx + 0U] = to_unorm8(n.x * 0.5F + 0.5F);
                    tile_normal_u8[idx + 1U] = to_unorm8(n.y * 0.5F + 0.5F);
                    tile_normal_u8[idx + 2U] = to_unorm8(n.z * 0.5F + 0.5F);
                    tile_normal_u8[idx + 3U] = 255U;
                } else {
                    tile_normal_u8[idx + 0U] = 128U;
                    tile_normal_u8[idx + 1U] = 128U;
                    tile_normal_u8[idx + 2U] = 255U;
                    tile_normal_u8[idx + 3U] = 255U;
                }
            }
        }

        dilate_tile_alpha_bleed(tile_albedo_u8, tile_normal_u8, tile_w, tile_h);

        for (std::uint32_t y = 0U; y < tile_h; ++y) {
            const std::size_t src_row = static_cast<std::size_t>(y) * tile_w * 4U;
            const std::size_t dst_row = (static_cast<std::size_t>(oy + y) * res + ox) * 4U;
            std::memcpy(out_albedo.pixels.data() + dst_row, tile_albedo_u8.data() + src_row, static_cast<std::size_t>(tile_w) * 4U);
            std::memcpy(out_normal.pixels.data() + dst_row, tile_normal_u8.data() + src_row, static_cast<std::size_t>(tile_w) * 4U);
            for (std::uint32_t x = 0U; x < tile_w; ++x) {
                const std::size_t p = static_cast<std::size_t>(y) * tile_w + x;
                const std::size_t dst_idx = dst_row + static_cast<std::size_t>(x) * 4U;
                out_orm.pixels[dst_idx + 0U] = to_unorm8(canvas.ao[p] * style.ao * style.ao);
                out_orm.pixels[dst_idx + 1U] = to_unorm8(canvas.rough[p]);
                out_orm.pixels[dst_idx + 2U] = 0U;
                out_orm.pixels[dst_idx + 3U] = 255U;
            }
        }
    }

    out_alpha_coverage = static_cast<float>(opaque_count) /
                         static_cast<float>(static_cast<std::uint64_t>(res) * res);
}

void generate_bark_textures(
    const VegetationRecipe& recipe,
    const BotanicalSpecies species,
    IconRgbaImage& out_albedo,
    IconRgbaImage& out_normal,
    IconRgbaImage& out_orm) {
    const std::uint32_t res = recipe.bark_resolution;
    out_albedo.width = res;
    out_albedo.height = res;
    out_albedo.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    out_normal.width = res;
    out_normal.height = res;
    out_normal.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    out_orm.width = res;
    out_orm.height = res;
    out_orm.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    std::vector<float> height_field(static_cast<std::size_t>(res) * res, 0.5F);
    const BotanicalTextureLibrary& lib = load_botanical_texture_library();
    const BotanicalPhotoSample& bark_photo = lib.barks[resolve_bark_style(recipe, species)];
    Pcg32 brng(recipe.seed ^ 0x517cc1b7U);
    const float u_off = brng.next_01();
    const float v_off = brng.next_01();
    const bool birch_style = (species == BotanicalSpecies::silver_birch) ||
                             (recipe.bark_color_srgb.r > 0.62F && recipe.bark_color_srgb.g > 0.60F);
    const bool pine_style = (species == BotanicalSpecies::nordic_pine);
    const bool coconut_palm_style = (species == BotanicalSpecies::coconut_palm);
    const bool date_palm_style = (species == BotanicalSpecies::date_palm);

    for (std::uint32_t y = 0U; y < res; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(res);
        for (std::uint32_t x = 0U; x < res; ++x) {
            const float atlas_u = static_cast<float>(x) / static_cast<float>(res);
            const bool birch = recipe.graph && species == BotanicalSpecies::silver_birch;
            const bool young = birch && atlas_u < young_bark_u;
            const float tex_u = birch ? glm::clamp(
                (atlas_u-(young ? 0.F : young_bark_u)-bark_gutter) /
                ((young ? young_bark_u : 1.F-young_bark_u)-2.F*bark_gutter),0.F,1.F) : atlas_u;
            const float snow = recipe.graph ? recipe.graph->snow : 0.F;
            const bool exposed = !young && snow > 0.F && tex_u >= snow_branch_u;
            const float u = snow <= 0.F || young ? tex_u : glm::clamp(
                (tex_u - (exposed ? snow_branch_u : 0.F) - bark_gutter) /
                ((exposed ? 1.F - snow_branch_u : snow_branch_u) - 2.F*bark_gutter), 0.F, 1.F);
            float h = 0.5F;
            float crevice_ao = 1.0F;
            float roughness_detail = 0.0F;
            glm::vec3 col = recipe.bark_color_srgb;

            if (young) {
                // The current year's growth has a thin russet cuticle. White
                // papery bark only develops on the older scaffold.
                const float buds = smooth_value_noise_periodic(u,v,8,92,recipe.seed+91U);
                const float grain = smooth_value_noise_periodic(u,v,18,17,recipe.seed+27U);
                h = .37F+.17F*grain+.24F*buds;
                col = glm::vec3(.316F,.205F,.113F)*(.54F+.81F*grain+.24F*buds)+
                    glm::vec3(.22F,.19F,.16F)*glm::smoothstep(.75F,.91F,buds);
            } else if (bark_photo.valid()) {
                const glm::vec4 s = sample_photo_rgba(bark_photo, u + u_off, v + v_off, true);
                const float lum = glm::dot(glm::vec3(s), glm::vec3(0.299F, 0.587F, 0.114F));
                const glm::vec3 safe_mean = glm::max(bark_photo.mean_rgb, glm::vec3(0.08F));
                const glm::vec3 ratio = glm::clamp(glm::vec3(s) / safe_mean, glm::vec3(0.25F), glm::vec3(1.85F));
                col = glm::clamp(recipe.bark_color_srgb * ratio, glm::vec3(0.02F), glm::vec3(0.98F));
                h = lum;
                crevice_ao = glm::clamp(0.45F + 0.65F * lum, 0.35F, 1.0F);
                roughness_detail = (0.5F - lum) * 0.18F;
            } else if (birch_style) {
                const float paper = smooth_value_noise_periodic(u, v, 8, 32, recipe.seed + 11U);
                const float lenticel = smooth_value_noise_periodic(u, v, 4, 64, recipe.seed + 37U);
                const float diamond = worley_f2_minus_f1_periodic(u, v, 4, 8, recipe.seed + 91U);
                const float band = std::clamp((lenticel - 0.69F) * 3.8F, 0.0F, 1.0F);
                const float fissure = std::clamp((0.12F - diamond) * 7.0F, 0.0F, 1.0F) *
                                      std::clamp((smooth_value_noise_periodic(u, v, 3, 6, recipe.seed + 5U) - 0.55F) * 3.0F, 0.0F, 1.0F);
                h = 0.68F + 0.14F * paper - 0.34F * band - 0.48F * fissure;
                crevice_ao = 1.0F - 0.42F * band - 0.50F * fissure;
                roughness_detail = 0.16F * std::max(band, fissure);
                col = glm::mix(recipe.bark_color_srgb * (0.86F + 0.20F * paper), glm::vec3(0.14F, 0.12F, 0.11F), std::clamp(band * 0.85F + fissure, 0.0F, 0.92F));
            } else if (pine_style) {
                // Scots pine flaking cinnamon-red bark plates with dark deep seams
                const float warp = (smooth_value_noise_periodic(u, v, 6, 6, recipe.seed + 13U) - 0.5F) * 0.08F;
                const float plate_edge = worley_f2_minus_f1_periodic(u + warp, v + warp * 0.5F, 6, 4, recipe.seed + 7U);
                const float grain = smooth_value_noise_periodic(u, v, 24, 10, recipe.seed + 41U);
                const float furrow = std::clamp((0.14F - plate_edge) * 6.5F, 0.0F, 1.0F);
                h = 0.25F + 0.55F * std::clamp(plate_edge * 2.2F, 0.0F, 1.0F) + 0.16F * grain - 0.35F * furrow;
                crevice_ao = 1.0F - 0.62F * furrow;
                roughness_detail = 0.20F * furrow;
                const glm::vec3 plate_c = glm::mix(recipe.bark_color_srgb, glm::vec3(0.56F, 0.29F, 0.15F), 0.55F) * (0.85F + 0.28F * grain);
                col = glm::mix(plate_c, glm::vec3(0.12F, 0.09F, 0.07F), furrow * 0.85F);
            } else if (date_palm_style) {
                // Interlocking diamond leaf-base scars
                const float su = u * 7.0F;
                const float sv = v * 12.0F;
                const float row = std::floor(sv);
                const float fu = su + (static_cast<int>(row) % 2 == 0 ? 0.0F : 0.5F);
                const float du = std::abs(fu - std::floor(fu) - 0.5F);
                const float dv = std::abs(sv - row - 0.5F);
                const float diamond = 1.0F - std::clamp((du + dv) * 1.15F, 0.0F, 1.0F);
                const float fiber = smooth_value_noise_periodic(u, v, 32, 16, recipe.seed + 53U);
                h = 0.22F + 0.62F * diamond + 0.16F * fiber;
                crevice_ao = 0.42F + 0.58F * diamond;
                roughness_detail = 0.14F * (1.0F - diamond);
                col = recipe.bark_color_srgb * (0.58F + 0.52F * diamond + 0.16F * fiber);
            } else if (coconut_palm_style) {
                const float ring_phase = v * 10.0F + 0.18F * std::sin(u * kTwoPi * 2.0F);
                const float frac = ring_phase - std::floor(ring_phase);
                const float step = std::clamp(frac * 1.35F, 0.0F, 1.0F) * (1.0F - std::pow(frac, 6.0F));
                const float fiber = smooth_value_noise_periodic(u, v, 36, 12, recipe.seed + 19U);
                const float mottle = smooth_value_noise_periodic(u, v, 6, 8, recipe.seed + 61U);
                h = 0.30F + 0.46F * step + 0.24F * fiber;
                crevice_ao = 0.54F + 0.46F * step;
                roughness_detail = 0.14F * (1.0F - mottle);
                col = recipe.bark_color_srgb * (0.68F + 0.38F * step + 0.14F * fiber);
                col = glm::mix(col, col * glm::vec3(1.12F, 1.10F, 1.05F), mottle * 0.28F);
            } else {
                // Deep longitudinal anastomosing bark furrows with moss/grain detail
                const float warp = (smooth_value_noise_periodic(u, v, 8, 4, recipe.seed + 3U) - 0.5F) * 0.09F;
                const float r1 = smooth_ridge_noise_periodic(u + warp, v, 14, 4, recipe.seed + 7U);
                const float r2 = smooth_ridge_noise_periodic(u - warp * 0.5F, v, 28, 9, recipe.seed + 23U);
                const float grain = smooth_value_noise_periodic(u, v, 48, 18, recipe.seed + 71U);
                h = r1 * 0.56F + r2 * 0.28F + grain * 0.16F;
                const float groove = std::clamp((0.48F - h) * 1.85F, 0.0F, 1.0F);
                crevice_ao = 1.0F - 0.62F * groove;
                roughness_detail = 0.16F * groove;
                col = recipe.bark_color_srgb * (0.76F + 0.44F * h - 0.46F * groove);
                if (species == BotanicalSpecies::ancient_oak || species == BotanicalSpecies::hazel_shrub) {
                    const float moss = std::clamp((smooth_value_noise_periodic(u, v, 5, 5, recipe.seed + 83U) - 0.66F) * 3.0F, 0.0F, 1.0F) * (1.0F - groove);
                    col = glm::mix(col, glm::vec3(0.18F, 0.26F, 0.12F), moss * 0.35F);
                }
            }

            if (snow > 0.F) {
                const float flecks = smooth_value_noise_periodic(u,v,37,18,recipe.seed + 159U);
                const float frost = glm::smoothstep(.77F,1.07F,.54F*h + .46F*flecks + .49F*snow) * snow;
                const float drift = smooth_value_noise_periodic(u,v,9,6,recipe.seed + 173U);
                const float facing = exposed ? -std::cos(u*kTwoPi) : -1.F;
                const float depth = facing + .65F*snow + .43F*(drift-.5F) + .29F*(flecks-.5F);
                const float powder = glm::smoothstep(.49F,.94F,depth) * glm::smoothstep(0.F,.34F,snow);
                const float coverage = glm::max(frost, powder);
                col = glm::mix(col,glm::vec3(.86F,.9F,.94F) * (.94F + .10F*flecks),coverage);
                crevice_ao = glm::mix(crevice_ao,1.F,coverage);
                roughness_detail = glm::mix(roughness_detail, .92F - recipe.bark_roughness, coverage);
                h = glm::mix(h + frost * .09F, .67F + .13F*drift + .04F*flecks, powder);
            }
            height_field[static_cast<std::size_t>(y) * res + x] = h;
            const std::size_t idx = (static_cast<std::size_t>(y) * res + x) * 4U;
            out_albedo.pixels[idx + 0U] = to_unorm8(col.r);
            out_albedo.pixels[idx + 1U] = to_unorm8(col.g);
            out_albedo.pixels[idx + 2U] = to_unorm8(col.b);
            out_albedo.pixels[idx + 3U] = 255U;

            out_orm.pixels[idx + 0U] = to_unorm8(std::clamp(crevice_ao, 0.32F, 1.0F));
            out_orm.pixels[idx + 1U] = to_unorm8(std::clamp(recipe.bark_roughness + roughness_detail, minimum_pbr_roughness, 1.0F));
            out_orm.pixels[idx + 2U] = 0U;
            out_orm.pixels[idx + 3U] = 255U;
        }
    }

    constexpr float strength = 2.8F;
    for (std::int32_t y = 0; y < static_cast<std::int32_t>(res); ++y) {
        const std::int32_t ym = (y == 0) ? static_cast<std::int32_t>(res) - 1 : y - 1;
        const std::int32_t yp = (y + 1 == static_cast<std::int32_t>(res)) ? 0 : y + 1;
        for (std::int32_t x = 0; x < static_cast<std::int32_t>(res); ++x) {
            const std::int32_t xm = (x == 0) ? static_cast<std::int32_t>(res) - 1 : x - 1;
            const std::int32_t xp = (x + 1 == static_cast<std::int32_t>(res)) ? 0 : x + 1;
            const float dx = height_field[static_cast<std::size_t>(y) * res + static_cast<std::size_t>(xp)] -
                             height_field[static_cast<std::size_t>(y) * res + static_cast<std::size_t>(xm)];
            const float dy = height_field[static_cast<std::size_t>(yp) * res + static_cast<std::size_t>(x)] -
                             height_field[static_cast<std::size_t>(ym) * res + static_cast<std::size_t>(x)];
            const glm::vec3 n = safe_normalize(glm::vec3(-dx * strength, +dy * strength, 1.0F), glm::vec3(0.0F, 0.0F, 1.0F));
            const std::size_t idx = (static_cast<std::size_t>(y) * res + static_cast<std::size_t>(x)) * 4U;
            out_normal.pixels[idx + 0U] = to_unorm8(n.x * 0.5F + 0.5F);
            out_normal.pixels[idx + 1U] = to_unorm8(n.y * 0.5F + 0.5F);
            out_normal.pixels[idx + 2U] = to_unorm8(n.z * 0.5F + 0.5F);
            out_normal.pixels[idx + 3U] = 255U;
        }
    }
}

void generate_grass_textures(
    const VegetationRecipe& recipe,
    const glm::vec3 tint_srgb,
    IconRgbaImage& out_albedo,
    IconRgbaImage& out_normal,
    IconRgbaImage& out_orm) {
    // Notice grass_vertex.glsl outputs surfaceUv = vec2(side01, 1.0 - height_t):
    // PNG row y = 0 is blade tip (height_t = 1), PNG row y = H - 1 is root (height_t = 0).
    constexpr std::uint32_t res = 256U;
    out_albedo.width = res;
    out_albedo.height = res;
    out_albedo.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    out_normal.width = res;
    out_normal.height = res;
    out_normal.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    out_orm.width = res;
    out_orm.height = res;
    out_orm.pixels.resize(static_cast<std::size_t>(res) * res * 4U);

    auto base_c = glm::mix(recipe.leaf_base_srgb, tint_srgb, 0.35F);
    auto tip_c = glm::mix(recipe.leaf_tip_srgb, tint_srgb * 1.15F, 0.30F);
    float dry = std::clamp(recipe.dryness_amount, 0.0F, 1.0F);
    float autumn = std::clamp(recipe.autumn_amount, 0.0F, 1.0F);
    if (recipe.graph) {
        switch (recipe.graph->season) {
        case Season::spring: tip_c = glm::mix(tip_c,glm::vec3(.64F,.83F,.26F),.52F); autumn = 0; break;
        case Season::summer: autumn = 0; break;
        case Season::autumn: autumn = std::max(autumn,.58F); dry = std::max(dry,.27F); break;
        case Season::winter: autumn = 0; dry = std::max(dry,.72F); break;
        default: break;
        }
    }
    const float gloss = std::clamp(recipe.foliage_gloss, 0.0F, 1.0F);
    const float base_blade_rough = glm::mix(0.88F, 0.30F, gloss);
    std::vector<float> height_field(static_cast<std::size_t>(res) * res, 0.5F);

    for (std::uint32_t y = 0U; y < res; ++y) {
        const float v_img = (static_cast<float>(y) + 0.5F) / static_cast<float>(res);
        const float t_blade = 1.0F - v_img; // 0 = root sheath, 1 = tip
        for (std::uint32_t x = 0U; x < res; ++x) {
            const float side01 = (static_cast<float>(x) + 0.5F) / static_cast<float>(res);
            const float cx = (side01 - 0.5F) * 2.0F; // [-1..1] across blade width

            const float midrib = std::exp(-std::abs(cx) * 9.0F);
            const float ribs = 0.5F + 0.5F * std::cos(cx * kPi * 9.0F);
            const float micro = smooth_value_noise_periodic(side01, v_img, 12, 24, recipe.seed + 17U);

            glm::vec3 col = glm::mix(base_c, tip_c, std::pow(t_blade, 0.85F));
            // Earthy basal sheath darkening and slight golden dried tip progression
            col = glm::mix(glm::mix(base_c * 0.62F, glm::vec3(0.30F, 0.28F, 0.14F), 0.35F), col, std::min(1.0F, t_blade / 0.16F));
            col = glm::mix(col, recipe.leaf_autumn_srgb, autumn * (0.4F + 0.6F * t_blade));
            const float dry_tip = std::clamp(dry * (0.45F + 0.95F * t_blade), 0.0F, 1.0F);
            col = glm::mix(col, recipe.leaf_dry_srgb, dry_tip);
            col *= (0.90F + 0.14F * midrib + 0.08F * ribs + 0.08F * (micro - 0.5F));
            if (recipe.graph) {
                // The two lanes of the relief flank a pale vascular keel.
                // Keep the slow pigment variation visible below the mip at
                // which the parallel fibres become too small to resolve.
                const float outer = glm::smoothstep(.65F,1.F,std::abs(cx));
                const float streak = smooth_value_noise_periodic(side01,v_img,42,3,recipe.seed+613U);
                const float sheath = glm::smoothstep(.045F,.34F,t_blade);
                const float light = glm::smoothstep(.39F,.98F,t_blade);
                const float fade = glm::smoothstep(.82F,1.08F,t_blade+.16F*(streak-.5F));
                const float detail = .78F+.16F*ribs+.22F*midrib+.21F*outer+.28F*streak+.089F*cx;
                col *= detail*(.72F+.19F*sheath+.22F*light);
                col.r += col.g*(.10F+.16F*light)*std::min(1.F,2.1F*recipe.color_variation)*(1.F-dry);
                col += glm::vec3(.121F,.095F,.085F)*(midrib+.58F*outer)*sheath;
                col = glm::mix(col,glm::vec3(.83F,.721F,.395F),fade*(.29F+.57F*dry));
            }
            const float ice = recipe.graph ? recipe.graph->snow * glm::smoothstep(
                .58F,1.30F,t_blade + micro*.38F + recipe.graph->snow*.25F) : 0.F;
            col = glm::mix(col,glm::vec3(.86F,.905F,.935F),ice);

            const float h = 0.35F + 0.32F * (1.0F - cx * cx) + 0.22F * midrib + 0.11F * ribs;
            height_field[static_cast<std::size_t>(y) * res + x] = h;

            const std::size_t idx = (static_cast<std::size_t>(y) * res + x) * 4U;
            out_albedo.pixels[idx + 0U] = to_unorm8(col.r);
            out_albedo.pixels[idx + 1U] = to_unorm8(col.g);
            out_albedo.pixels[idx + 2U] = to_unorm8(col.b);
            out_albedo.pixels[idx + 3U] = 255U;

            const float blade_ao = 0.78F + 0.22F * std::min(1.0F, t_blade * 3.0F);
            const float blade_rough = std::clamp(
                glm::mix(base_blade_rough + 0.08F * ribs, 0.88F, dry_tip),
                minimum_pbr_roughness,
                1.0F);
            out_orm.pixels[idx + 0U] = to_unorm8(blade_ao);
            out_orm.pixels[idx + 1U] = to_unorm8(glm::mix(blade_rough,.68F,ice));
            out_orm.pixels[idx + 2U] = 0U;
            out_orm.pixels[idx + 3U] = 255U;
        }
    }

    const float strength = recipe.graph ? 4.75F : 2.4F;
    for (std::int32_t y = 0; y < static_cast<std::int32_t>(res); ++y) {
        const std::int32_t ym = std::max(0, y - 1);
        const std::int32_t yp = std::min(static_cast<std::int32_t>(res) - 1, y + 1);
        for (std::int32_t x = 0; x < static_cast<std::int32_t>(res); ++x) {
            const std::int32_t xm = std::max(0, x - 1);
            const std::int32_t xp = std::min(static_cast<std::int32_t>(res) - 1, x + 1);
            const float dx = height_field[static_cast<std::size_t>(y) * res + static_cast<std::size_t>(xp)] -
                             height_field[static_cast<std::size_t>(y) * res + static_cast<std::size_t>(xm)];
            const float dy = height_field[static_cast<std::size_t>(yp) * res + static_cast<std::size_t>(x)] -
                             height_field[static_cast<std::size_t>(ym) * res + static_cast<std::size_t>(x)];
            const glm::vec3 n = safe_normalize(glm::vec3(-dx * strength, +dy * strength, 1.0F), glm::vec3(0.0F, 0.0F, 1.0F));
            const std::size_t idx = (static_cast<std::size_t>(y) * res + static_cast<std::size_t>(x)) * 4U;
            out_normal.pixels[idx + 0U] = to_unorm8(n.x * 0.5F + 0.5F);
            out_normal.pixels[idx + 1U] = to_unorm8(n.y * 0.5F + 0.5F);
            out_normal.pixels[idx + 2U] = to_unorm8(n.z * 0.5F + 0.5F);
            out_normal.pixels[idx + 3U] = 255U;
        }
    }
}

[[nodiscard]] CookedModelMaterial make_bark_material() {
    CookedModelMaterial mat{};
    mat.relative_path = "materials/bark.nanematerial.json";
    mat.name = "bark";
    mat.factors = PbrMaterial{
        .base_color = glm::vec4(1.0F, 1.0F, 1.0F, 1.0F),
        .metallic = 0.0F,
        .roughness = 1.0F, // Absolute roughness is already baked into ORM green.
        .ambient_occlusion = 1.0F,
        .reserved = 0.0F,
        .ior = 1.5F,
        .model = MaterialModel::standard,
        .subsurface_profile = SubsurfaceProfile::none,
        .subsurface_strength = 0.0F,
    };
    mat.base_color_texture = "textures/bark_albedo.nanetexture.json";
    mat.normal_texture = "textures/bark_normal.nanetexture.json";
    mat.metallic_roughness_texture = "textures/bark_orm.nanetexture.json";
    mat.coverage = material_coverage_packed_ao_bit;
    return mat;
}

[[nodiscard]] std::uint32_t pack_alpha_cutoff_bits(const float cutoff) noexcept {
    return static_cast<std::uint32_t>(std::lround(std::clamp(cutoff, 0.0F, 1.0F) * 65535.0F)) << 16U;
}

[[nodiscard]] float unpack_alpha_cutoff(const std::uint32_t coverage) noexcept {
    return static_cast<float>(coverage >> 16U) / 65535.0F;
}

[[nodiscard]] CookedModelMaterial make_foliage_material(const VegetationRecipe& recipe) {
    CookedModelMaterial mat{};
    mat.relative_path = "materials/foliage.nanematerial.json";
    mat.name = "foliage";
    mat.factors = PbrMaterial{
        .base_color = glm::vec4(1.0F, 1.0F, 1.0F, 1.0F),
        .metallic = 0.0F,
        .roughness = 1.0F,
        .ambient_occlusion = 1.0F,
        .reserved = 0.0F,
        .ior = glm::mix(1.14F, 1.58F, std::clamp(recipe.foliage_gloss, 0.0F, 1.0F)),
        .model = MaterialModel::subsurface,
        .subsurface_profile = SubsurfaceProfile::foliage,
        .subsurface_strength = recipe.subsurface_strength,
    };
    mat.base_color_texture = "textures/foliage_atlas.nanetexture.json";
    mat.normal_texture = "textures/foliage_normal.nanetexture.json";
    mat.metallic_roughness_texture = "textures/foliage_orm.nanetexture.json";
    mat.coverage = material_coverage_alpha_mask_bit |
                   material_coverage_two_sided_bit |
                   material_coverage_packed_ao_bit |
                   pack_alpha_cutoff_bits(recipe.alpha_cutoff);
    return mat;
}

[[nodiscard]] CookedModelMaterial make_gpu_grass_material(
    const VegetationRecipe& recipe,
    const glm::vec3 average_tint_srgb) {
    (void)average_tint_srgb;
    CookedModelMaterial mat{};
    mat.relative_path = "materials/grass_blade.nanematerial.json";
    mat.name = "grass_blade";
    mat.factors = PbrMaterial{
        .base_color = glm::vec4(1.0F, 1.0F, 1.0F, 1.0F),
        .metallic = 0.0F,
        .roughness = 1.0F,
        .ambient_occlusion = 1.0F,
        .reserved = 0.0F,
        .ior = glm::mix(1.14F, 1.58F, std::clamp(recipe.foliage_gloss, 0.0F, 1.0F)),
        .model = MaterialModel::gpu_grass,
        .subsurface_profile = SubsurfaceProfile::foliage,
        .subsurface_strength = recipe.subsurface_strength,
    };
    mat.base_color_texture = "textures/grass_albedo.nanetexture.json";
    mat.normal_texture = "textures/grass_normal.nanetexture.json";
    mat.metallic_roughness_texture = "textures/grass_orm.nanetexture.json";
    mat.coverage = material_coverage_two_sided_bit | material_coverage_packed_ao_bit;
    return mat;
}

void add_canopy_cloud_cards(
    std::vector<FoliageClusterSpec>& out_clusters,
    Pcg32& rng,
    const VegetationRecipe& recipe,
    const BotanicalSpecies species,
    const glm::vec3 lobe_center,
    const float lobe_radius_xz,
    const float lobe_radius_y,
    const float card_half_size,
    const float card_length_ratio,
    const std::uint32_t card_count,
    const std::uint32_t lod,
    const float tree_height,
    const float canopy_radius,
    const bool downward_weep) {
    if (recipe.foliage_mode == VegetationFoliageMode::bare || card_count == 0U) {
        return;
    }

    const std::uint32_t cols = (lod == 0U) ? 2U : 1U;
    const std::uint32_t rows = (lod == 0U) ? 2U : ((lod == 1U) ? 2U : 1U);
    const float golden = 2.3999632F;
    const float az_offset = rng.range(0.0F, kTwoPi);

    for (std::uint32_t i = 0U; i < card_count; ++i) {
        const float u01 = (static_cast<float>(i) + 0.5F) / static_cast<float>(card_count);
        // Sample upper hemisphere / mid-belly dome (avoid flat bottom underside)
        const float cos_phi = std::clamp(-0.28F + 1.24F * u01 + rng.range(-0.08F, 0.08F), -0.35F, 0.96F);
        const float sin_phi = std::sqrt(std::max(0.02F, 1.0F - cos_phi * cos_phi));
        const float theta = az_offset + static_cast<float>(i) * golden + rng.range(-0.24F, 0.24F);
        const glm::vec3 shell_dir(std::cos(theta) * sin_phi, cos_phi, std::sin(theta) * sin_phi);

        const float radial_fill = rng.range(0.55F, 0.98F);
        const glm::vec3 anchor = lobe_center + glm::vec3(
            shell_dir.x * lobe_radius_xz * radial_fill,
            shell_dir.y * lobe_radius_y * radial_fill,
            shell_dir.z * lobe_radius_xz * radial_fill);

        const float h01 = std::clamp(anchor.y / std::max(0.4F, tree_height), 0.0F, 1.0F);
        const float r01 = std::clamp(glm::length(glm::vec2(anchor.x, anchor.z)) / std::max(0.3F, canopy_radius), 0.0F, 1.0F);
        const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
            recipe, anchor, h01, r01, rng.next_01(), false);
        if (app.pruned) {
            continue;
        }

        const float pitch_bias = downward_weep ? rng.range(-0.65F, -0.10F) : rng.range(0.05F, 0.42F);
        const glm::vec3 dir = safe_normalize(
            glm::vec3(shell_dir.x, shell_dir.y * 0.55F + pitch_bias, shell_dir.z),
            glm::vec3(0.0F, 1.0F, 0.0F));
        const float size_jit = rng.range(0.86F, 1.16F);
        const float hw = card_half_size * size_jit;

        FoliageClusterSpec spec{};
        spec.center = anchor - dir * (hw * 0.35F);
        spec.lobe_center = lobe_center;
        spec.forward_dir = dir;
        spec.up_hint = downward_weep
            ? safe_normalize(glm::vec3(shell_dir.x * 0.25F, 1.0F, shell_dir.z * 0.25F), glm::vec3(0.0F, 1.0F, 0.0F))
            : safe_normalize(glm::vec3(0.0F, 1.0F, 0.0F) + shell_dir * 0.35F, glm::vec3(0.0F, 1.0F, 0.0F));
        spec.half_extent = hw;
        spec.length_ratio = card_length_ratio * rng.range(0.92F, 1.10F);
        spec.arch_camber = hw * (downward_weep ? 0.14F : 0.22F);
        spec.gravity_droop = hw * (downward_weep ? 0.46F : 0.26F);
        spec.lateral_cup = hw * ((species == BotanicalSpecies::silver_birch) ? 0.16F : 0.14F);
        spec.spherize_weight = 0.50F;
        spec.roll_angle = rng.range(-0.75F, 0.75F);
        spec.color_srgb = app.color_srgb;
        spec.ao_factor = app.ao;
        spec.dryness = app.dryness;
        spec.card_cols = cols;
        spec.card_rows = rows;
        out_clusters.push_back(spec);
    }
}

void add_branch_segment_recursive(
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters,
    Pcg32& rng,
    const VegetationRecipe& recipe,
    const BotanicalSpecies species,
    const glm::vec3 origin,
    const glm::vec3 dir,
    const float length,
    const float start_radius,
    const float end_radius,
    const std::uint32_t level,
    const std::uint32_t max_levels,
    const std::uint32_t lod,
    const std::uint32_t ring_segments,
    const std::uint32_t spine_steps,
    const float tree_height) {
    std::vector<glm::vec3> pts(static_cast<std::size_t>(spine_steps) + 1U);
    std::vector<float> rads(static_cast<std::size_t>(spine_steps) + 1U);
    glm::vec3 cur = origin;
    glm::vec3 d = safe_normalize(dir, glm::vec3(0.0F, 1.0F, 0.0F));
    const float step_len = length / static_cast<float>(spine_steps);
    const glm::vec3 sway_a = safe_normalize(
        glm::vec3(rng.range(-1.0F, 1.0F), 0.0F, rng.range(-1.0F, 1.0F)),
        glm::vec3(1.0F, 0.0F, 0.0F));
    const glm::vec3 sway_b = safe_normalize(glm::cross(d, sway_a), glm::vec3(0.0F, 0.0F, 1.0F));
    const float gnarled = (species == BotanicalSpecies::ancient_oak) ? 0.22F : ((species == BotanicalSpecies::silver_birch) ? 0.08F : 0.13F);
    const float twist_phase = rng.range(0.0F, kTwoPi);
    const bool is_birch = (species == BotanicalSpecies::silver_birch);
    const bool weeping_shoot = is_birch && (level >= 2U);

    for (std::uint32_t s = 0U; s <= spine_steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(spine_steps);
        pts[s] = cur;
        // Organic pipe-model exponential taper with slight node bulge near fork base
        const float base_collar = (s == 0U && level <= 2U) ? 1.12F : 1.0F;
        rads[s] = std::max(0.0035F, glm::mix(start_radius * base_collar, end_radius, std::pow(t, 0.85F)));
        if (s < spine_steps) {
            const float wave = std::sin(t * kTwoPi + twist_phase) * gnarled;
            const float wave_b = std::cos(t * kPi * 1.5F + twist_phase) * (gnarled * 0.65F);
            const float droop_lift = weeping_shoot
                ? (-0.52F * t - recipe.branch_droop * 0.25F)
                : (-recipe.branch_droop * 0.32F * (t - 0.22F) + recipe.trunk_curve * 0.08F * std::sin(t * kPi));
            d = safe_normalize(
                d + sway_a * wave + sway_b * wave_b + glm::vec3(0.0F, droop_lift, 0.0F),
                d);
            cur += d * step_len;
        }
    }
    bark_mesh.append_tube_strip(pts, rads, ring_segments, 1.4F, 0.0F, 0.0F, 0.0F, 5U, 1.0F);

    if (recipe.buttress_reach_meters > 0.0F && level == 1U && lod <= 2U) {
        const glm::vec3 anchor = pts[spine_steps * 2U / 3U];
        const float drop = anchor.y * (0.55F + 0.28F * std::sin(twist_phase));
        const glm::vec3 down(0.0F, -drop, 0.0F);
        const std::array positions{anchor, anchor + down * 0.24F + sway_a * 0.12F,
            anchor + down * 0.66F - sway_a * 0.15F, anchor + down};
        const float radius = std::min(0.11F, start_radius * 0.20F);
        const std::array radii{radius, radius * 0.72F, radius * 0.40F, radius * 0.09F};
        bark_mesh.append_tube_strip(positions, radii, lod == 0U ? 6U : 4U, 1.4F);
    }
    if (level < max_levels) {
        const std::uint32_t child_count = (level == 1U)
            ? ((lod >= 2U) ? 2U : (species == BotanicalSpecies::ancient_oak ? 4U : 3U))
            : ((lod == 0U && level == 2U) ? 3U : 2U);
        const glm::vec3 ortho_a = safe_normalize(glm::cross(d, glm::vec3(0.0F, 1.0F, 0.0F)), glm::vec3(1.0F, 0.0F, 0.0F));
        const glm::vec3 ortho_b = safe_normalize(glm::cross(d, ortho_a), glm::vec3(0.0F, 0.0F, 1.0F));
        const float base_az = rng.range(0.0F, kTwoPi);
        for (std::uint32_t c = 0U; c < child_count; ++c) {
            const bool terminal_fork = (c + 1U == child_count);
            const float attach_t = terminal_fork
                ? rng.range(0.86F, 0.98F)
                : (0.42F + 0.44F * (static_cast<float>(c) / static_cast<float>(std::max(1U, child_count - 1U))));
            const auto pt_idx = std::min<std::size_t>(
                pts.size() - 1U,
                static_cast<std::size_t>(std::lround(attach_t * static_cast<float>(spine_steps))));
            const float azimuth = base_az + static_cast<float>(c) * (kTwoPi / static_cast<float>(child_count)) + rng.range(-0.35F, 0.35F);
            const float spread = 0.42F + recipe.branch_spread * (is_birch ? 0.32F : 0.56F);
            const float lift = is_birch ? ((level == 1U) ? 0.34F : -0.18F)
                                        : (species == BotanicalSpecies::ancient_oak ? 0.14F : 0.24F);
            const glm::vec3 c_dir = safe_normalize(
                d + (ortho_a * std::cos(azimuth) + ortho_b * std::sin(azimuth)) * spread + glm::vec3(0.0F, lift, 0.0F),
                d);
            const float c_len = length * (terminal_fork ? 0.72F : rng.range(0.54F, 0.68F));
            const float c_r0 = std::max(0.005F, rads[pt_idx] * 0.76F);
            const float c_r1 = std::max(0.0035F, end_radius * 0.58F);
            add_branch_segment_recursive(
                bark_mesh,
                out_clusters,
                rng,
                recipe,
                species,
                pts[pt_idx],
                c_dir,
                c_len,
                c_r0,
                c_r1,
                level + 1U,
                max_levels,
                lod,
                std::max(4U, ring_segments - 1U),
                std::max(2U, spine_steps - 1U),
                tree_height);
        }
    }

    // Attach volumetric foliage dome cloudlet(s) on twig-bearing levels
    const std::uint32_t twig_level = (lod >= 2U) ? 1U : std::min(max_levels, 2U);
    if (recipe.foliage_mode != VegetationFoliageMode::bare && level >= twig_level) {
        const float density_mul = (recipe.foliage_mode == VegetationFoliageMode::sparse ? 0.44F : 1.0F) * recipe.foliage_density;
        const std::uint32_t lobes_on_branch = (level == max_levels || lod >= 2U) ? 2U : 1U;
        const float lod_count_scale = (lod == 0U) ? 1.0F : ((lod == 1U) ? 0.58F : ((lod == 2U) ? 0.28F : 0.14F));
        const float level_card_base = (species == BotanicalSpecies::ancient_oak)
            ? ((level == max_levels) ? 9.0F : 5.5F)
            : ((level == max_levels) ? 11.0F : 7.0F);
        const std::uint32_t cards_per_lobe = std::max(
            2U,
            static_cast<std::uint32_t>(std::lround(level_card_base * density_mul * lod_count_scale)));

        const float base_card_hw = ((species == BotanicalSpecies::silver_birch) ? 0.28F : ((species == BotanicalSpecies::ancient_oak) ? 0.38F : 0.34F))
            * (0.72F + 0.16F * recipe.canopy_radius_meters) * recipe.cluster_scale;
        const float card_aspect = is_birch ? 1.32F : 1.12F;

        for (std::uint32_t lb = 0U; lb < lobes_on_branch; ++lb) {
            const float lt = (lobes_on_branch == 1U) ? 0.85F : (0.58F + 0.38F * static_cast<float>(lb));
            const auto pt_idx = std::min<std::size_t>(
                pts.size() - 1U,
                static_cast<std::size_t>(std::lround(lt * static_cast<float>(spine_steps))));
            const glm::vec3 lobe_offset(
                rng.range(-0.18F, 0.18F) * recipe.canopy_radius_meters,
                rng.range(-0.08F, 0.16F) * recipe.canopy_radius_meters,
                rng.range(-0.18F, 0.18F) * recipe.canopy_radius_meters);
            const glm::vec3 lobe_c = pts[pt_idx] + lobe_offset;
            const float lobe_rxz = (0.34F + 0.22F * recipe.canopy_radius_meters) * recipe.cluster_scale * (is_birch ? 0.84F : 1.08F);
            const float lobe_ry = lobe_rxz * ((species == BotanicalSpecies::ancient_oak) ? 0.68F : (is_birch ? 1.10F : 0.85F));

            add_canopy_cloud_cards(
                out_clusters,
                rng,
                recipe,
                species,
                lobe_c,
                lobe_rxz,
                lobe_ry,
                base_card_hw,
                card_aspect,
                cards_per_lobe,
                lod,
                tree_height,
                recipe.canopy_radius_meters,
                is_birch && (level >= 2U));
        }
    }
}

// Ribbon-like roots merge into the trunk and descend below the soil at their tips.
// Each ridge has a rounded crest and two different facing normals in grazing light.
void append_buttress_roots(MeshAccumulator& mesh, const VegetationRecipe& recipe, std::uint32_t lod) {
    Pcg32 roots(recipe.seed ^ 0x74b13aU);
    const std::uint32_t sections = lod < 2U ? 9U : (lod < 4U ? 5U : 3U);
    const float radius = recipe.trunk_radius_meters;
    for (std::uint32_t root = 0; root < 7; ++root) {
        const float angle = static_cast<float>(root) * (kTwoPi / 7.0F) + roots.range(-0.17F, 0.17F);
        const glm::vec3 along(std::cos(angle), 0.0F, std::sin(angle));
        const glm::vec3 side(-along.z, 0.0F, along.x);
        const float reach = recipe.buttress_reach_meters * roots.range(0.75F, 1.18F);
        const float shoulder = std::min(recipe.height_meters * 0.28F, reach * roots.range(0.64F, 0.95F));
        const float bend = roots.range(-0.18F, 0.18F) * reach;
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (std::uint32_t i = 0; i <= sections; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(sections);
            const float u = 1.0F - t;
            const glm::vec3 center = along * (radius * 0.48F + t * reach) + side * (std::sin(t * kPi) * bend);
            const float height = shoulder * u * u + radius * 0.12F * u;
            const float width = radius * (0.03F + 0.54F * u);
            for (int j = -2; j <= 2; ++j) {
                const float v = static_cast<float>(j) * 0.5F;
                const float y = height * (1.0F - v * v) - 0.07F;
                const glm::vec3 n = safe_normalize(side * (2.0F * v * height) +
                    glm::vec3(0.0F, width, 0.0F) + along * (2.0F * shoulder * u * width / reach),
                    glm::vec3(0,1,0));
                static_cast<void>(mesh.add_vertex(center + side * (width * v) + glm::vec3(0,y,0),
                    n, {t * reach * 0.7F, (y + width * v) * 0.9F}, compute_tangent_from_normal(n, along)));
            }
            if (i == 0) continue;
            const auto row = base + (i - 1U) * 5U;
            for (std::uint32_t j = 0; j < 4; ++j) {
                mesh.add_triangle_ccw(row+j, row+j+1U, row+j+6U);
                mesh.add_triangle_ccw(row+j, row+j+6U, row+j+5U);
            }
        }
    }
}

// One continuous Bezier centreline defines the wood and every child socket.
// Sampling fewer rings at distance cannot move the parent or reseed its children.
void append_forked_limb(MeshAccumulator& bark, std::vector<FoliageClusterSpec>& leaves,
    const VegetationRecipe& r, BotanicalSpecies species, std::uint32_t lod, std::uint32_t depth,
    std::uint32_t seed, glm::vec3 base, glm::vec3 heading, float length, float radius) {
    Pcg32 rng(seed);
    const glm::vec3 up(0,1,0);
    const glm::vec3 side = safe_normalize(glm::cross(heading, up), glm::vec3(1,0,0));
    const float bend = r.fork_asymmetry * rng.range(-0.39F, 0.39F);
    const glm::vec3 p1 = base + length * (0.28F * heading + up * 0.13F);
    const glm::vec3 p2 = base + length * (0.71F * heading + side * bend - up * (0.08F + r.branch_droop * 0.18F));
    const glm::vec3 end = base + length * (heading + side * (0.65F * bend) + up * rng.range(0.02F,0.30F));
    const auto point = [&](float t) {
        const float s = 1.0F - t;
        return s*s*s*base + 3.0F*s*s*t*p1 + 3.0F*s*t*t*p2 + t*t*t*end;
    };
    const bool terminal = depth + 1U >= r.branch_levels;
    const std::uint32_t steps = std::max(2U, 8U - lod - std::min(depth, 2U));
    const std::uint32_t sides = std::max(3U, 10U - lod - std::min(depth * 2U, 4U));
    if (depth == 0U || lod + depth <= 5U) {
        std::array<glm::vec3,9> points{};
        std::array<float,9> radii{};
        for (std::uint32_t j=0; j<=steps; ++j) {
            const float t = static_cast<float>(j) / static_cast<float>(steps);
            points[j] = point(t);
            radii[j] = radius * (1.0F - t * (terminal ? 0.94F : 0.69F) + 0.22F * std::exp(-14.0F*t));
        }
        bark.append_tube_strip(std::span(points).first(steps+1U), std::span(radii).first(steps+1U), sides, 1.1F);
    }
    if (!terminal) {
        const std::uint32_t count = depth == 0U ? 3U : 2U;
        for (std::uint32_t j=0; j<count; ++j) {
            const float t = (static_cast<float>(j)+1.0F)/(static_cast<float>(count)+0.25F) + rng.range(-.045F,.045F);
            const glm::vec3 tangent = safe_normalize(point(t+.015F)-point(t-.015F), heading);
            const glm::vec3 sideways = safe_normalize(glm::cross(tangent, up), side);
            const float spread = rng.range(.57F,1.22F) * r.branch_spread * (j%2U == 0U ? 1.0F : -1.0F);
            const glm::vec3 dir = safe_normalize(tangent*.70F + sideways*spread + up*rng.range(.10F,.60F), tangent);
            const float child_length = length * rng.range(.48F,.73F);
            append_forked_limb(bark, leaves, r, species, lod, depth+1, rng.next_u32(), point(t), dir,
                child_length, radius * (1.0F - .65F*t) * .67F);
        }
    }
    if (depth == 0U && r.buttress_reach_meters > 0.0F && lod <= 2U) {
        const auto socket = point(.67F);
        const float drop = socket.y * rng.range(.40F,.91F);
        const std::array roots{socket, socket - up*drop*.34F + side*.13F, socket-up*drop*.73F-side*.10F, socket-up*drop};
        const std::array widths{radius*.19F,radius*.107F,radius*.066F,radius*.013F};
        bark.append_tube_strip(roots,widths,lod == 0 ? 6U : 4U,1.0F);
    }
    // Coarse crown cards are selected from LOD0 after the bark pass.
    if (lod == 0U && (terminal || depth > 0U) && r.foliage_mode != VegetationFoliageMode::bare) {
        const float density = r.foliage_density * (r.foliage_mode == VegetationFoliageMode::sparse ? .44F : 1.0F);
        const auto cards = static_cast<std::uint32_t>(std::max(1.0F,std::round((terminal ? 13.0F : 6.0F)*density)));
        const float leaf_size = (.26F+.074F*r.canopy_radius_meters)*r.cluster_scale;
        add_canopy_cloud_cards(leaves,rng,r,species,point(.87F),1.45F*leaf_size,.66F*leaf_size,
            leaf_size,1.39F,cards,lod,r.height_meters,r.canopy_radius_meters,false);
    }
}

void build_broadleaf_tree_lod(
    const VegetationRecipe& recipe,
    const std::uint32_t lod,
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters) {
    Pcg32 rng(recipe.seed);
    const BotanicalSpecies species = classify_botanical_species(recipe);
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSegs{12U, 8U, 6U, 4U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSteps{12U, 8U, 6U, 4U, 3U, 2U};
    constexpr std::array<std::uint32_t, model_lod_count> kBranchSegs{7U, 5U, 4U, 3U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kBranchSteps{6U, 4U, 3U, 2U, 2U, 1U};

    const std::uint32_t trunk_steps = kTrunkSteps[lod];
    const float trunk_top_frac = (species == BotanicalSpecies::silver_birch) ? 0.82F
                                                                            : ((species == BotanicalSpecies::ancient_oak) ? 0.62F : 0.72F);
    const float main_height = recipe.height_meters * trunk_top_frac;
    const float lean_angle = rng.range(0.0F, kTwoPi);
    const glm::vec3 lean_dir(std::cos(lean_angle), 0.0F, std::sin(lean_angle));
    const float buttress_amp = (species == BotanicalSpecies::ancient_oak) ? 0.36F
                                                                          : ((species == BotanicalSpecies::sugar_maple) ? 0.24F : 0.14F);

    std::vector<glm::vec3> trunk_pts(static_cast<std::size_t>(trunk_steps) + 1U);
    std::vector<float> trunk_rad(static_cast<std::size_t>(trunk_steps) + 1U);
    for (std::uint32_t i = 0U; i <= trunk_steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(trunk_steps);
        const float y = t * main_height - (i == 0U ? 0.03F : 0.0F);
        const float bend = recipe.trunk_curve * 0.48F * std::sin(t * kPi) + recipe.trunk_lean * 0.62F * t * t;
        const float perp_wiggle = (species == BotanicalSpecies::ancient_oak) ? (0.14F * std::sin(t * kTwoPi * 1.3F)) : 0.0F;
        trunk_pts[i] = glm::vec3(
            lean_dir.x * bend - lean_dir.z * perp_wiggle,
            y,
            lean_dir.z * bend + lean_dir.x * perp_wiggle);
        const float flare = (t < 0.22F) ? (recipe.trunk_flare * (1.0F - t / 0.22F) * (1.0F - t / 0.22F)) : 0.0F;
        trunk_rad[i] = recipe.trunk_radius_meters * (std::max(0.18F, 1.0F - 0.72F * t) + flare);
    }
    bark_mesh.append_tube_strip(trunk_pts, trunk_rad, kTrunkSegs[lod], 1.4F, 0.0F, 0.0F, buttress_amp, 5U, 2.0F);

    if (recipe.buttress_reach_meters > 0.0F) append_buttress_roots(bark_mesh, recipe, lod);

    if (recipe.fork_asymmetry > 0.0F) {
        for (std::uint32_t b=0; b<recipe.primary_branches; ++b) {
            Pcg32 branch(recipe.seed * 17U + b * 104729U);
            const float progress = static_cast<float>(b) / static_cast<float>(recipe.primary_branches-1U);
            const float t = .34F + .65F*progress;
            const float y = t*main_height;
            const float bend = recipe.trunk_curve*.48F*std::sin(t*kPi) + recipe.trunk_lean*.62F*t*t;
            const float wiggle = species == BotanicalSpecies::ancient_oak ? .14F*std::sin(t*kTwoPi*1.3F) : 0.0F;
            const glm::vec3 base(lean_dir.x*bend-lean_dir.z*wiggle, y, lean_dir.z*bend+lean_dir.x*wiggle);
            const float az = b*2.3999632F + lean_angle + branch.range(-.56F,.56F)*recipe.fork_asymmetry;
            const glm::vec3 dir = safe_normalize(glm::vec3(std::cos(az)*recipe.branch_spread,
                .24F+progress*.58F+branch.range(-.08F,.38F), std::sin(az)*recipe.branch_spread), lean_dir);
            const float reach = recipe.canopy_radius_meters * (1.06F-.20F*progress) *
                (1.0F+recipe.fork_asymmetry*branch.range(-.27F,.36F));
            const float radius = recipe.trunk_radius_meters*(.74F-.40F*progress);
            append_forked_limb(bark_mesh,out_clusters,recipe,species,lod,0U,branch.next_u32(),base,dir,reach,radius);
        }
        return;
    }

    // Occasional twin sister leader on silver birch for authentic multi-stem clump silhouette
    if (species == BotanicalSpecies::silver_birch && (recipe.seed % 2U == 0U) && lod <= 2U) {
        const float twin_az = lean_angle + 2.1F;
        const glm::vec3 twin_lean(std::cos(twin_az), 0.0F, std::sin(twin_az));
        std::vector<glm::vec3> twin_pts(static_cast<std::size_t>(trunk_steps) + 1U);
        std::vector<float> twin_rad(static_cast<std::size_t>(trunk_steps) + 1U);
        const float twin_h = main_height * 0.88F;
        for (std::uint32_t i = 0U; i <= trunk_steps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(trunk_steps);
            const float spread_out = (0.14F + 0.55F * std::pow(t, 0.75F)) * (recipe.trunk_radius_meters * 4.5F + 0.25F);
            twin_pts[i] = glm::vec3(twin_lean.x * spread_out, t * twin_h - (i == 0U ? 0.03F : 0.0F), twin_lean.z * spread_out);
            twin_rad[i] = recipe.trunk_radius_meters * 0.68F * std::max(0.18F, 1.0F - 0.74F * t);
        }
        bark_mesh.append_tube_strip(twin_pts, twin_rad, std::max(4U, kTrunkSegs[lod] - 2U), 1.4F, 0.0F, 0.0F, 0.10F, 4U, 2.0F);
    }

    const std::uint32_t branches = (lod >= 3U) ? std::max(2U, recipe.primary_branches / 2U)
                                                : ((lod == 2U) ? std::max(3U, (recipe.primary_branches * 2U) / 3U)
                                                               : recipe.primary_branches);
    const std::uint32_t max_levels = (lod <= 1U) ? recipe.branch_levels : ((lod == 2U) ? std::min(recipe.branch_levels, 2U) : 1U);
    const float attach_min = (species == BotanicalSpecies::ancient_oak) ? 0.36F : 0.44F;

    for (std::uint32_t b = 0U; b < branches; ++b) {
        const float b_frac = static_cast<float>(b) / static_cast<float>(std::max(1U, branches - 1U));
        const float t_attach = attach_min + (0.98F - attach_min) * b_frac;
        const auto pt_idx = std::min<std::size_t>(
            trunk_pts.size() - 1U,
            static_cast<std::size_t>(std::lround(t_attach * static_cast<float>(trunk_steps))));
        const float az = (static_cast<float>(b) * 2.3999632F) + rng.range(-0.22F, 0.22F);
        const float y_lift = (species == BotanicalSpecies::silver_birch)
            ? rng.range(0.68F, 1.05F)
            : ((species == BotanicalSpecies::ancient_oak) ? rng.range(0.28F, 0.62F) : rng.range(0.45F, 0.78F));
        const glm::vec3 b_dir = safe_normalize(glm::vec3(
            std::cos(az) * recipe.branch_spread,
            y_lift,
            std::sin(az) * recipe.branch_spread), glm::vec3(0.0F, 1.0F, 0.0F));
        const float crown_taper = 1.0F - 0.25F * b_frac;
        const float b_len = recipe.canopy_radius_meters * rng.range(0.76F, 1.08F) * crown_taper;
        add_branch_segment_recursive(
            bark_mesh,
            out_clusters,
            rng,
            recipe,
            species,
            trunk_pts[pt_idx],
            b_dir,
            b_len,
            trunk_rad[pt_idx] * 0.65F,
            0.018F,
            1U,
            max_levels,
            lod,
            kBranchSegs[lod],
            kBranchSteps[lod],
            recipe.height_meters);
    }

    // Crown apex scaffold so the upper silhouette is always lush & rounded
    if (recipe.foliage_mode != VegetationFoliageMode::bare) {
        const float density_mul = (recipe.foliage_mode == VegetationFoliageMode::sparse ? 0.45F : 1.0F) * recipe.foliage_density;
        const float lod_scale = (lod == 0U) ? 1.0F : ((lod == 1U) ? 0.60F : ((lod == 2U) ? 0.30F : 0.16F));
        const std::uint32_t apex_cards = std::max(2U, static_cast<std::uint32_t>(std::lround(14.0F * density_mul * lod_scale)));
        const glm::vec3 crown_apex = trunk_pts.back() + glm::vec3(0.0F, recipe.height_meters * 0.16F, 0.0F);
        add_canopy_cloud_cards(
            out_clusters,
            rng,
            recipe,
            species,
            crown_apex,
            recipe.canopy_radius_meters * 0.56F,
            recipe.height_meters * 0.20F,
            (0.32F + 0.15F * recipe.canopy_radius_meters) * recipe.cluster_scale,
            (species == BotanicalSpecies::silver_birch) ? 1.28F : 1.10F,
            apex_cards,
            lod,
            recipe.height_meters,
            recipe.canopy_radius_meters,
            false);
    }
}

void build_conifer_tree_lod(
    const VegetationRecipe& recipe,
    const std::uint32_t lod,
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters) {
    Pcg32 rng(recipe.seed);
    const BotanicalSpecies species = classify_botanical_species(recipe);
    const bool is_pine = (species == BotanicalSpecies::nordic_pine);
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSegs{10U, 8U, 5U, 4U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSteps{14U, 9U, 6U, 4U, 3U, 2U};
    constexpr std::array<std::uint32_t, model_lod_count> kLimbSegs{5U, 4U, 3U, 3U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kLimbSteps{5U, 4U, 3U, 2U, 2U, 1U};

    const std::uint32_t trunk_steps = kTrunkSteps[lod];
    const glm::vec3 lean_dir(std::cos(rng.range(0.0F, kTwoPi)), 0.0F, std::sin(rng.range(0.0F, kTwoPi)));

    std::vector<glm::vec3> trunk_pts(static_cast<std::size_t>(trunk_steps) + 1U);
    std::vector<float> trunk_rad(static_cast<std::size_t>(trunk_steps) + 1U);
    for (std::uint32_t i = 0U; i <= trunk_steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(trunk_steps);
        const float y = t * recipe.height_meters * 0.96F - (i == 0U ? 0.025F : 0.0F);
        const float bend = recipe.trunk_curve * 0.25F * std::sin(t * kPi) + recipe.trunk_lean * 0.30F * t * t;
        trunk_pts[i] = glm::vec3(lean_dir.x * bend, y, lean_dir.z * bend);
        const float flare = (t < 0.18F) ? (recipe.trunk_flare * (1.0F - t / 0.18F)) : 0.0F;
        trunk_rad[i] = recipe.trunk_radius_meters * (std::max(0.05F, 1.0F - 0.94F * t) + flare);
    }
    bark_mesh.append_tube_strip(trunk_pts, trunk_rad, kTrunkSegs[lod], 1.6F, 0.0F, 0.0F, 0.22F, 5U, 2.0F);

    // Dead lower weathered branch stubs on Scots pine for silhouette authenticity
    if (is_pine && lod <= 2U) {
        const std::uint32_t stub_count = (lod == 0U) ? 7U : 4U;
        for (std::uint32_t st = 0U; st < stub_count; ++st) {
            const float attach_t = 0.20F + 0.32F * (static_cast<float>(st) / static_cast<float>(std::max(1U, stub_count - 1U)));
            const auto pt_idx = std::min<std::size_t>(
                trunk_pts.size() - 1U,
                static_cast<std::size_t>(std::lround(attach_t * static_cast<float>(trunk_steps))));
            const float az = static_cast<float>(st) * 2.3999632F + rng.range(-0.3F, 0.3F);
            const float s_len = recipe.canopy_radius_meters * rng.range(0.16F, 0.28F);
            const glm::vec3 s_dir = safe_normalize(glm::vec3(std::cos(az), rng.range(-0.25F, 0.05F), std::sin(az)), glm::vec3(1.0F, 0.0F, 0.0F));
            std::vector<glm::vec3> spts{
                trunk_pts[pt_idx],
                trunk_pts[pt_idx] + s_dir * (s_len * 0.55F),
                trunk_pts[pt_idx] + s_dir * s_len + glm::vec3(0.0F, rng.range(-0.08F, 0.05F), 0.0F),
            };
            std::vector<float> srads{trunk_rad[pt_idx] * 0.28F, trunk_rad[pt_idx] * 0.16F, 0.008F};
            bark_mesh.append_tube_strip(spts, srads, 4U, 1.5F, 0.0F, 0.0F, 0.0F, 4U, 1.0F);
        }
    }

    const std::uint32_t whorls = (lod >= 3U) ? std::max(3U, recipe.whorl_count / 3U)
                                             : ((lod == 2U) ? std::max(4U, (recipe.whorl_count * 3U) / 5U)
                                                            : ((lod == 1U) ? std::max(5U, (recipe.whorl_count * 4U) / 5U) : recipe.whorl_count));
    const std::uint32_t cols = (lod == 0U) ? 2U : 1U;
    const std::uint32_t rows = (lod == 0U) ? 2U : ((lod == 1U) ? 2U : 1U);
    const float density_mul = (recipe.foliage_mode == VegetationFoliageMode::sparse ? 0.45F : 1.0F) * recipe.foliage_density;
    const float lod_count_scale = (lod == 0U) ? 1.0F : ((lod == 1U) ? 0.55F : ((lod == 2U) ? 0.28F : 0.14F));
    const float attach_start = is_pine ? 0.52F : 0.12F;
    const float attach_end = is_pine ? 0.93F : 0.97F;

    for (std::uint32_t w = 0U; w < whorls; ++w) {
        const float wt = static_cast<float>(w) / static_cast<float>(std::max(1U, whorls - 1U));
        const float attach_t = attach_start + (attach_end - attach_start) * wt;
        const auto pt_idx = std::min<std::size_t>(
            trunk_pts.size() - 1U,
            static_cast<std::size_t>(std::lround(attach_t * static_cast<float>(trunk_steps))));
        const std::uint32_t base_arms = is_pine ? 4U : 6U;
        const std::uint32_t arms = (wt > 0.78F) ? 3U : ((lod >= 2U) ? 3U : ((lod == 1U) ? std::max(3U, base_arms - 1U) : base_arms));
        const float tier_len = is_pine
            ? recipe.canopy_radius_meters * (0.85F + 0.25F * std::sin(wt * kPi))
            : recipe.canopy_radius_meters * std::max(0.14F, 1.08F - 0.92F * wt);

        for (std::uint32_t a = 0U; a < arms; ++a) {
            const float az = (static_cast<float>(a) / static_cast<float>(arms)) * kTwoPi + wt * 0.92F + rng.range(-0.22F, 0.22F);
            const glm::vec3 radial(std::cos(az), 0.0F, std::sin(az));
            const glm::vec3 tang_side(-radial.z, 0.0F, radial.x);
            const std::uint32_t steps = kLimbSteps[lod];
            std::vector<glm::vec3> bpts(static_cast<std::size_t>(steps) + 1U);
            std::vector<float> brads(static_cast<std::size_t>(steps) + 1U);
            const float pine_lift = is_pine ? rng.range(0.36F, 0.68F) : 0.0F;
            const float wiggle = rng.range(-0.14F, 0.14F) * (is_pine ? 1.4F : 0.5F);
            for (std::uint32_t s = 0U; s <= steps; ++s) {
                const float st = static_cast<float>(s) / static_cast<float>(steps);
                // Spruce: catenary sag + upward swept bough tip; Pine: crooked spreading upper limbs
                const float sag = is_pine
                    ? (pine_lift * st - recipe.branch_droop * 0.25F * st * st)
                    : (-recipe.branch_droop * 0.62F * std::sin(st * kPi) + (0.14F + 0.22F * wt) * st * st * st);
                bpts[s] = trunk_pts[pt_idx] + radial * (tier_len * st)
                    + tang_side * (std::sin(st * kPi) * tier_len * wiggle)
                    + glm::vec3(0.0F, sag * tier_len, 0.0F);
                brads[s] = std::max(0.005F, trunk_rad[pt_idx] * 0.44F * std::max(0.14F, 1.0F - 0.86F * st));
            }
            bark_mesh.append_tube_strip(bpts, brads, kLimbSegs[lod], 1.5F, 0.0F, 0.0F, 0.0F, 4U, 1.0F);

            if (is_pine && lod <= 1U) {
                const std::size_t fork_idx = std::min<std::size_t>(
                    bpts.size() - 1U,
                    static_cast<std::size_t>(std::lround(0.56F * static_cast<float>(steps))));
                const glm::vec3 fork_start = bpts[fork_idx];
                const float sub_sign = (a % 2U == 0U) ? 1.0F : -1.0F;
                const glm::vec3 sub_dir = safe_normalize(
                    radial * 0.70F + tang_side * (sub_sign * 0.65F) + glm::vec3(0.0F, 0.35F, 0.0F),
                    radial);
                const float sub_len = tier_len * rng.range(0.38F, 0.52F);
                std::vector<glm::vec3> sub_pts(4U);
                std::vector<float> sub_rads(4U);
                for (std::uint32_t ss = 0U; ss < 4U; ++ss) {
                    const float sst = static_cast<float>(ss) / 3.0F;
                    sub_pts[ss] = fork_start + sub_dir * (sub_len * sst);
                    sub_rads[ss] = std::max(0.004F, brads[fork_idx] * 0.72F * std::max(0.22F, 1.0F - 0.78F * sst));
                }
                bark_mesh.append_tube_strip(sub_pts, sub_rads, kLimbSegs[lod], 1.5F, 0.0F, 0.0F, 0.0F, 4U, 1.0F);
            }

            if (recipe.foliage_mode != VegetationFoliageMode::bare) {
                if (is_pine) {
                    const std::size_t mid_idx = std::min<std::size_t>(
                        bpts.size() - 1U,
                        static_cast<std::size_t>(std::lround(0.58F * static_cast<float>(steps))));
                    const std::size_t tip_idx = std::min<std::size_t>(
                        bpts.size() - 1U,
                        static_cast<std::size_t>(std::lround(0.94F * static_cast<float>(steps))));
                    const std::uint32_t mid_cards = std::max(
                        1U, static_cast<std::uint32_t>(std::lround(4.0F * density_mul * lod_count_scale)));
                    const std::uint32_t tip_cards = std::max(
                        2U, static_cast<std::uint32_t>(std::lround(6.0F * density_mul * lod_count_scale)));

                    add_canopy_cloud_cards(
                        out_clusters,
                        rng,
                        recipe,
                        species,
                        bpts[mid_idx],
                        0.48F * recipe.cluster_scale,
                        0.28F * recipe.cluster_scale,
                        (0.40F + 0.08F * recipe.canopy_radius_meters) * recipe.cluster_scale,
                        1.18F,
                        mid_cards,
                        lod,
                        recipe.height_meters,
                        recipe.canopy_radius_meters,
                        false);
                    add_canopy_cloud_cards(
                        out_clusters,
                        rng,
                        recipe,
                        species,
                        bpts[tip_idx],
                        0.62F * recipe.cluster_scale,
                        0.36F * recipe.cluster_scale,
                        (0.48F + 0.10F * recipe.canopy_radius_meters) * recipe.cluster_scale,
                        1.18F,
                        tip_cards,
                        lod,
                        recipe.height_meters,
                        recipe.canopy_radius_meters,
                        false);
                } else {
                    const std::uint32_t pads_on_arm = (lod == 0U) ? 2U : 1U;
                    const std::uint32_t sub_cards = std::max(
                        1U,
                        static_cast<std::uint32_t>(std::lround(((lod == 0U) ? 3.0F : ((lod == 1U) ? 2.0F : 1.0F)) * density_mul)));
                    const glm::vec3 arm_tip_dir = safe_normalize(bpts.back() - bpts.front(), radial);

                    for (std::uint32_t pd = 0U; pd < pads_on_arm; ++pd) {
                        const float ft = (pads_on_arm == 1U) ? 0.72F : (0.50F + 0.42F * static_cast<float>(pd));
                        const auto b_idx = std::min<std::size_t>(
                            bpts.size() - 1U,
                            static_cast<std::size_t>(std::lround(ft * static_cast<float>(steps))));
                        const glm::vec3 pad_c = bpts[b_idx];
                        const float lod_boost = (lod == 0U) ? 1.0F : ((lod == 1U) ? 1.20F : ((lod == 2U) ? 1.48F : 1.85F));
                        const float pad_hw = (0.28F + 0.34F * (1.0F - wt * 0.72F)) * recipe.cluster_scale * lod_boost;
                        const glm::vec3 lobe_c = trunk_pts[pt_idx] + radial * (tier_len * 0.38F);

                        for (std::uint32_t sc = 0U; sc < sub_cards; ++sc) {
                            const float fan_ang = (sub_cards == 1U)
                                ? 0.0F
                                : ((static_cast<float>(sc) / static_cast<float>(sub_cards - 1U)) - 0.5F) * 1.35F;
                            const glm::vec3 fan_dir = safe_normalize(
                                arm_tip_dir * std::cos(fan_ang) + tang_side * std::sin(fan_ang)
                                    + glm::vec3(0.0F, rng.range(-0.24F, 0.06F), 0.0F),
                                radial);
                            const glm::vec3 jitter_pos = pad_c + tang_side * (std::sin(fan_ang) * pad_hw * 0.48F)
                                + glm::vec3(0.0F, rng.range(-0.08F, 0.14F) * pad_hw, 0.0F);
                            const float h01 = std::clamp(jitter_pos.y / std::max(0.5F, recipe.height_meters), 0.0F, 1.0F);
                            const float r01 = std::clamp(glm::length(glm::vec2(jitter_pos.x, jitter_pos.z)) / std::max(0.3F, recipe.canopy_radius_meters), 0.0F, 1.0F);
                            const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
                                recipe, jitter_pos, h01, r01, rng.next_01(), false);
                            if (!app.pruned) {
                                FoliageClusterSpec spec{};
                                spec.center = jitter_pos - fan_dir * (pad_hw * 0.30F);
                                spec.lobe_center = lobe_c;
                                spec.forward_dir = fan_dir;
                                spec.up_hint = safe_normalize(glm::vec3(0.0F, 1.0F, 0.0F) + radial * 0.28F, glm::vec3(0.0F, 1.0F, 0.0F));
                                spec.half_extent = pad_hw * rng.range(0.88F, 1.12F);
                                spec.length_ratio = 1.32F;
                                spec.arch_camber = spec.half_extent * 0.18F;
                                spec.gravity_droop = spec.half_extent * 0.34F;
                                spec.lateral_cup = spec.half_extent * 0.12F;
                                spec.spherize_weight = 0.72F;
                                spec.roll_angle = rng.range(-0.32F, 0.32F);
                                spec.color_srgb = app.color_srgb;
                                spec.ao_factor = app.ao;
                                spec.dryness = app.dryness;
                                spec.card_cols = cols;
                                spec.card_rows = rows;
                                out_clusters.push_back(spec);
                            }
                        }
                    }
                }
            }
        }
    }

    if (recipe.foliage_mode != VegetationFoliageMode::bare) {
        const glm::vec3 apex = trunk_pts.back();
        if (is_pine) {
            const std::uint32_t top_cards = std::max(
                3U, static_cast<std::uint32_t>(std::lround(20.0F * density_mul * lod_count_scale)));
            add_canopy_cloud_cards(
                out_clusters,
                rng,
                recipe,
                species,
                apex - glm::vec3(0.0F, 0.20F, 0.0F),
                recipe.canopy_radius_meters * 0.56F,
                0.82F,
                (0.48F + 0.10F * recipe.canopy_radius_meters) * recipe.cluster_scale,
                1.18F,
                top_cards,
                lod,
                recipe.height_meters,
                recipe.canopy_radius_meters,
                false);
        } else {
            const std::uint32_t top_cards = (lod == 0U) ? 10U : ((lod == 1U) ? 6U : ((lod == 2U) ? 3U : 2U));
            add_canopy_cloud_cards(
                out_clusters,
                rng,
                recipe,
                species,
                apex - glm::vec3(0.0F, 0.18F, 0.0F),
                recipe.canopy_radius_meters * 0.18F,
                0.52F,
                0.28F * recipe.cluster_scale,
                1.28F,
                top_cards,
                lod,
                recipe.height_meters,
                recipe.canopy_radius_meters,
                false);
        }
    }
}

void build_palm_tree_lod(
    const VegetationRecipe& recipe,
    const std::uint32_t lod,
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters) {
    Pcg32 rng(recipe.seed);
    const BotanicalSpecies species = classify_botanical_species(recipe);
    const bool is_date = (species == BotanicalSpecies::date_palm);
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSegs{12U, 9U, 6U, 4U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kTrunkSteps{20U, 14U, 9U, 5U, 3U, 2U};

    const std::uint32_t trunk_steps = kTrunkSteps[lod];
    const float crown_height = recipe.height_meters * 0.85F;
    const float lean_ang = rng.range(0.0F, kTwoPi);
    const glm::vec3 lean_dir(std::cos(lean_ang), 0.0F, std::sin(lean_ang));
    const glm::vec3 s_perp(-lean_dir.z, 0.0F, lean_dir.x);

    std::vector<glm::vec3> trunk_pts(static_cast<std::size_t>(trunk_steps) + 1U);
    std::vector<float> trunk_rad(static_cast<std::size_t>(trunk_steps) + 1U);
    for (std::uint32_t i = 0U; i <= trunk_steps; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(trunk_steps);
        const float y = t * crown_height - (i == 0U ? 0.03F : 0.0F);
        // Miami-style natural coastal palm S-sweep curve
        const float arc = recipe.trunk_curve * 1.38F * std::sin(t * kPi * 0.84F) + recipe.trunk_lean * 0.92F * t * t;
        const float s_wiggle = recipe.trunk_curve * 0.16F * std::sin(t * kTwoPi);
        trunk_pts[i] = glm::vec3(
            lean_dir.x * arc + s_perp.x * s_wiggle,
            y,
            lean_dir.z * arc + s_perp.z * s_wiggle);
        const float flare = (t < 0.14F) ? (recipe.trunk_flare * 0.85F * (1.0F - t / 0.14F) * (1.0F - t / 0.14F)) : 0.0F;
        // Date palm trunks maintain girth toward the diamond-scarred crown boss; coconut palms taper slenderly
        const float top_taper = is_date ? (0.18F * t) : (0.36F * t);
        trunk_rad[i] = recipe.trunk_radius_meters * ((1.0F - top_taper) + flare);
    }

    const float collar_amp = is_date ? 0.115F : 0.085F;
    const float collar_freq = is_date ? 28.0F : 22.0F;
    bark_mesh.append_tube_strip(trunk_pts, trunk_rad, kTrunkSegs[lod], 1.8F, collar_amp, collar_freq, 0.14F, 5U, 2.0F);

    const glm::vec3 crown_center = trunk_pts.back();
    const glm::vec3 crown_up = (trunk_pts.size() >= 2U)
        ? safe_normalize(trunk_pts.back() - trunk_pts[trunk_pts.size() - 2U], glm::vec3(0.0F, 1.0F, 0.0F))
        : glm::vec3(0.0F, 1.0F, 0.0F);
    glm::vec3 basis_x = glm::cross(crown_up, glm::vec3(0.0F, 0.0F, 1.0F));
    if (glm::dot(basis_x, basis_x) < 1.0e-5F) {
        basis_x = glm::cross(crown_up, glm::vec3(1.0F, 0.0F, 0.0F));
    }
    basis_x = safe_normalize(basis_x, glm::vec3(1.0F, 0.0F, 0.0F));
    const glm::vec3 basis_z = safe_normalize(glm::cross(basis_x, crown_up), glm::vec3(0.0F, 0.0F, 1.0F));

    // Botanical crownshaft (coconut) or flared fibrous petiole boss (date palm) + fruiting clusters
    const float top_r = trunk_rad.back();
    if (lod <= 2U) {
        const std::uint32_t c_segs = kTrunkSegs[lod];
        if (is_date) {
            std::vector<glm::vec3> boss_pts{
                crown_center - crown_up * 0.24F,
                crown_center - crown_up * 0.06F,
                crown_center + crown_up * 0.16F,
            };
            std::vector<float> boss_rad{top_r * 1.02F, top_r * 1.48F, top_r * 1.15F};
            bark_mesh.append_tube_strip(boss_pts, boss_rad, c_segs, 2.0F, 0.12F, 6.0F, 0.0F, 5U, 2.0F);
        } else {
            std::vector<glm::vec3> shaft_pts{
                crown_center - crown_up * 0.06F,
                crown_center + crown_up * 0.18F,
                crown_center + crown_up * 0.42F,
            };
            std::vector<float> shaft_rad{top_r * 1.04F, top_r * 1.18F, top_r * 0.90F};
            bark_mesh.append_tube_strip(shaft_pts, shaft_rad, c_segs, 1.5F, 0.04F, 4.0F, 0.0F, 5U, 1.0F);
        }

        if (lod <= 1U && recipe.foliage_style != 6U && recipe.foliage_style != 13U && recipe.foliage_mode != VegetationFoliageMode::bare) {
            const std::uint32_t nut_count = is_date ? 3U : 5U;
            const std::uint32_t ov_steps = (lod == 0U) ? 5U : 4U;
            const std::uint32_t ov_segs = (lod == 0U) ? 7U : 5U;
            for (std::uint32_t n = 0U; n < nut_count; ++n) {
                const float az = static_cast<float>(n) * (kTwoPi / static_cast<float>(nut_count)) + rng.range(-0.2F, 0.2F);
                const glm::vec3 radial = basis_x * std::cos(az) + basis_z * std::sin(az);
                const glm::vec3 fruit_anchor = crown_center - crown_up * (is_date ? 0.16F : 0.04F) + radial * (top_r * 0.92F);
                const glm::vec3 fruit_axis = safe_normalize(radial * 0.55F - crown_up * 0.85F, -crown_up);
                const float fruit_len = is_date ? 0.34F : 0.24F;
                const float fruit_rad = is_date ? 0.11F : 0.105F;
                bark_mesh.append_ovoid(fruit_anchor, fruit_axis, fruit_len, fruit_rad, ov_steps, ov_segs, 1.5F);
            }
        }
    }

    if (recipe.foliage_mode == VegetationFoliageMode::bare) {
        return;
    }

    const float spare_mul = (recipe.foliage_mode == VegetationFoliageMode::sparse) ? 0.58F : 1.0F;
    constexpr std::array<float, model_lod_count> frond_ratios{1.0F, 0.80F, 0.62F, 0.46F, 0.41F, 0.34F};
    const float lod_mul = frond_ratios[lod];
    const std::uint32_t active_fronds = std::clamp(
        static_cast<std::uint32_t>(std::lround(static_cast<float>(recipe.frond_count) * spare_mul * lod_mul)),
        6U,
        44U);
    const std::uint32_t skirt_count = static_cast<std::uint32_t>(std::lround(
        static_cast<float>(active_fronds) * std::clamp(recipe.dry_skirt_ratio, 0.0F, 0.65F)));
    const glm::vec3 lobe_c = crown_center + crown_up * 0.38F;
    const float lod_boost = (lod == 0U) ? 1.0F : ((lod == 1U) ? 1.12F : ((lod == 2U) ? 1.26F : 1.42F));

    // 5-tier golden-angle phyllotactic palm crown (dry skirt -> lower -> mid -> fountain -> central spear)
    const bool divided = recipe.foliage_style == 6U || recipe.foliage_style == 12U || recipe.foliage_style == 13U;
    const auto full_count = std::clamp(static_cast<std::uint32_t>(std::lround(
        static_cast<float>(recipe.frond_count) * spare_mul)), 6U, 44U);
    const auto full_skirt = static_cast<std::uint32_t>(std::lround(
        static_cast<float>(full_count) * std::clamp(recipe.dry_skirt_ratio, 0.0F, 0.65F)));
    for (std::uint32_t f = 0U; f < active_fronds; ++f) {
        // Sample the same full crown at all six footprints, retaining upper and lower tiers.
        const auto socket = divided ? (f * (full_count - 1U) + (active_fronds - 1U) / 2U) / (active_fronds - 1U) : f;
        const auto skirt = divided ? full_skirt : skirt_count;
        Pcg32 socket_rng(recipe.seed ^ ((socket + 1U) * 2654435761U));
        auto& appearance_rng = divided ? socket_rng : rng;
        const bool is_skirt = socket < skirt;
        const float az = (static_cast<float>(socket) * 2.3999632F) + appearance_rng.range(-0.10F, 0.10F);
        const glm::vec3 horiz = basis_x * std::cos(az) + basis_z * std::sin(az);

        float pitch_sin = 0.25F;
        float len_mul = 1.05F;
        float arch_mul = 1.0F;
        float h_eval = 0.85F;
        float y_off = 0.16F;

        if (is_skirt) {
            pitch_sin = appearance_rng.range(-0.62F, -0.32F);
            len_mul = appearance_rng.range(0.76F, 0.90F);
            arch_mul = 1.35F;
            h_eval = 0.20F;
            y_off = -0.14F;
        } else {
            const float live_t = static_cast<float>(socket - skirt) /
                static_cast<float>(std::max(1U, (divided ? full_count : active_fronds) - skirt));
            if (live_t < 0.32F) {
                // Tier 1: Wide spreading lower mature fronds
                pitch_sin = appearance_rng.range(0.02F, 0.18F);
                len_mul = appearance_rng.range(1.00F, 1.12F);
                arch_mul = 1.18F;
                h_eval = 0.62F;
                y_off = 0.06F;
            } else if (live_t < 0.68F) {
                // Tier 2: Prime arched mid canopy
                pitch_sin = appearance_rng.range(0.24F, 0.46F);
                len_mul = appearance_rng.range(1.02F, 1.14F);
                arch_mul = 1.02F;
                h_eval = 0.84F;
                y_off = 0.18F;
            } else if (live_t < 0.88F) {
                // Tier 3: Rising fountain crown tier
                pitch_sin = appearance_rng.range(0.54F, 0.78F);
                len_mul = appearance_rng.range(0.88F, 0.98F);
                arch_mul = 0.82F;
                h_eval = 0.95F;
                y_off = 0.26F;
            } else {
                // Tier 4: Central emerging spear shoots
                pitch_sin = appearance_rng.range(0.85F, 1.18F);
                len_mul = appearance_rng.range(0.58F, 0.74F);
                arch_mul = 0.45F;
                h_eval = 1.0F;
                y_off = 0.32F;
            }
        }

        const glm::vec3 origin = crown_center + crown_up * (is_date ? (y_off - 0.04F) : (y_off + 0.16F))
            + horiz * (top_r * 0.55F);
        const glm::vec3 launch_dir = safe_normalize(horiz + crown_up * pitch_sin, horiz);
        const glm::vec3 sample_mid = origin + launch_dir * (recipe.canopy_radius_meters * 0.55F);
        const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
            recipe, sample_mid, h_eval, 0.88F, appearance_rng.next_01(), is_skirt);

        if (!app.pruned) {
            FoliageClusterSpec spec{};
            spec.center = origin;
            spec.lobe_center = lobe_c;
            spec.forward_dir = launch_dir;
            spec.up_hint = crown_up;
            spec.half_extent = recipe.canopy_radius_meters * 0.48F * recipe.cluster_scale * lod_boost;
            spec.length_ratio = len_mul * (is_date ? 1.08F : 1.02F);
            spec.roll_angle = appearance_rng.range(-0.34F, 0.34F);
            spec.spherize_weight = 0.55F;
            spec.color_srgb = app.color_srgb;
            spec.ao_factor = app.ao;
            spec.dryness = app.dryness;
            spec.is_dry_skirt = is_skirt;
            spec.is_palm_frond = true;
            spec.divided_frond = divided;
            spec.frond_arch = recipe.frond_arch * arch_mul;
            out_clusters.push_back(spec);
        }
    }
}

void build_bush_lod(
    const VegetationRecipe& recipe,
    const std::uint32_t lod,
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters) {
    Pcg32 rng(recipe.seed);
    const BotanicalSpecies species = classify_botanical_species(recipe);
    const bool is_scrub = (species == BotanicalSpecies::arid_scrub);
    constexpr std::array<std::uint32_t, model_lod_count> kStemSegs{6U, 5U, 4U, 3U, 3U, 3U};
    constexpr std::array<std::uint32_t, model_lod_count> kStemSteps{6U, 4U, 3U, 2U, 2U, 1U};

    const std::uint32_t stems = std::max(4U, (lod >= 2U) ? (recipe.primary_branches / 2U + 2U) : recipe.primary_branches);
    const float density_mul = (recipe.foliage_mode == VegetationFoliageMode::sparse ? 0.44F : 1.0F) * recipe.foliage_density;

    // Multi-stem woody stool with forked interior twigs so interior structure reads organically
    for (std::uint32_t s = 0U; s < stems; ++s) {
        const float az = (static_cast<float>(s) / static_cast<float>(stems)) * kTwoPi + rng.range(-0.28F, 0.28F);
        const glm::vec3 base_radial(std::cos(az), 0.0F, std::sin(az));
        const glm::vec3 base_perp(-base_radial.z, 0.0F, base_radial.x);
        const glm::vec3 dir = safe_normalize(glm::vec3(
            base_radial.x * (recipe.branch_spread * rng.range(0.65F, 1.08F)),
            rng.range(0.55F, 1.05F),
            base_radial.z * (recipe.branch_spread * rng.range(0.65F, 1.08F))), glm::vec3(0.0F, 1.0F, 0.0F));
        const float len = recipe.height_meters * rng.range(0.66F, 0.94F);
        const std::uint32_t steps = kStemSteps[lod];
        std::vector<glm::vec3> pts(static_cast<std::size_t>(steps) + 1U);
        std::vector<float> rads(static_cast<std::size_t>(steps) + 1U);
        glm::vec3 cur = base_radial * rng.range(0.01F, 0.05F) - glm::vec3(0.0F, 0.02F, 0.0F);
        for (std::uint32_t k = 0U; k <= steps; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(steps);
            pts[k] = cur;
            rads[k] = std::max(0.004F, recipe.trunk_radius_meters * (1.0F - 0.78F * t));
            if (k < steps) {
                const float bend_out = (t > 0.4F) ? -0.14F * t : 0.08F;
                const glm::vec3 step_d = safe_normalize(
                    dir + base_perp * (std::sin(t * kPi * 1.4F) * 0.20F) + glm::vec3(0.0F, bend_out, 0.0F),
                    dir);
                cur += step_d * (len / static_cast<float>(steps));
            }
        }
        bark_mesh.append_tube_strip(pts, rads, kStemSegs[lod], 1.8F, 0.0F, 0.0F, 0.0F, 4U, 1.0F);

        if (lod <= 1U) {
            const std::uint32_t twig_count = 2U;
            for (std::uint32_t tw = 0U; tw < twig_count; ++tw) {
                const std::size_t attach = std::max<std::size_t>(1U, (pts.size() * (tw + 1U)) / (twig_count + 1U));
                const float tw_az = az + ((tw == 0U) ? 0.65F : -0.65F) + rng.range(-0.2F, 0.2F);
                const glm::vec3 tw_dir = safe_normalize(glm::vec3(std::cos(tw_az), rng.range(0.35F, 0.85F), std::sin(tw_az)), dir);
                const float tw_len = len * rng.range(0.34F, 0.50F);
                std::vector<glm::vec3> tpts{
                    pts[attach],
                    pts[attach] + tw_dir * (tw_len * 0.55F),
                    pts[attach] + tw_dir * tw_len,
                };
                std::vector<float> trads{rads[attach] * 0.65F, rads[attach] * 0.40F, 0.004F};
                bark_mesh.append_tube_strip(tpts, trads, std::max(3U, kStemSegs[lod] - 2U), 1.8F, 0.0F, 0.0F, 0.0F, 3U, 1.0F);
            }
        }
    }

    if (recipe.foliage_mode == VegetationFoliageMode::bare) {
        return;
    }

    // 5-lobe overlapping organic bush mounds covered in draped arched sprig cards (zero X-cards!)
    const std::uint32_t mound_count = is_scrub ? 6U : 5U;
    const float lod_count_mul = (lod == 0U) ? 1.0F : ((lod == 1U) ? 0.54F : ((lod == 2U) ? 0.25F : 0.12F));
    const float total_cards_target = (is_scrub ? 185.0F : 230.0F) * density_mul * lod_count_mul;
    const std::uint32_t cards_per_mound = std::max(3U, static_cast<std::uint32_t>(std::lround(total_cards_target / static_cast<float>(mound_count))));
    const float base_card_hw = (is_scrub ? 0.16F : 0.19F) * (0.65F + 0.35F * recipe.canopy_radius_meters) * recipe.cluster_scale;

    for (std::uint32_t m = 0U; m < mound_count; ++m) {
        const bool is_crown = (m == 0U);
        const float maz = static_cast<float>(m) * 2.3999632F + rng.range(-0.25F, 0.25F);
        const float radial_off = is_crown ? 0.0F : recipe.canopy_radius_meters * rng.range(0.32F, 0.54F);
        const float lobe_y = is_crown ? (recipe.height_meters * 0.56F) : (recipe.height_meters * rng.range(0.32F, 0.46F));
        const glm::vec3 lobe_c(std::cos(maz) * radial_off, lobe_y, std::sin(maz) * radial_off);
        const float rxz = recipe.canopy_radius_meters * (is_crown ? 0.70F : rng.range(0.46F, 0.58F));
        const float ry = recipe.height_meters * (is_crown ? 0.40F : rng.range(0.30F, 0.38F));

        add_canopy_cloud_cards(
            out_clusters,
            rng,
            recipe,
            species,
            lobe_c,
            rxz,
            ry,
            base_card_hw,
            is_scrub ? 1.18F : 1.08F,
            cards_per_mound,
            lod,
            recipe.height_meters,
            recipe.canopy_radius_meters,
            false);
    }
}

void build_rhizome_fern(const VegetationRecipe& r, std::uint32_t lod, MeshAccumulator& bark,
    std::vector<FoliageClusterSpec>& leaves) {
    const bool nest = r.foliage_style == 11U;
    const bool maidenhair = r.foliage_style == 9U;
    constexpr std::array<float,6> keep{1.0F,.73F,.53F,.36F,.24F,.15F};
    constexpr std::array<std::uint32_t,6> rings{8,6,4,3,2,1};
    const float density = r.foliage_density * (r.foliage_mode == VegetationFoliageMode::sparse ? .55F : 1.0F);
    const auto count = std::clamp(static_cast<std::uint32_t>(std::round(r.frond_count * density * keep[lod])), 3U, 128U);
    const float h = r.height_meters, width = r.canopy_radius_meters;
    for (std::uint32_t i=0; i<count; ++i) {
        Pcg32 rng(r.seed + i*2654435761U);
        // The first N fronds retain the same anchors, ages and orientation at every level.
        const float az = 2.3999632F * static_cast<float>(i) + rng.range(-.31F,.31F);
        const glm::vec3 outward(std::cos(az),0,std::sin(az)), up(0,1,0);
        const float age = rng.range(.10F,1.0F);
        glm::vec3 base = outward * (width * .036F);
        if (!nest) {
            const float shoot = static_cast<float>(i%3U)-1.0F;
            base += width*glm::vec3(.25F*shoot,0,.12F*shoot*shoot);
        }
        const float pitch = (nest ? 1.95F : maidenhair ? 1.15F : 1.46F) - age*(nest ? .92F : .85F);
        const auto dir = safe_normalize(outward+up*pitch,up);
        const float length = h*(.64F+.59F*age)*rng.range(.88F,1.14F);
        const float stalk = length*(maidenhair ? .27F : nest ? .035F : .10F);
        const auto socket = base + dir*stalk + up*.045F*h;
        if (lod <= 2U || r.foliage_mode == VegetationFoliageMode::bare) {
            const std::array pts{base,glm::mix(base,socket,.58F)+up*.022F*h,socket};
            const float stipe = h*(nest ? .019F : maidenhair ? .006F : .010F);
            const std::array radii{stipe,stipe*.74F,stipe*.35F};
            bark.append_tube_strip(pts,radii,lod==0U ? 5U : 3U,1.0F);
        }
        if (r.foliage_mode == VegetationFoliageMode::bare) continue;
        const auto app = evaluate_cluster_appearance(r, socket + dir*length*.45F,1.0F-age*.57F,age,rng.next_01(),false);
        if (app.pruned) continue;
        FoliageClusterSpec frond{};
        frond.is_ribbon_frond = true;
        frond.ribbon_segs = rings[lod];
        frond.center = socket;
        frond.lobe_center = base + up*h*.23F;
        frond.forward_dir = dir;
        frond.half_extent = (maidenhair ? .23F : nest ? .105F : .078F) * length * r.cluster_scale;
        frond.length_ratio = (length-stalk)/(2.0F*frond.half_extent);
        frond.arch_camber = length * r.frond_arch * (maidenhair ? .18F : .31F);
        frond.gravity_droop = age*(nest ? .28F : maidenhair ? .22F : .37F);
        frond.side_curve = rng.range(-.16F,.16F);
        frond.tip_twist = rng.range(-.57F,.57F);
        frond.lateral_cup = frond.half_extent*(nest ? .42F : .17F);
        frond.spherize_weight = .27F;
        frond.roll_angle = rng.range(-.36F,.36F);
        frond.color_srgb = app.color_srgb;
        frond.ao_factor = app.ao;
        frond.dryness = app.dryness;
        leaves.push_back(frond);
    }
    if (!nest && lod < 3U) {
        // Unfurling croziers are round shoots with a coiled tip.
        Pcg32 bud(r.seed ^ 0x537bc812U);
        const glm::vec3 center(bud.range(-.15F,.08F)*width,bud.range(.30F,.46F)*h,bud.range(-.11F,.13F)*width);
        const float radius = bud.range(.031F,.059F)*h;
        std::array<glm::vec3,14> points{};
        std::array<float,14> radii{};
        points[0] = {0,0,0}; points[1] = center*.53F; radii[0]=.013F*h; radii[1]=.009F*h;
        for (std::size_t j=2; j<points.size(); ++j) {
            const float t = static_cast<float>(j-2)/11.0F;
            const float a = t*6.35F;
            points[j]=center+glm::vec3(-std::cos(a),std::sin(a),.14F*t)*(radius*(1.0F-.88F*t));
            radii[j]=h*(.009F-.005F*t);
        }
        bark.append_tube_strip(points,radii,lod==0 ? 6U : 3U,1.0F);
    }
}

void build_grass_tuft_lod(
    const VegetationRecipe& recipe,
    const std::uint32_t lod,
    MeshAccumulator& bark_mesh,
    std::vector<FoliageClusterSpec>& out_clusters) {
    Pcg32 rng(recipe.seed);
    const BotanicalSpecies species = classify_botanical_species(recipe);
    if (recipe.foliage_style == 8U || recipe.foliage_style == 9U || recipe.foliage_style == 11U) {
        build_rhizome_fern(recipe,lod,bark_mesh,out_clusters);
        return;
    }
    const std::uint32_t max_blades = std::clamp(recipe.grass_blade_count, 6U, 128U);
    const float mode_mul = (recipe.foliage_mode == VegetationFoliageMode::bare)
        ? 0.25F
        : ((recipe.foliage_mode == VegetationFoliageMode::sparse) ? 0.52F : 1.0F);
    constexpr std::array<float, model_lod_count> blade_ratios{1.0F, 0.68F, 0.46F, 0.30F, 0.19F, 0.11F};
    const float lod_mul = blade_ratios[lod];
    const std::uint32_t lod_boost_segs = (lod == 0U) ? 5U : ((lod == 1U) ? 4U : ((lod == 2U) ? 2U : 1U));
    constexpr float lod_boost = 1.0F;

    if (species == BotanicalSpecies::woodland_fern || recipe.foliage_style == 7U) {
        // True 3-whorl arching woodland fern rosette (upright young inner tier + wide sweeping mature fronds)
        const bool elephant_ear = recipe.foliage_style == 7U;
        constexpr std::array<std::uint32_t, model_lod_count> rosette_minimum{4,4,4,4,3,2};
        const std::uint32_t fronds = std::max(elephant_ear ? rosette_minimum[lod] : 4U,
            static_cast<std::uint32_t>(std::lround(static_cast<float>(max_blades) * mode_mul * lod_mul)));
        const std::uint32_t w_inner = std::max(1U, fronds / 5U);
        const std::uint32_t w_mid = std::max(1U, (fronds * 2U) / 5U);
        for (std::uint32_t i = 0U; i < fronds; ++i) {
            const float az = static_cast<float>(i) * 2.3999632F + rng.range(-0.14F, 0.14F);
            const glm::vec3 rad(std::cos(az), 0.0F, std::sin(az));
            const bool is_inner = (i < w_inner);
            const bool is_mid = (!is_inner && i < (w_inner + w_mid));
            const float pitch = is_inner ? rng.range(2.05F, 2.80F) : (is_mid ? rng.range(1.20F, 1.72F) : rng.range(0.72F, 1.08F));
            const float len = recipe.height_meters * (is_inner ? rng.range(0.78F, 0.96F) : (is_mid ? rng.range(0.96F, 1.15F) : rng.range(0.92F, 1.12F)));
            const float droop = is_inner ? 0.16F : (is_mid ? 0.34F : 0.46F);
            const float base_r = recipe.canopy_radius_meters * (is_inner ? 0.04F : 0.08F);
            const glm::vec3 root(rad.x * base_r, -0.015F, rad.z * base_r);
            const glm::vec3 fwd = safe_normalize(rad + glm::vec3(0.0F, pitch, 0.0F), rad);
            const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
                recipe, root + fwd * (len * 0.45F), is_inner ? 0.92F : (is_mid ? 0.65F : 0.35F),
                is_inner ? 0.55F : 0.90F, rng.next_01(), recipe.foliage_mode == VegetationFoliageMode::bare);
            if (!app.pruned || out_clusters.empty()) {
                const float hw = (0.095F + 0.085F * recipe.canopy_radius_meters) * recipe.cluster_scale * lod_boost;
                FoliageClusterSpec spec{};
                spec.center = root;
                spec.lobe_center = glm::vec3(0.0F, recipe.height_meters * 0.35F, 0.0F);
                spec.forward_dir = fwd;
                spec.up_hint = glm::vec3(0.0F, 1.0F, 0.0F);
                spec.half_extent = hw;
                spec.length_ratio = len / std::max(0.12F, hw * 2.0F);
                spec.arch_camber = len * (is_inner ? 0.12F : 0.19F);
                if (elephant_ear) {
                    const glm::vec3 leaf_base = root + fwd * (len * 0.41F);
                    const std::array stalk{root, glm::mix(root, leaf_base, 0.5F) - rad * (len * 0.04F), leaf_base};
                    const std::array radii{hw * 0.065F, hw * 0.034F, hw * 0.012F};
                    if (lod <= 2U) bark_mesh.append_tube_strip(stalk, radii, lod == 0U ? 5U : 3U, 1.0F);
                    spec.center = leaf_base;
                    spec.forward_dir = safe_normalize(rad + glm::vec3(0.0F, pitch * 0.48F, 0.0F), rad);
                    spec.length_ratio *= 0.86F;
                }
                spec.lateral_cup = hw * (elephant_ear ? 0.46F : 0.18F);
                spec.gravity_droop = droop;
                spec.spherize_weight = 0.60F;
                spec.roll_angle = rng.range(-0.22F, 0.22F);
                spec.color_srgb = app.color_srgb;
                spec.ao_factor = app.ao;
                spec.dryness = app.dryness;
                spec.is_ribbon_frond = true;
                spec.ribbon_segs = lod_boost_segs;
                out_clusters.push_back(spec);
            }
        }
        return;
    }

    if (species == BotanicalSpecies::wetland_reed) {
        // Dense sedge/reed ribbon tussock + upright 3D culm stalks & Typha cattail seed-head ovoids
        const auto minimum_blades = recipe.grass_tile.enabled && lod >= 4U ? 2U : 4U;
        const std::uint32_t blades = std::max(minimum_blades, static_cast<std::uint32_t>(std::lround(static_cast<float>(max_blades) * mode_mul * lod_mul)));
        for (std::uint32_t i = 0U; i < blades; ++i) {
            const float r = recipe.canopy_radius_meters * 0.45F * std::sqrt(rng.next_01());
            const float az = static_cast<float>(i) * 2.3999632F + rng.range(-0.30F, 0.30F);
            const glm::vec3 rad(std::cos(az), 0.0F, std::sin(az));
            const float len = recipe.height_meters * rng.range(0.78F, 1.14F);
            const float pitch = rng.range(1.45F, 2.80F);
            const glm::vec3 root(rad.x * r, -0.02F, rad.z * r);
            const glm::vec3 fwd = safe_normalize(rad * 0.55F + glm::vec3(0.0F, pitch, 0.0F), glm::vec3(0.0F, 1.0F, 0.0F));
            const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
                recipe, root + fwd * (len * 0.5F), 0.72F, std::clamp(r / std::max(0.1F, recipe.canopy_radius_meters), 0.0F, 1.0F),
                rng.next_01(), recipe.foliage_mode == VegetationFoliageMode::bare);
            if (!app.pruned || out_clusters.empty()) {
                const float hw = (0.055F + 0.038F * recipe.canopy_radius_meters) * recipe.cluster_scale * lod_boost;
                FoliageClusterSpec spec{};
                spec.center = root;
                spec.lobe_center = glm::vec3(0.0F, recipe.height_meters * 0.40F, 0.0F);
                spec.forward_dir = fwd;
                spec.up_hint = glm::vec3(0.0F, 1.0F, 0.0F);
                spec.half_extent = hw;
                spec.length_ratio = len / std::max(0.06F, hw * 2.0F);
                spec.arch_camber = len * 0.08F;
                spec.lateral_cup = hw * 0.22F;
                spec.gravity_droop = rng.range(0.10F, 0.26F);
                spec.spherize_weight = 0.50F;
                spec.roll_angle = rng.range(-0.45F, 0.45F);
                spec.color_srgb = app.color_srgb;
                spec.ao_factor = app.ao;
                spec.dryness = app.dryness;
                spec.is_ribbon_frond = true;
                spec.ribbon_segs = lod_boost_segs;
                out_clusters.push_back(spec);
            }
        }

        // Erect reed culm stalks & velvety dark cattail seed heads in bark_mesh
        const std::uint32_t culms = (lod == 0U) ? 7U : ((lod == 1U) ? 5U : ((lod == 2U) ? 3U : 2U));
        const std::uint32_t c_segs = (lod <= 1U) ? 5U : 4U;
        for (std::uint32_t cm = 0U; cm < culms; ++cm) {
            const float az = static_cast<float>(cm) * 2.3999632F + rng.range(-0.2F, 0.2F);
            const float r = recipe.canopy_radius_meters * rng.range(0.05F, 0.34F);
            const glm::vec3 root(std::cos(az) * r, -0.02F, std::sin(az) * r);
            const float culm_h = recipe.height_meters * rng.range(0.84F, 1.08F);
            const glm::vec3 sway(std::cos(az) * rng.range(0.04F, 0.14F), 0.0F, std::sin(az) * rng.range(0.04F, 0.14F));
            std::vector<glm::vec3> cpts{
                root,
                root + glm::vec3(0.0F, culm_h * 0.50F, 0.0F) + sway * 0.35F,
                root + glm::vec3(0.0F, culm_h, 0.0F) + sway,
            };
            std::vector<float> crads{0.011F, 0.0085F, 0.005F};
            bark_mesh.append_tube_strip(cpts, crads, c_segs, 2.0F, 0.0F, 0.0F, 0.0F, 3U, 1.0F);
            if (cm < (culms * 2U) / 3U + 1U) {
                const glm::vec3 axis = safe_normalize(cpts.back() - cpts[1U], glm::vec3(0.0F, 1.0F, 0.0F));
                const glm::vec3 cattail_base = root + glm::vec3(0.0F, culm_h * 0.72F, 0.0F) + sway * 0.65F;
                bark_mesh.append_ovoid(cattail_base, axis, culm_h * 0.16F, 0.024F, (lod == 0U) ? 5U : 3U, c_segs, 1.5F);
            }
        }
        return;
    }

    // Fallback generic grass tuft using radially splayed curved ribbons (never crossed vertical rectangles)
    const std::uint32_t count = std::max(4U, static_cast<std::uint32_t>(std::lround(static_cast<float>(max_blades) * mode_mul * lod_mul)));
    for (std::uint32_t i = 0U; i < count; ++i) {
        const float r = recipe.canopy_radius_meters * 0.42F * std::sqrt(rng.next_01());
        const float az = static_cast<float>(i) * 2.3999632F + rng.range(-0.25F, 0.25F);
        const float blade_h = recipe.height_meters * (recipe.foliage_mode == VegetationFoliageMode::bare ? 0.38F : rng.range(0.68F, 1.08F));
        const glm::vec3 root(std::cos(az) * r, -0.015F, std::sin(az) * r);
        const glm::vec3 fwd = safe_normalize(glm::vec3(std::cos(az) * 0.55F, rng.range(0.75F, 1.25F), std::sin(az) * 0.55F), glm::vec3(0.0F, 1.0F, 0.0F));
        const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
            recipe, root + fwd * (blade_h * 0.5F), 0.65F,
            std::clamp(r / std::max(0.1F, recipe.canopy_radius_meters), 0.0F, 1.0F),
            rng.next_01(), recipe.foliage_mode == VegetationFoliageMode::bare);
        if (!app.pruned || out_clusters.empty()) {
            const float hw = (0.045F + 0.045F * recipe.canopy_radius_meters) * recipe.cluster_scale * lod_boost;
            FoliageClusterSpec spec{};
            spec.center = root;
            spec.lobe_center = glm::vec3(0.0F, recipe.height_meters * 0.35F, 0.0F);
            spec.forward_dir = fwd;
            spec.up_hint = glm::vec3(0.0F, 1.0F, 0.0F);
            spec.half_extent = hw;
            spec.length_ratio = blade_h / std::max(0.06F, hw * 2.0F);
            spec.lateral_cup = hw * 0.20F;
            spec.gravity_droop = rng.range(0.20F, 0.42F);
            spec.spherize_weight = 0.55F;
            spec.roll_angle = rng.range(-0.4F, 0.4F);
            spec.color_srgb = app.color_srgb;
            spec.ao_factor = app.ao;
            spec.dryness = app.dryness;
            spec.is_ribbon_frond = true;
            spec.ribbon_segs = lod_boost_segs;
            out_clusters.push_back(spec);
        }
    }
}

float grass_tile_width(const VegetationRecipe& recipe) noexcept {
    return recipe.archetype == VegetationArchetype::grass_patch_gpu
        ? gpu_grass_tile_width : 4.0F * recipe.canopy_radius_meters;
}

float grass_tile_density(const GrassTileSettings& tile, const glm::vec2 uv) noexcept {
    const glm::vec2 from_border = glm::min(uv, 1.0F - uv);
    const glm::vec2 from_center = glm::abs(uv - 0.5F) * (2.0F / (1.0F - tile.overlap));
    // Fold the profile around the seam so both contributors sample the same density.
    const glm::vec2 folded = 1.0F - glm::abs(1.0F - from_center);
    const float radius = std::max(folded.x, folded.y);
    const float t = tile.transition_softness > 0.0F
        ? glm::smoothstep(0.5F - 0.5F * tile.transition_softness,
                          0.5F + 0.5F * tile.transition_softness, radius)
        : (radius >= 0.5F ? 1.0F : 0.0F);
    float weight = std::lerp(tile.center_density, tile.edge_density, t);
    if (tile.overlap > 0.0F) {
        // Adjacent smoothstep ramps sum to one, including four-way corners.
        weight *= glm::smoothstep(0.0F, tile.overlap, from_border.x) *
                  glm::smoothstep(0.0F, tile.overlap, from_border.y);
    }
    return weight;
}

std::vector<std::uint32_t> grass_tile_roots(const VegetationRecipe& recipe) {
    std::vector<std::uint32_t> roots;
    if (grass_tile_pitch(recipe) == 0.0F) return roots;
    const auto budget = recipe.archetype == VegetationArchetype::grass_patch_gpu
        ? recipe.grass_blade_count : recipe.grass_tile.tufts_per_tile;
    const auto start = gpu_grass_hash_u32(recipe.seed);
    roots.reserve(budget);
    // A prefix of the R2 sequence covers the whole square, including at coarse LODs.
    for (std::uint32_t i = 0; i < budget; ++i) {
        const auto id = (start + i) % max_gpu_grass_blades_per_patch;
        const float weight = grass_tile_density(recipe.grass_tile, gpu_grass_root_uv(id));
        if (gpu_grass_hash_unit(id ^ recipe.seed ^ 0xa521b319U) < weight)
            roots.push_back(id);
    }
    // Very sparse positive profiles still need one renderable plant at every LOD.
    if (roots.empty() && std::max(recipe.grass_tile.center_density, recipe.grass_tile.edge_density) > 0.0F) {
        float highest = 0.0F;
        std::uint32_t best = 0;
        for (std::uint32_t i = 0; i < max_gpu_grass_blades_per_patch; ++i) {
            const auto id = (start + i) % max_gpu_grass_blades_per_patch;
            const float density = grass_tile_density(recipe.grass_tile, gpu_grass_root_uv(id));
            if (density > highest) { highest = density; best = id; }
        }
        if (highest > 0.0F) roots.push_back(best);
    }
    return roots;
}

// A progressive sample of the spatially ordered crown. Every prefix visits
// distant groups before filling the gaps, so LODs use nested leaf sites.
[[nodiscard]] unsigned spatial_key(glm::vec3 point) {
    const auto scatter = [](float v) {
        auto x = unsigned(std::clamp((v + 1.F) * 511.5F, 0.F, 1023.F));
        x = (x | x << 16U) & 0x030000ffU;
        x = (x | x << 8U) & 0x0300f00fU;
        x = (x | x << 4U) & 0x030c30c3U;
        return (x | x << 2U) & 0x09249249U;
    };
    return scatter(point.x) | (scatter(point.z) << 1U) | (scatter(point.y) << 2U);
}

void record_surface(std::vector<GrowthSurfaceRange>& ranges, std::size_t end, unsigned id) {
    // The graph vertex budget keeps these offsets within the picker's u32 range.
    if (end == 0 || (!ranges.empty() && end == ranges.back().end_index)) return;
    if (!ranges.empty() && ranges.back().node_id == id) ranges.back().end_index = unsigned(end);
    else ranges.push_back({unsigned(end),id});
}

[[nodiscard]] bool grow_graph_skeleton(const VegetationRecipe& r, std::span<const std::uint32_t> tile_roots,
                                       PlantSkeleton& skeleton, std::string& error) {
    std::vector<PlantSite> sites;
    if (tile_roots.empty()) sites.push_back({{}, r.seed});
    for (const auto id : tile_roots) {
        const auto p = (gpu_grass_root_uv(id) - .5F) * grass_tile_width(r);
        sites.push_back({{p.x,0,p.y},gpu_grass_hash_u32(r.seed ^ id)});
    }
    return grow_plant(r,sites,skeleton,error);
}

// The socket moves with the parent curve. Keep any authored offset from the socket
// instead of snapping the branch or spray to the centre of the parent.
[[nodiscard]] glm::vec3 attachment_shift(const PlantSkeleton& skeleton, std::span<const AxisStrip> strips,
                                         unsigned parent, float parent_t) {
    if (parent == planting_site || !strips[parent].size) return {};
    const auto& p = skeleton.axes.at(parent);
    const float t = parent_t * static_cast<float>(p.segments);
    const std::size_t k = std::min(static_cast<unsigned>(t), p.segments-1U);
    return strips[parent].sample(parent_t) - glm::mix(p.points.at(k),p.points.at(k+1),t - static_cast<float>(k));
}

void sample_graph_axes(const VegetationRecipe& r, const PlantSkeleton& skeleton, std::span<AxisStrip> strips,
                       unsigned lod, bool leafless, std::span<const unsigned> bare = {}) {
    for (unsigned i = 0; i < skeleton.axes.size(); ++i) {
        const auto& a = skeleton.axes[i];
        if (a.parent != planting_site && !strips[a.parent].size) {
            strips[i] = {};
            continue;
        }
        const auto translation = attachment_shift(skeleton,strips,a.parent,a.parent_t);
        const bool preserve = lod == 0 || (!bare.empty() && bare[i] >= lod);
        strips[i] = sample_plant_axis(r,a,lod,leafless,translation,preserve);
    }
    // Past LOD1 a full end ring costs more triangles than the entire
    // simplified twig. Preserve the continuous axes and use cone tips.
    if (lod <= 1 && (leafless || r.archetype == VegetationArchetype::conifer_tree))
        support_forks(*r.graph,skeleton,strips);
}

struct SprayAppearance {
    glm::vec3 center;
    float height, radius, variation, roll;
    EvaluatedClusterAppearance paint;
};

[[nodiscard]] SprayAppearance spray_appearance(const VegetationRecipe& r, const PlantSpray& s, const GrowthNode& n) {
    const auto center = s.base + s.direction * (s.length * .46F);
    const float h = glm::clamp(center.y / r.height_meters, 0.F, 1.F);
    const float radius = glm::length(glm::vec2(center.x,center.z)) / r.canopy_radius_meters;
    const float variation = gpu_grass_hash_unit(s.seed ^ 0x129a517bU);
    const float roll = n.twist * (2.F * gpu_grass_hash_unit(s.seed ^ 107U) - 1.F);
    return {center,h,radius,variation,roll,evaluate_cluster_appearance(r,s.base,h,radius,variation,s.dry,&n)};
}

[[nodiscard]] bool build_graph_meshes(
    const VegetationRecipe& r, std::span<const std::uint32_t> tile_roots,
    std::array<MeshAccumulator, model_lod_count>& wood,
    std::array<std::vector<FoliageClusterSpec>, model_lod_count>& clusters,
    std::span<GrowthNodeReport> reports,
    std::vector<GrowthSurfaceRange>& surfaces,
    std::string& error) {
    const auto& g = *r.graph;
    PlantSkeleton skeleton;
    if (!grow_graph_skeleton(r,tile_roots,skeleton,error)) return false;
    const auto palm = r.archetype == VegetationArchetype::palm_tree;
    const auto tuft = r.archetype == VegetationArchetype::grass_tuft;
    const auto level = r.lod_keep_ratios;
    std::vector<TrunkRoot> roots;
    for (const auto& a : skeleton.axes) {
        const auto& node = g.nodes[a.node];
        if (a.parent == planting_site || node.kind != GrowthKind::roots || node.guide || node.offset > 0.F) continue;
        const auto& parent = skeleton.axes[a.parent];
        if (parent.parent != planting_site || g.nodes[parent.node].kind != GrowthKind::stem) continue;
        const auto span = a.points[std::max(1U,a.segments/2U)] - a.points[0];
        const float weight = std::clamp(.68F+a.radii[0]/parent.radii[0],0.F,1.F);
        roots.push_back({a.parent,weight*safe_normalize({span.x,0.F,span.z},{1.F,0.F,0.F})});
    }
    std::ranges::sort(roots,{},&TrunkRoot::parent);
    // The first three fractions are authored, even on long fronds. Their
    // area falls off more slowly on the last two levels to preserve outlines.
    const std::array keep{1.F, level[0], level[1], level[2],
        level[2] * (palm ? .76F : tuft ? .66F : .46F), level[2] * (palm ? .58F : tuft ? .41F : .20F)};

    struct SpraySample {
        unsigned key{}, source{};
        FoliageClusterSpec card;
    };
    std::vector<SpraySample> leaves;
    leaves.reserve(skeleton.sprays.size());
    for (unsigned index = 0; index < skeleton.sprays.size(); ++index) {
        const auto& s = skeleton.sprays[index];
        const auto& n = g.nodes.at(s.node);
        const auto [center,h,radius,variation,roll,app] = spray_appearance(r,s,n);
        if (app.pruned) continue;
        FoliageClusterSpec c{};
        c.procedural = true;
        c.node = s.node;
        c.source = leaf_source(n);
        // A plant-wide photo replaces complete sprays. Keep close-up single
        // blades, blossoms and fruit in their own cells at their true size.
        if (r.foliage_style && c.source.leaflets > 1 && (c.source.style <= 19 ||
            c.source.style == custom_leaf_style) && (n.kind == GrowthKind::leaves || n.kind == GrowthKind::needles))
            c.source = LeafSource{.style = r.foliage_style};
        const bool fruit = n.kind == GrowthKind::fruit;
        c.center = s.base;
        c.lobe_center = s.parent == planting_site ? glm::vec3(0,r.height_meters*.22F,0)
            : skeleton.axes[s.parent].points[0];
        c.forward_dir = s.direction;
        c.half_extent = s.width * (palm && !fruit ? .5F/.42F : .5F);
        c.length_ratio = s.length / (2.F * c.half_extent);
        c.arch_camber = s.length * n.bend;
        c.lateral_cup = s.width * .095F;
        const bool single = n.kind == GrowthKind::leaves && c.source.leaflets == 1;
        c.spherize_weight = n.kind == GrowthKind::needles ? .46F : single ? .095F : .32F;
        c.roll_angle = roll;
        c.color_srgb = app.color_srgb;
        // A tile seeds the shoot outline as well as its fitted mesh. Keep
        // the same partition when seasonal pigment changes on a living shoot.
        c.palette_key = !palm && !tuft && (g.season == Season::autumn || g.season == Season::spring)
            ? evaluate_cluster_appearance(r,s.base,h,radius,variation,s.dry,&n,true).color_srgb
            : app.color_srgb;
        c.ao_factor = app.ao;
        c.dryness = app.dryness;
        c.snow = g.snow * glm::clamp(.65F + .31F*h + .24F*variation, 0.F, 1.F);
        c.is_dry_skirt = s.dry;
        c.is_palm_frond = n.kind == GrowthKind::fronds;
        const unsigned style = n.foliage_style ? n.foliage_style : r.foliage_style;
        c.divided_frond = c.is_palm_frond && (style == 6 || style == 12 || style == 13);
        c.is_ribbon_frond = n.kind == GrowthKind::ribbons;
        c.is_sedge = c.is_ribbon_frond && (g.botany == BotanicalSpecies::wetland_reed ||
                                           c.source.style == cattail_style);
        c.tip_twist = c.roll_angle * 1.6F;
        c.side_curve = n.noise * (2.F*variation-1.F);
        c.frond_arch = r.frond_arch * n.gravity * (1.27F - s.order * .57F);
        c.gravity_droop = c.is_ribbon_frond ? n.gravity * r.frond_arch / .55F * (1.18F - .55F*s.order)
                                              : s.length * n.gravity;
        if (!c.is_palm_frond && !c.is_ribbon_frond && s.base.y > 0.F && s.direction.y < .25F) {
            // Shorten pendulous tips as they approach the ground. Moving the
            // attachment or clamping individual vertices would detach a twig
            // from its parent or collapse a complete row of the sheet.
            const float lateral = std::sqrt(std::max(0.F, 1.F-s.direction.y*s.direction.y));
            const float reach = std::max(0.F, c.gravity_droop-s.length*s.direction.y) +
                lateral * (c.half_extent + std::abs(c.arch_camber) + c.lateral_cup);
            const auto scale = std::clamp(s.base.y / std::max(reach,.001F),.06F,1.F);
            c.half_extent *= scale;
            c.arch_camber *= scale;
            c.lateral_cup *= scale;
            c.gravity_droop *= scale;
        }
        c.ribbon_segs = n.segments;
        c.card_cols = (single || (s.width > r.canopy_radius_meters*.255F && g.detail > 1.15F)) ? 2U : 1U;
        c.card_rows = std::max(1U, unsigned(std::ceil(float(n.segments) * std::min(1.F,g.detail))));
        if (c.card_rows == 2 && (n.kind == GrowthKind::leaves || n.kind == GrowthKind::needles) &&
            !single && g.detail <= 1.F) {
            const float bend = std::abs(kPi * c.arch_camber) + c.gravity_droop;
            const auto threshold = std::max(r.height_meters,r.canopy_radius_meters) * .0029F;
            if (.25F*bend < threshold) c.card_rows = 1;
        }
        if (fruit || c.source.style == cattail_style) {
            c.card_rows = std::max(2U,c.card_rows);
            c.card_cols = std::max(3U,unsigned(std::ceil(float(n.sides)*std::min(1.F,g.detail))));
        }
        const auto normalized = glm::vec3(center.x / r.canopy_radius_meters, h*2.F - 1.F,
                                          center.z / r.canopy_radius_meters);
        leaves.push_back({spatial_key(normalized),index,c});
    }

    std::ranges::sort(leaves, [](const SpraySample& a, const SpraySample& b) {
        return a.key != b.key ? a.key < b.key : a.source < b.source;
    });
    // Keep two independent sequences. Adding a few cones must not change
    // which fronds or shoots survive a LOD transition.
    const auto split = std::stable_partition(leaves.begin(),leaves.end(),
        [](const auto& s) { return !s.card.source.is_fruit(); });
    const auto shoots = std::size_t(split-leaves.begin());
    const auto count = shoots ? shoots : leaves.size();
    std::vector<std::size_t> priority;
    priority.reserve(leaves.size());
    const auto rank = [&](std::size_t offset, std::size_t length) {
        const auto size = std::bit_ceil(length);
        for (std::size_t i = 0; i < size; ++i) {
            std::size_t reversed = 0;
            for (std::size_t k = 1; k < size; k <<= 1U) reversed = reversed*2U + ((i & k) ? 1U : 0U);
            if (reversed < length) priority.push_back(offset+reversed);
        }
    };
    rank(0,count);
    rank(count,leaves.size()-count);
    std::vector<AxisStrip> strips(skeleton.axes.size());
    const auto bare = leaves.empty() && !skeleton.axes.empty() ?
        rank_bare_branches(g,skeleton) : std::vector<unsigned>{};
    float branch_area = 0.F;
    for (unsigned lod = 0; lod < model_lod_count; ++lod) {
        auto& mesh = wood[lod];
        sample_graph_axes(r,skeleton,strips,lod,leaves.empty(),bare);
        if (!bare.empty())
            branch_area = preserve_branch_coverage(g,skeleton,strips,
                std::max(r.height_meters,r.canopy_radius_meters),branch_area);
        std::size_t next_root = 0;
        for (unsigned i = 0; i < skeleton.axes.size(); ++i) {
            const auto first_root = next_root;
            while (next_root < roots.size() && roots[next_root].parent == i) ++next_root;
            const auto& n = g.nodes[skeleton.axes[i].node];
            const auto& strip = strips[i];
            if (!strip.size) continue;
            auto& stats = reports[skeleton.axes[i].node];
            ++stats.elements[lod];
            if (n.guide) continue;
            const bool trunk = n.kind == GrowthKind::stem && !tuft;
            const auto before = mesh.indices.size();
            const auto collar = shape_branch_collar(g,skeleton,strips,i,lod,
                std::max(r.height_meters,r.canopy_radius_meters));
            mesh.append_tube_strip(std::span(strip.points).first(strip.size), std::span(strip.radii).first(strip.size),
                strip.sides, 1.F / std::max(.37F, r.trunk_radius_meters * 5.3F),
                palm && trunk ? .12F : 0.F, 19.F, trunk ? r.trunk_flare * .76F : 0.F,
                5.F, trunk ? std::max(1.F, std::round(r.trunk_radius_meters * 4.8F)) : 1.F,
                {.tapered=true, .planted=trunk && !n.input, .snow=g.snow, .collar=collar,
                 .roots=std::span(roots).subspan(first_root,next_root-first_root),
                 .birch=g.botany == BotanicalSpecies::silver_birch,
                 .young=n.kind == GrowthKind::branches && skeleton.axes[i].radii[0] < .046F});
            stats.triangles[lod] += unsigned((mesh.indices.size()-before)/3);
            if (!lod) record_surface(surfaces,mesh.indices.size(),n.id);
        }
        if (count) {
            const float fraction = keep[lod];
            const auto minimum = std::min<std::size_t>(count, palm ? 5 : tuft ? 2 : 4);
            const auto target = std::clamp(std::size_t(std::lround(fraction * float(count))), minimum, count);
            float frond_scale = 1.F;
            if (palm && shoots && lod) {
                float full_area = 0.F, kept_area = 0.F;
                for (std::size_t j = 0; j < count; ++j) {
                    const auto& spray = skeleton.sprays[leaves[priority[j]].source];
                    full_area += spray.length * spray.width;
                    if (j < target) kept_area = full_area;
                }
                frond_scale = glm::clamp(std::pow(full_area / kept_area, .78F), 1.F, 1.72F);
            }
            auto& dest = clusters[lod];
            const auto fruits = leaves.size() - count;
            const auto extras = lod == 0 ? fruits : lod == 1 ? (fruits+1)/2 : 0;
            const auto mixed_blades = lod && !palm && !tuft &&
                std::ranges::count_if(std::span(priority).first(target),[&](std::size_t k) {
                    const auto& c = leaves[k].card;
                    return !c.source.is_fruit() && c.source.leaflets > 1;
                }) >= 4;
            dest.reserve(target+extras);
            for (std::size_t j = 0; j < target+extras; ++j) {
                const auto& sample = leaves[priority[j < target ? j : count+j-target]];
                const auto& s = skeleton.sprays[sample.source];
                auto c = sample.card;
                // Small individual blades add parallax up close. When the
                // parent carries larger shoots, keep their area instead of
                // spending the distance budget on the tiny folded blades.
                if (lod && mixed_blades && c.source.leaflets == 1 &&
                    (lod > 1 || (s.seed & 3U) != 0U)) continue;
                if (palm && !c.source.is_fruit()) {
                    c.half_extent *= frond_scale;
                    c.length_ratio /= frond_scale;
                }
                c.center += attachment_shift(skeleton,strips,s.parent,s.parent_t);
                if (c.is_ribbon_frond) {
                    constexpr std::array segmentation{1.F, .68F, .42F, .29F, .18F, .11F};
                    constexpr std::array tiled{1.F, .41F, .24F, .20F, .18F, .11F};
                    const float fraction_kept = tile_roots.empty() ? segmentation[lod] : tiled[lod];
                    c.ribbon_segs = std::max(1U,unsigned(std::lround(float(c.ribbon_segs)*fraction_kept)));
                }
                dest.push_back(c);
            }
        }
        if (mesh.indices.empty() && clusters[lod].empty()) {
            error = "The growth graph has no visible geometry at LOD" + std::to_string(lod) +
                    ". Enable a visible stem or foliage output.";
            return false;
        }
    }
    return true;
}

void build_tiled_tuft_lod(const VegetationRecipe& recipe, std::uint32_t lod,
                          std::span<const std::uint32_t> roots, MeshAccumulator& bark,
                          std::vector<FoliageClusterSpec>& foliage) {
    VegetationRecipe plant = recipe;
    for (const auto id : roots) {
        const glm::vec2 xz = (gpu_grass_root_uv(id) - 0.5F) * grass_tile_width(recipe);
        const glm::vec3 offset{xz.x, 0.0F, xz.y};
        plant.seed = gpu_grass_hash_u32(recipe.seed ^ id);
        for (std::size_t i = 0; i < plant.paint_strokes.size(); ++i)
            plant.paint_strokes[i].local_center = recipe.paint_strokes[i].local_center - offset;
        const auto first_vertex = bark.vertices.size();
        const auto first_cluster = foliage.size();
        build_grass_tuft_lod(plant, lod, bark, foliage);
        for (auto& vertex : std::span(bark.vertices).subspan(first_vertex)) {
            vertex.position[0] += offset.x;
            vertex.position[2] += offset.z;
        }
        for (auto& cluster : std::span(foliage).subspan(first_cluster)) {
            cluster.center += offset;
            cluster.lobe_center += offset;
        }
    }
}

// Candidate ids and their encoded UVs are shared with the engine's wind and
// surface picker. Filter in reference space, before selecting any LOD prefix.
bool accepts_grass_root(const VegetationRecipe& r, std::span<const unsigned> filters, unsigned id,
                        std::span<GrowthNodeReport> reports) {
    const auto& graph = *r.graph;
    const glm::vec2 uv = gpu_grass_root_uv(id);
    for (auto index : filters) {
        const auto& n = graph.nodes[index];
        if (!growth_active(n,r)) continue;
        const auto key = gpu_grass_hash_u32(r.seed ^ n.seed ^ (n.id * 73991U));
        const auto f = std::max(1, int(std::lround(n.patch_scale)));
        float weight = n.probability;
        if (n.kind == GrowthKind::patch) {
            if (n.patchiness > 0.F)
                weight *= glm::mix(1.F, smooth_value_noise_periodic(uv.x,uv.y,f,f,key), n.patchiness);
        } else {
            float value = 0.F;
            switch (n.mask) {
            case MaskField::noise: value = smooth_value_noise_periodic(uv.x,uv.y,f,f,key); break;
            case MaskField::height: value = gpu_grass_hash_unit(id * 8U + 2); break;
            case MaskField::width: value = gpu_grass_hash_unit(id * 8U + 3); break;
            case MaskField::bend: value = gpu_grass_hash_unit(id * 8U + 4); break;
            case MaskField::radius: value = glm::length(uv-.5F) * 1.41421356F; break;
            case MaskField::bands:
                value = .5F + .5F * std::sin(kTwoPi * (glm::dot(uv,glm::vec2(std::cos(glm::radians(n.yaw)),
                    std::sin(glm::radians(n.yaw))))*n.patch_scale + gpu_grass_hash_unit(key)));
                break;
            }
            if (value < n.start || value > n.end) weight *= 1.F - n.patchiness;
        }
        if (gpu_grass_hash_unit(key ^ id ^ 0x2468bfa7U) >= weight) return false;
        ++reports[index].elements[0];
    }
    return true;
}

// A quadratic spine with a tip displacement d deviates from its chords by
// d/(4*N*N). Include the authored bend envelope. Keep the same tip and roots
// for both indexed triangles and the sequential meshlet builder.
unsigned grass_segments(const VegetationRecipe& r, const GrowthNode& node, float detail, unsigned id, unsigned lod) {
    const auto tip = evaluate_gpu_grass_blade(id,.5F,1.F,0.F).position;
    const auto base = evaluate_gpu_grass_blade(id,.5F,0.F,0.F).position;
    const auto bend = glm::length(glm::vec2(tip.x-base.x,tip.z-base.z)) +
                      (r.grass_wind.enabled ? r.grass_wind.bend * tip.y * tip.y : gpu_grass_max_wind_displacement);
    constexpr std::array scales{1.F,2.6F,5.6F,16.F,32.F,64.F};
    const float tolerance = node.blade_error_mm * .001F * scales.at(lod) / detail;
    const auto needed = unsigned(std::ceil(.5F * std::sqrt(bend / tolerance)));
    constexpr std::array limits{8U,3U,2U,1U,1U,1U};
    return std::clamp(needed, 1U, std::min(node.segments, limits.at(lod)));
}

struct ScoredBlade {
    unsigned blade_index = 0;
    float score = 0.F;
    glm::vec3 mid_pos{};
    EvaluatedClusterAppearance app{};
    unsigned order{}, segments{};
};

// Prefer blades whose projected footprint fills holes between existing shoots.
// Re-rank only the accepted roots. Never change their rest pose or add a blade
// in a painted gap. Wrapping the probes accounts for the next tile at a seam.
void rank_grass_coverage(std::vector<ScoredBlade>& plan, float pitch) {
    constexpr unsigned edge = 40;
    struct Candidate {
        std::array<unsigned,18> cells{};
        float area{}, side_area{}, benefit{};
        unsigned index{};
    };
    std::array<unsigned, std::size_t{edge}*edge> density{};
    const auto evaluate = [&](const Candidate& p) {
        float open = 0;
        for (const auto cell : p.cells) open += 1.F / (1.F + float(density[cell]));
        return p.area * open / float(p.cells.size()) + p.side_area * .075F;
    };
    std::vector<Candidate> candidates;
    candidates.reserve(plan.size());
    for (unsigned i = 0; i < plan.size(); ++i) {
        const auto id = plan[i].blade_index;
        const auto left = evaluate_gpu_grass_blade(id, 0.F, 0.F).position;
        const auto right = evaluate_gpu_grass_blade(id, 1.F, 0.F).position;
        const auto tip = evaluate_gpu_grass_blade(id, .5F, 1.F).position;
        const auto mid = .5F*(left+right);
        const auto width = glm::length(right-left);
        Candidate p;
        p.index = i;
        p.area = width * glm::length(glm::vec2(tip.x-mid.x,tip.z-mid.z));
        p.side_area = width * tip.y;
        // A coarse blade is one triangle. Equal area bands are denser near
        // its wide base. Use the same samples for all prefix sizes.
        for (unsigned j = 0; j < p.cells.size(); ++j) {
            const auto band = j/3U;
            const float t = 1.F - std::sqrt(1.F - (float(band)+.5F)/6.F);
            auto point = glm::mix(glm::mix(left,right,(float(j%3)+.5F)/3.F),tip,t);
            const auto uv = glm::fract(glm::vec2(point.x,point.z) / pitch + .5F);
            const auto cell = glm::min(glm::uvec2(uv * float(edge)),glm::uvec2(edge-1));
            p.cells[j] = cell.x + cell.y * edge;
        }
        p.benefit = evaluate(p);
        candidates.push_back(p);
    }
    const auto less = [](const Candidate& a, const Candidate& b) {
        return a.benefit != b.benefit ? a.benefit < b.benefit : a.index > b.index;
    };
    // The coverage benefit only decreases. A cached score is an upper bound,
    // so only a candidate at the top of the heap needs a fresh evaluation.
    std::ranges::make_heap(candidates, less);
    std::vector<ScoredBlade> ranked;
    ranked.reserve(plan.size());
    while (!candidates.empty()) {
        std::ranges::pop_heap(candidates, less);
        auto& p = candidates.back();
        p.benefit = evaluate(p);
        if (candidates.size() > 1 && less(p,candidates.front())) {
            std::ranges::push_heap(candidates, less);
            continue;
        }
        ranked.push_back(plan[p.index]);
        for (auto cell : p.cells) ++density[cell];
        candidates.pop_back();
    }
    plan.swap(ranked);
}

// Lay out the entire reference patch once. All six levels draw prefixes
// of the post-mask population. A prune stroke cannot backfill the hole
// with a previously hidden blade or promote more blades into a coarser LOD.
std::vector<ScoredBlade> plan_grass_patch(const VegetationRecipe& recipe, std::span<const unsigned> tile_roots,
                                          std::span<GrowthNodeReport> reports) {
    const bool tiled = !tile_roots.empty();
    const auto max_blades = tiled ? unsigned(tile_roots.size()) : recipe.grass_blade_count;
    constexpr std::size_t kTussockCount = 6U;
    std::array<glm::vec2, kTussockCount> tussock_centers{};
    for (std::size_t k = 0U; !tiled && k < kTussockCount; ++k) {
        const float ang = static_cast<float>(k) * 2.3999632F + static_cast<float>(recipe.seed % 31U) * 0.21F;
        const float dist = 0.18F + 0.42F * hash2d_01(static_cast<std::int32_t>(k), 7, recipe.seed);
        tussock_centers[k] = glm::vec2(std::cos(ang) * dist, std::sin(ang) * dist);
    }

    std::vector<ScoredBlade> scored;
    const auto candidate_count = tiled ? max_blades : max_gpu_grass_blades_per_patch;
    scored.reserve(candidate_count);
    for (std::uint32_t i = 0U; i < candidate_count; ++i) {
        const auto b = tiled ? tile_roots[i] : i;
        const GpuGrassBladeSample base = evaluate_gpu_grass_blade(b, 0.5F, 0.0F, 0.0F);
        const GpuGrassBladeSample mid = evaluate_gpu_grass_blade(b, 0.5F, 0.55F, 0.0F);
        const glm::vec2 xz(base.position.x, base.position.z);
        const float rad_dist = glm::length(xz);
        const float rnd = hash2d_01(static_cast<std::int32_t>(b), 19, recipe.seed);
        const EvaluatedClusterAppearance app = evaluate_cluster_appearance(
            recipe,
            mid.position,
            0.55F,
            std::clamp(rad_dist, 0.0F, 1.0F),
            rnd,
            recipe.foliage_mode == VegetationFoliageMode::bare);
        if (!recipe.graph && app.pruned) {
            continue;
        }
        float natural_score = 0.0F;
        if (!tiled) {
            const float disk_t = std::clamp((rad_dist - 0.55F) / (1.15F - 0.55F), 0.0F, 1.0F);
            const float disk_weight = 1.0F - (disk_t * disk_t * (3.0F - 2.0F * disk_t));
            float tussock_w = 0.0F;
            for (const glm::vec2 tc : tussock_centers) {
                const float d2 = glm::dot(xz - tc, xz - tc);
                tussock_w = std::max(tussock_w, std::exp(-d2 * 14.0F));
            }
            natural_score = disk_weight * (0.45F + 0.55F * tussock_w) + rnd * 0.42F;
        }
        scored.push_back(ScoredBlade{
            .blade_index = b,
            .score = natural_score,
            .mid_pos = mid.position,
            .app = app,
            .order = spatial_key({xz.x,0,xz.y}),
        });
    }
    if (!tiled) {
        std::ranges::sort(scored, [](const auto& a, const auto& b) {
            return a.score != b.score ? a.score > b.score : a.blade_index < b.blade_index;
        });
        if (scored.size() > max_blades) scored.resize(max_blades);
    }
    if (recipe.graph) {
        const auto& nodes = recipe.graph->nodes;
        const auto& output = *std::ranges::find(nodes,GrowthKind::blades,&GrowthNode::kind);
        std::array<unsigned,max_growth_depth> chain{};
        unsigned first = unsigned(chain.size());
        for (unsigned id = output.input; id;) {
            const auto filter = std::ranges::find(nodes,id,&GrowthNode::id);
            chain.at(--first) = unsigned(filter-nodes.begin());
            id = filter->input;
        }
        const auto filters = std::span(chain).subspan(first);
        std::erase_if(scored, [&](const auto& blade) {
            return blade.app.pruned || !accepts_grass_root(recipe,filters,blade.blade_index,reports);
        });
        for (const auto index : filters) reports[index].elements.fill(reports[index].elements[0]);
        rank_grass_coverage(scored, tiled ? grass_tile_pitch(recipe) : 1.5F);
    }
    return scored;
}

void pack_blade_strips(std::vector<ScoredBlade>& blades) {
    // The engine's indexed and mesh-shader paths share a stream. The scan
    // builder accepts 64 vertices / 96 triangles. Each independent strip has
    // two more vertices than triangles. Complete strips within a wave avoid
    // evaluating the same two wind-deformed vertices again in the next wave.
    std::ranges::sort(blades, [](const auto& a, const auto& b) {
        return a.order != b.order ? a.order < b.order : a.blade_index < b.blade_index;
    });
    constexpr unsigned width = 64, window = 24;
    std::array<ScoredBlade,window> group;
    std::size_t first = 0;
    unsigned room = width;
    while (first < blades.size()) {
        const unsigned limit = unsigned(std::min(std::size_t(window),blades.size()-first));
        // A tiny subset sum chooses whole blades in Morton order, preferring
        // the earliest matching combination in a bounded neighbourhood.
        std::array<unsigned,width+1> mask{};
        mask[0] = 1U << window;
        for (unsigned j = 0; j < limit && !mask.at(room); ++j) {
            const auto size = blades[first+j].segments*2U + 1U;
            for (auto v = room; v >= size; --v) {
                if (mask[v-size] && !mask[v]) mask[v] = mask[v-size] | (1U<<j);
            }
        }
        auto best = room;
        while (best && !mask.at(best)) --best;
        const auto chosen = mask.at(best);
        unsigned written = 0;
        for (unsigned i = 0; i < limit; ++i)
            if (chosen & (1U<<i)) group.at(written++) = blades[first+i];
        const auto packed = written;
        for (unsigned i = 0; i < limit; ++i)
            if (!(chosen & (1U<<i))) group.at(written++) = blades[first+i];
        std::copy_n(group.begin(),limit,blades.begin()+std::ptrdiff_t(first));
        first += packed;
        room -= best;
        if (room >= 3 && first < blades.size()) {
            // An unavoidable split shares exactly the last pair of vertices.
            room += width - 2U - (blades[first].segments*2U+1U);
            ++first;
        } else room = width;
    }
}

// Stable buckets by strip size preserve the packed vertex counts. Sample
// the hue field in rest space so it moves with the blade during animation.
std::size_t group_grass_pigment(std::span<ScoredBlade> blades, const VegetationRecipe& r, unsigned lod) {
    if (r.color_variation <= 0.F || blades.size() < 64 || lod >= 3)
        return blades.size();
    std::array<std::size_t,9> total{}, cool{};
    std::size_t warm = 0;
    for (auto& b : blades) {
        const auto uv = gpu_grass_root_uv(b.blade_index);
        const float field = smooth_value_noise_periodic(uv.x,uv.y,4,6,r.seed);
        const float hue = .54F*field+.46F*gpu_grass_hash_unit(b.blade_index ^ (r.seed+47U));
        b.score = hue;
        ++total.at(b.segments);
        if (hue > .598F) ++warm;
        else ++cool.at(b.segments);
    }
    // Only introduce the second material if it can cover full waves.
    if (warm < 12 || blades.size()-warm < 12) return blades.size();
    std::array<std::size_t,9> next{};
    for (std::size_t i=1; i<total.size(); ++i) next[i] = next[i-1]+total[i-1];
    auto cold_cursor = next;
    auto warm_cursor = next;
    for (std::size_t i=1; i<cool.size(); ++i) warm_cursor[i] += cool[i];
    std::vector<ScoredBlade> sorted(blades.size());
    for (const auto& b : blades) {
        auto& cursor = b.score > .598F ? warm_cursor : cold_cursor;
        sorted[cursor[b.segments]++] = b;
    }
    std::size_t best = blades.size();
    std::size_t verts = 0, score = std::numeric_limits<std::size_t>::max();
    for (std::size_t j = 0; j < blades.size(); ++j) {
        auto& b = blades[j];
        b = sorted[next[b.segments]++];
        verts += b.segments*2U+1U;
        if (j < 11 || j+12 >= blades.size()) continue;
        const auto delta = std::abs(int(j+1)-int(blades.size()-warm));
        const auto cost = (64U-verts%64U)%64U + std::size_t(delta);
        if (cost < score) { score = cost; best = j+1; }
    }
    return best;
}

void build_gpu_grass_patch_lod(
    const VegetationRecipe& recipe,
    std::span<const unsigned> tile_roots,
    std::span<const ScoredBlade> plan,
    unsigned lod,
    MeshAccumulator& out_mesh,
    glm::vec3& out_avg_tint_srgb,
    std::vector<glm::vec3>& out_centers,
    std::vector<float>& out_radii,
    std::size_t& pigment_boundary,
    bool use_pigment,
    unsigned& emitted) {
    const bool tiled = !tile_roots.empty();
    const auto candidate_count = tiled ? unsigned(tile_roots.size()) : max_gpu_grass_blades_per_patch;
    const auto max_blades = recipe.graph ? unsigned(plan.size()) : tiled ? candidate_count : recipe.grass_blade_count;
    const float mode_mul = recipe.foliage_mode == VegetationFoliageMode::bare ? .22F :
                           recipe.foliage_mode == VegetationFoliageMode::sparse ? .52F : 1.F;
    const float lod_mul = lod == 0 ? 1.F : lod <= 3 ? recipe.lod_keep_ratios[lod-1] :
        recipe.lod_keep_ratios[2] * (lod == 4 ? .46F : .20F);
    const float density = recipe.graph ? std::min(1.F,recipe.foliage_density) : 1.F;
    const auto target = std::clamp(unsigned(std::lround(float(max_blades)*mode_mul*lod_mul*density)),
        lod <= 3 ? 8U : lod == 4 ? 4U : 2U, max_gpu_grass_blades_per_patch);
    const auto active = plan.first(std::min<std::size_t>(target,plan.size()));
    std::vector<ScoredBlade> scored(active.begin(),active.end());
    emitted = unsigned(scored.size());
    std::size_t split = scored.size();
    float twist = 0.F, fold = 0.F;
    if (recipe.graph) {
        const auto& output = *std::ranges::find(recipe.graph->nodes,GrowthKind::blades,&GrowthNode::kind);
        for (auto& blade : scored)
            blade.segments = grass_segments(recipe,output,recipe.graph->detail,blade.blade_index,lod);
        pack_blade_strips(scored);
        if (use_pigment) split = group_grass_pigment(scored,recipe,lod);
        twist = output.twist;
        fold = output.rounding;
    } else {
        std::ranges::sort(scored,{},&ScoredBlade::blade_index);
        for (auto& blade : scored) blade.segments = lod == 0 ? 4U : lod == 1 ? 3U : lod == 2 ? 2U : 1U;
    }
    unsigned vertices = 0;
    for (const auto& blade : scored) vertices += blade.segments*2U+1U;
    out_mesh.vertices.reserve(vertices);
    out_mesh.indices.reserve(std::size_t{3}*(vertices-2U*emitted));

    const auto append_blade = [&](unsigned blade_index, unsigned segs) {
        const std::uint32_t base_v = static_cast<std::uint32_t>(out_mesh.vertices.size());
        const auto variation = 2.F*gpu_grass_hash_unit(recipe.seed^(blade_index*7919U))-1.F;
        const auto add_corner = [&](const GpuGrassCorner corner, const float raw_t) {
            const float clamped_t = std::clamp(raw_t, 0.0F, 1.0F);
            const float side_01 = corner == GpuGrassCorner::left_edge
                ? 0.0F
                : (corner == GpuGrassCorner::right_edge ? 1.0F : 0.5F);
            const GpuGrassBladeSample s = evaluate_gpu_grass_blade(blade_index, side_01, clamped_t, 0.0F);
            const auto uv = encode_gpu_grass_uv(blade_index, corner, clamped_t);
            if (recipe.graph && recipe.grass_wind.enabled) {
                // The GPU applies the wave to this frame. Avoid the cost of
                // splitting a strip down its keel just to vary its normals.
                const auto across = glm::vec3(s.tangent);
                const float curl = fold*(.56F+.23F*variation)*(2.F*side_01-1.F);
                const float roll = twist*variation*clamped_t;
                const auto normal = safe_normalize(s.normal + across*(roll+curl) +
                    glm::vec3(0,-.26F*clamped_t,0),s.normal);
                return out_mesh.add_vertex(s.position,normal,{uv[0],uv[1]},compute_tangent_from_normal(normal,across));
            }
            return out_mesh.add_vertex(s.position, s.normal, glm::vec2(uv[0], uv[1]), s.tangent);
        };

        if (segs == 1U) {
            const std::uint32_t l0 = add_corner(GpuGrassCorner::left_edge, 0.0F);
            const std::uint32_t r0 = add_corner(GpuGrassCorner::right_edge, 0.0F);
            const std::uint32_t tip = add_corner(GpuGrassCorner::center_tip, 1.0F);
            out_mesh.add_triangle_ccw(l0, r0, tip);
        } else {
            for (std::uint32_t i = 0U; i < segs; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(segs);
                static_cast<void>(add_corner(GpuGrassCorner::left_edge, t));
                static_cast<void>(add_corner(GpuGrassCorner::right_edge, t));
            }
            const std::uint32_t tip = add_corner(GpuGrassCorner::center_tip, 1.0F);
            for (std::uint32_t i = 0U; i + 1U < segs; ++i) {
                const std::uint32_t l0 = base_v + i * 2U;
                const std::uint32_t r0 = l0 + 1U;
                const std::uint32_t l1 = base_v + (i + 1U) * 2U;
                const std::uint32_t r1 = l1 + 1U;
                out_mesh.add_triangle_ccw(l0, r0, r1);
                out_mesh.add_triangle_ccw(l0, r1, l1);
            }
            const std::uint32_t last_l = base_v + (segs - 1U) * 2U;
            const std::uint32_t last_r = last_l + 1U;
            out_mesh.add_triangle_ccw(last_l, last_r, tip);
        }
    };

    glm::vec3 tint_sum(0.0F);
    for (std::size_t idx = 0U; idx < scored.size(); ++idx) {
        const auto& sb = scored[idx];
        if (idx == split) pigment_boundary = out_mesh.indices.size();
        append_blade(sb.blade_index,sb.segments);
        tint_sum += sb.app.color_srgb;
        if (lod == 0U && (idx % 4U == 0U)) {
            out_centers.push_back(sb.mid_pos);
            out_radii.push_back(0.24F);
        }
    }
    if (scored.empty()) {
        if (recipe.graph) return;
        emitted = std::min(8U, candidate_count);
        for (std::uint32_t b = 0U; b < emitted; ++b)
            append_blade(tiled ? tile_roots[b] : b,lod == 0 ? 4U : lod == 1 ? 3U : lod == 2 ? 2U : 1U);
        out_avg_tint_srgb = recipe.leaf_dry_srgb;
    } else {
        out_avg_tint_srgb = tint_sum / static_cast<float>(scored.size());
    }
}

[[nodiscard]] Bounds compute_vertex_bounds(const std::span<const CookedModelVertex> vertices) noexcept {
    if (vertices.empty()) {
        return Bounds{};
    }
    glm::vec3 min_p(std::numeric_limits<float>::max());
    glm::vec3 max_p(std::numeric_limits<float>::lowest());
    for (const auto& v : vertices) {
        const glm::vec3 p(v.position[0], v.position[1], v.position[2]);
        min_p = glm::min(min_p, p);
        max_p = glm::max(max_p, p);
    }
    return Bounds{
        .center = (min_p + max_p) * 0.5F,
        .extent = glm::max((max_p - min_p) * 0.5F, glm::vec3(0.05F)),
    };
}

[[nodiscard]] CookedModelCollision build_collision_for_asset(
    const VegetationRecipe& recipe,
    const Bounds bounds) {
    CookedModelCollision coll{};
    coll.authored_in_metadata = true;
    coll.local_bounds.center = {bounds.center.x, bounds.center.y, bounds.center.z};
    coll.local_bounds.half_extents = {bounds.extent.x, bounds.extent.y, bounds.extent.z};
    if (recipe.collision_kind == VegetationCollisionKind::trunk_cylinder &&
        recipe.archetype != VegetationArchetype::grass_patch_gpu &&
        recipe.archetype != VegetationArchetype::grass_tuft) {
        const float r = std::max(0.08F, recipe.trunk_radius_meters * 1.15F);
        const float h = std::max(0.5F, recipe.height_meters * 0.45F);
        coll.submesh_boxes.push_back(CookedCollisionBox{
            .center = {0.0F, h, 0.0F},
            .half_extents = {r, h, r},
        });
    } else if (recipe.collision_kind == VegetationCollisionKind::bounds_box) {
        coll.submesh_boxes.push_back(coll.local_bounds);
    }
    return coll;
}

[[nodiscard]] std::string to_nanemesh_binary_bytes(
    const CookedModelAsset& model,
    std::vector<std::byte>& out_bytes,
    std::string& error) {
    error.clear();
    out_bytes.clear();
    if (model.vertices.empty() || model.indices.empty() || model.submeshes.empty()) {
        error = "Cannot serialize empty vegetation mesh.";
        return error;
    }

    const std::uint64_t submesh_count = model.submeshes.size();
    const std::uint64_t vertex_count = model.vertices.size();
    const std::uint64_t index_count = model.indices.size();
    constexpr std::uint64_t header_bytes = 40U;
    constexpr std::uint64_t submesh_record_bytes = 24U;
    if (submesh_count > (std::numeric_limits<std::uint64_t>::max() - header_bytes) / submesh_record_bytes ||
        vertex_count > std::numeric_limits<std::uint64_t>::max() / cooked_mesh_vertex_stride ||
        index_count > std::numeric_limits<std::uint64_t>::max() / 4U) {
        error = "Cooked vegetation mesh size overflows 64-bit bounds.";
        return error;
    }
    const std::uint64_t submesh_bytes = submesh_count * submesh_record_bytes;
    const std::uint64_t vertex_bytes = vertex_count * cooked_mesh_vertex_stride;
    const std::uint64_t index_bytes = index_count * 4U;
    if (header_bytes + submesh_bytes > std::numeric_limits<std::uint64_t>::max() - vertex_bytes ||
        header_bytes + submesh_bytes + vertex_bytes > std::numeric_limits<std::uint64_t>::max() - index_bytes) {
        error = "Total cooked vegetation mesh size overflows.";
        return error;
    }
    const std::uint64_t total = header_bytes + submesh_bytes + vertex_bytes + index_bytes;
    out_bytes.resize(static_cast<std::size_t>(total));
    std::byte* ptr = out_bytes.data();

    const auto append_pod = [&ptr](const void* src, const std::size_t n) noexcept {
        std::memcpy(ptr, src, n);
        ptr += n;
    };

    static constexpr std::array<char, 8U> kMagic{'V', 'C', 'R', 'M', 'E', 'S', 'H', '\0'};
    const std::uint32_t version = cooked_mesh_binary_version;
    const std::uint32_t stride = cooked_mesh_vertex_stride;
    const auto sc32 = static_cast<std::uint32_t>(submesh_count);
    const std::uint32_t zero32 = 0U;

    append_pod(kMagic.data(), 8U);
    append_pod(&version, 4U);
    append_pod(&stride, 4U);
    append_pod(&vertex_count, 8U);
    append_pod(&index_count, 8U);
    append_pod(&sc32, 4U);
    append_pod(&zero32, 4U);

    for (const auto& sm : model.submeshes) {
        append_pod(&sm.first_index, 8U);
        append_pod(&sm.index_count, 8U);
        append_pod(&sm.material_index, 4U);
        append_pod(&zero32, 4U);
    }

    append_pod(model.vertices.data(), static_cast<std::size_t>(vertex_bytes));
    append_pod(model.indices.data(), static_cast<std::size_t>(index_bytes));
    return {};
}

Json grass_wind_json(const GrassWindSettings& wind) {
    return {{"direction_degrees", wind.direction_degrees}, {"wavelength_m", wind.wavelength},
            {"speed_mps", wind.speed}, {"bend_m", wind.bend}, {"sheen", wind.sheen}};
}

[[nodiscard]] Json build_material_json(const CookedModelMaterial& mat) {
    Json root = Json::object();
    root["schema"] = "nane.asset";
    root["version"] = 1U;
    root["kind"] = "material";
    root["name"] = mat.name;
    if (mat.grass_wind.enabled) root["grass_wind"] = grass_wind_json(mat.grass_wind);

    Json pbr = Json::object();
    pbr["base_color"] = Json::array({
        mat.factors.base_color.r,
        mat.factors.base_color.g,
        mat.factors.base_color.b,
        mat.factors.base_color.a,
    });
    pbr["metallic"] = mat.factors.metallic;
    pbr["roughness"] = mat.factors.roughness;
    pbr["ambient_occlusion"] = mat.factors.ambient_occlusion;
    pbr["ior"] = mat.factors.ior;
    pbr["model"] = std::string(to_token(mat.factors.model));
    if (mat.factors.subsurface_profile != SubsurfaceProfile::none) {
        pbr["subsurface_profile"] = std::string(to_token(mat.factors.subsurface_profile));
        pbr["subsurface_strength"] = mat.factors.subsurface_strength;
    }
    root["pbr"] = std::move(pbr);

    if ((mat.coverage & material_coverage_alpha_mask_bit) != 0U) {
        root["alpha_mode"] = "mask";
        root["alpha_cutoff"] = unpack_alpha_cutoff(mat.coverage);
    } else if ((mat.coverage & material_coverage_alpha_blend_bit) != 0U) {
        root["alpha_mode"] = "blend";
    } else {
        root["alpha_mode"] = "opaque";
    }
    root["double_sided"] = (mat.coverage & material_coverage_two_sided_bit) != 0U;
    root["occlusion_in_metallic_roughness"] = (mat.coverage & material_coverage_packed_ao_bit) != 0U;

    Json textures = Json::object();
    if (mat.base_color_texture) {
        textures["base_color"] = path_to_generic_utf8(*mat.base_color_texture);
    }
    if (mat.normal_texture) {
        textures["normal"] = path_to_generic_utf8(*mat.normal_texture);
    }
    if (mat.metallic_roughness_texture) {
        textures["metallic_roughness"] = path_to_generic_utf8(*mat.metallic_roughness_texture);
    }
    root["textures"] = std::move(textures);
    return root;
}

[[nodiscard]] bool write_cooked_texture_files(
    const std::filesystem::path& package_dir,
    const std::string_view stem,
    const std::string_view usage,
    const std::string_view color_space,
    const IconRgbaImage& image,
    std::array<std::filesystem::path, 2>& out_written,
    std::string& error) {
    if (!image.valid()) {
        error = "Cannot write invalid procedural vegetation texture image.";
        return false;
    }
    const std::filesystem::path tex_dir = package_dir / "textures";
    const std::string png_name = std::string(stem) + ".png";
    const std::string meta_name = std::string(stem) + ".nanetexture.json";
    const std::filesystem::path png_path = tex_dir / png_name;
    const std::filesystem::path meta_path = tex_dir / meta_name;

    const PngEncodeResult encoded = encode_png_rgba(image.pixels, image.width, image.height);
    if (!encoded) {
        error = "Failed to encode vegetation PNG: " + encoded.error;
        return false;
    }
    if (!write_bytes_atomic(png_path, std::as_bytes(std::span<const std::uint8_t>(encoded.bytes)), error)) {
        return false;
    }

    Json tex_json = Json::object();
    tex_json["schema"] = "nane.asset";
    tex_json["version"] = 1U;
    tex_json["kind"] = "texture";
    tex_json["name"] = std::string(stem);
    tex_json["origin"] = "generated";
    tex_json["source"] = "textures/" + png_name;
    tex_json["source_format"] = "png";
    tex_json["usage"] = usage;
    tex_json["color_space"] = color_space;
    tex_json["decode"] = "deferred";
    tex_json["width"] = image.width;
    tex_json["height"] = image.height;
    if (!write_text_atomic(meta_path, tex_json.dump(2), error)) {
        return false;
    }

    out_written = {png_path, meta_path};
    return true;
}

[[nodiscard]] bool write_cooked_model_files(
    const std::filesystem::path& package_dir,
    const std::string_view stem,
    const CookedModelAsset& model,
    const bool include_lods_and_collision,
    const std::string_view lod0_relative_dir,
    const float tile_pitch,
    const std::array<float, model_lod_count>& lod_errors,
    std::filesystem::path& out_model_file,
    std::filesystem::path& out_mesh_file,
    std::string& error) {
    const std::string mesh_filename = std::string(stem) + ".nanemesh";
    const std::string model_filename = std::string(stem) + ".naneasset.json";
    out_mesh_file = package_dir / mesh_filename;
    out_model_file = package_dir / model_filename;

    std::vector<std::byte> mesh_bytes;
    if (!to_nanemesh_binary_bytes(model, mesh_bytes, error).empty()) {
        return false;
    }
    if (!write_bytes_atomic(out_mesh_file, mesh_bytes, error)) {
        return false;
    }

    Json asset_json = Json::object();
    asset_json["schema"] = "nane.asset";
    asset_json["version"] = 1U;
    asset_json["kind"] = "model";
    asset_json["name"] = std::string(stem);
    asset_json["mesh"] = mesh_filename;
    if (tile_pitch > 0.0F) asset_json["grass_tile_pitch"] = tile_pitch;
    asset_json["geometry"] = Json{
        {"vertex_count", model.vertices.size()},
        {"index_count", model.indices.size()},
        {"index_type", "uint32"},
        {"primitive", "triangles"},
        {"vertex_stride", 48U},
        {"vertex_layout",
         {
             {"position", "float3"},
             {"normal", "float3"},
             {"texcoord0", "float2"},
             {"tangent", "float4"},
         }},
    };
    asset_json["generate_lods"] = false;
    asset_json["vegetation"] = true;
    asset_json["detail_aa"] = "coverage";

    Json mats_json = Json::array();
    for (const auto& mat : model.materials) {
        mats_json.push_back(path_to_generic_utf8(mat.relative_path));
    }
    asset_json["materials"] = mats_json;

    Json submeshes_json = Json::array();
    for (const auto& sm : model.submeshes) {
        if (sm.material_index >= model.materials.size()) {
            error = "Vegetation submesh refers to a missing material.";
            return false;
        }
        Json sm_json = Json::object();
        sm_json["name"] = sm.name;
        sm_json["first_index"] = sm.first_index;
        sm_json["index_count"] = sm.index_count;
        sm_json["material_index"] = sm.material_index;
        sm_json["material"] = path_to_generic_utf8(model.materials[sm.material_index].relative_path);
        submeshes_json.push_back(std::move(sm_json));
    }
    asset_json["submeshes"] = std::move(submeshes_json);

    if (include_lods_and_collision) {
        Json lods_json = Json::array();
        for (std::size_t li = 1U; li < model_lod_count; ++li) {
            const std::string lod_ref = std::string(lod0_relative_dir) + "/" +
                                        std::string(stem) + "_lod" + std::to_string(li) + ".naneasset.json";
            lods_json.push_back(Json{
                {"model", lod_ref},
                {"geometric_error", lod_errors[li]},
            });
        }
        asset_json["lods"] = std::move(lods_json);

        Json coll_json = Json::object();
        coll_json["local_bounds"] = Json{
            {"center", model.collision.local_bounds.center},
            {"half_extents", model.collision.local_bounds.half_extents},
        };
        Json boxes_json = Json::array();
        for (const auto& box : model.collision.submesh_boxes) {
            boxes_json.push_back(Json{
                {"center", box.center},
                {"half_extents", box.half_extents},
            });
        }
        coll_json["boxes"] = std::move(boxes_json);
        asset_json["collision"] = std::move(coll_json);
    }

    return write_text_atomic(out_model_file, asset_json.dump(2), error);
}

} // namespace

std::string_view to_token(const VegetationArchetype archetype) noexcept {
    switch (archetype) {
    case VegetationArchetype::grass_patch_gpu: return "grass_patch_gpu";
    case VegetationArchetype::grass_tuft: return "grass_tuft";
    case VegetationArchetype::bush: return "bush";
    case VegetationArchetype::broadleaf_tree: return "broadleaf_tree";
    case VegetationArchetype::conifer_tree: return "conifer_tree";
    case VegetationArchetype::palm_tree: return "palm_tree";
    }
    return "broadleaf_tree";
}

std::optional<VegetationArchetype> parse_vegetation_archetype(const std::string_view token) noexcept {
    if (token == "grass_patch_gpu") return VegetationArchetype::grass_patch_gpu;
    if (token == "grass_tuft") return VegetationArchetype::grass_tuft;
    if (token == "bush") return VegetationArchetype::bush;
    if (token == "broadleaf_tree") return VegetationArchetype::broadleaf_tree;
    if (token == "conifer_tree") return VegetationArchetype::conifer_tree;
    if (token == "palm_tree") return VegetationArchetype::palm_tree;
    return std::nullopt;
}

std::string_view to_token(const VegetationFoliageMode mode) noexcept {
    switch (mode) {
    case VegetationFoliageMode::full: return "full";
    case VegetationFoliageMode::sparse: return "sparse";
    case VegetationFoliageMode::bare: return "bare";
    }
    return "full";
}

std::optional<VegetationFoliageMode> parse_vegetation_foliage_mode(const std::string_view token) noexcept {
    if (token == "full") return VegetationFoliageMode::full;
    if (token == "sparse") return VegetationFoliageMode::sparse;
    if (token == "bare") return VegetationFoliageMode::bare;
    return std::nullopt;
}

std::string_view to_token(const VegetationCollisionKind kind) noexcept {
    switch (kind) {
    case VegetationCollisionKind::none: return "none";
    case VegetationCollisionKind::trunk_cylinder: return "trunk_cylinder";
    case VegetationCollisionKind::bounds_box: return "bounds_box";
    }
    return "trunk_cylinder";
}

std::optional<VegetationCollisionKind> parse_vegetation_collision_kind(const std::string_view token) noexcept {
    if (token == "none") return VegetationCollisionKind::none;
    if (token == "trunk_cylinder") return VegetationCollisionKind::trunk_cylinder;
    if (token == "bounds_box") return VegetationCollisionKind::bounds_box;
    return std::nullopt;
}

std::string_view to_token(const VegetationPaintMode mode) noexcept {
    switch (mode) {
    case VegetationPaintMode::tint: return "tint";
    case VegetationPaintMode::autumn: return "autumn";
    case VegetationPaintMode::dry: return "dry";
    case VegetationPaintMode::prune_bare: return "prune_bare";
    }
    return "tint";
}

std::optional<VegetationPaintMode> parse_vegetation_paint_mode(const std::string_view token) noexcept {
    if (token == "tint") return VegetationPaintMode::tint;
    if (token == "autumn") return VegetationPaintMode::autumn;
    if (token == "dry") return VegetationPaintMode::dry;
    if (token == "prune_bare") return VegetationPaintMode::prune_bare;
    return std::nullopt;
}

std::string_view bark_style_to_token(const std::uint32_t style) noexcept {
    switch (style) {
    case 1U: return "birch";
    case 2U: return "oak";
    case 3U: return "pine";
    case 4U: return "palm";
    case 5U: return "shrub";
    case 6U: return "strangler";
    default: return "auto";
    }
}

std::optional<std::uint32_t> parse_bark_style(const std::string_view token) noexcept {
    if (token == "auto") return 0U;
    if (token == "birch") return 1U;
    if (token == "oak") return 2U;
    if (token == "pine") return 3U;
    if (token == "palm") return 4U;
    if (token == "shrub") return 5U;
    if (token == "strangler") return 6U;
    return std::nullopt;
}

std::string_view foliage_style_to_token(const std::uint32_t style) noexcept {
    switch (style) {
    case 1U: return "birch";
    case 2U: return "oak";
    case 3U: return "shrub";
    case 4U: return "conifer";
    case 5U: return "palm";
    case 6U: return "tree_fern";
    case 7U: return "alocasia";
    case 8U: return "sword_fern";
    case 9U: return "maidenhair";
    case 10U: return "fig_spray";
    case 11U: return "nest_fern";
    case 12U: return "windward_palm";
    case 13U: return "lace_cyathea";
    default: return "auto";
    }
}

std::optional<std::uint32_t> parse_foliage_style(const std::string_view token) noexcept {
    if (token == "auto") return 0U;
    if (token == "birch") return 1U;
    if (token == "oak") return 2U;
    if (token == "shrub") return 3U;
    if (token == "conifer") return 4U;
    if (token == "palm") return 5U;
    if (token == "tree_fern") return 6U;
    if (token == "alocasia") return 7U;
    if (token == "sword_fern") return 8U;
    if (token == "maidenhair") return 9U;
    if (token == "fig_spray") return 10U;
    if (token == "nest_fern") return 11U;
    if (token == "windward_palm") return 12U;
    if (token == "lace_cyathea") return 13U;
    return std::nullopt;
}

std::string sanitize_vegetation_slug(const std::string_view input) {
    std::string out;
    out.reserve(input.size());
    bool prev_sep = true;
    for (const char ch : input) {
        const auto uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) != 0) {
            out.push_back(static_cast<char>(std::tolower(uch)));
            prev_sep = false;
        } else if (!prev_sep) {
            out.push_back('_');
            prev_sep = true;
        }
        if (out.size() >= 64U) {
            break;
        }
    }
    while (!out.empty() && out.back() == '_') {
        out.pop_back();
    }
    if (out.empty()) {
        return "vegetation_asset";
    }
    return out;
}

VegetationRecipe sanitize_vegetation_recipe(VegetationRecipe recipe) {
    recipe.asset_slug = sanitize_vegetation_slug(recipe.asset_slug);
    if (recipe.display_name.empty()) {
        recipe.display_name = recipe.asset_slug;
    } else if (recipe.display_name.size() > 96U) {
        std::size_t end = 96U;
        while (end && (static_cast<unsigned char>(recipe.display_name[end]) & 0xC0U) == 0x80U) --end;
        recipe.display_name.resize(end);
    }

    recipe.height_meters = clamp_finite(recipe.height_meters, 0.2F, 35.0F, 6.0F);
    recipe.canopy_radius_meters = clamp_finite(recipe.canopy_radius_meters, 0.25F, 15.0F, 2.2F);
    recipe.trunk_radius_meters = clamp_finite(recipe.trunk_radius_meters, 0.02F, 2.0F, 0.22F);
    recipe.trunk_lean = clamp_finite(recipe.trunk_lean, 0.0F, 1.5F, 0.14F);
    recipe.trunk_curve = clamp_finite(recipe.trunk_curve, 0.0F, 1.5F, 0.25F);
    recipe.buttress_reach_meters = clamp_finite(recipe.buttress_reach_meters, 0.0F, 6.0F, 0.0F);
    recipe.trunk_flare = clamp_finite(recipe.trunk_flare, 0.0F, 1.2F, 0.35F);
    recipe.bark_roughness = clamp_finite(recipe.bark_roughness, minimum_pbr_roughness, 1.0F, 0.85F);
    recipe.bark_color_srgb = clamp_srgb(recipe.bark_color_srgb, glm::vec3(0.42F, 0.34F, 0.28F));
    recipe.bark_style = std::min(recipe.bark_style, 6U);

    recipe.primary_branches = std::clamp(recipe.primary_branches, 2U, 16U);
    recipe.branch_levels = std::clamp(recipe.branch_levels, 1U, 4U);
    recipe.fork_asymmetry = clamp_finite(recipe.fork_asymmetry, 0.0F, 1.0F, 0.0F);
    recipe.branch_spread = clamp_finite(recipe.branch_spread, 0.2F, 1.4F, 0.72F);
    recipe.branch_droop = clamp_finite(recipe.branch_droop, -0.3F, 1.0F, 0.22F);
    recipe.whorl_count = std::clamp(recipe.whorl_count, 3U, 18U);
    recipe.frond_count = std::clamp(recipe.frond_count, 5U, 44U);
    recipe.frond_arch = clamp_finite(recipe.frond_arch, 0.05F, 1.2F, 0.55F);
    recipe.dry_skirt_ratio = clamp_finite(recipe.dry_skirt_ratio, 0.0F, 0.65F, 0.18F);
    recipe.grass_blade_count = std::clamp(recipe.grass_blade_count, 16U, max_gpu_grass_blades_per_patch);
    auto& tile = recipe.grass_tile;
    tile.center_density = clamp_finite(tile.center_density, 0.0F, 1.0F, 1.0F);
    tile.edge_density = clamp_finite(tile.edge_density, 0.0F, 1.0F, 1.0F);
    tile.transition_softness = clamp_finite(tile.transition_softness, 0.0F, 1.0F, 0.65F);
    tile.overlap = clamp_finite(tile.overlap, 0.0F, 0.45F, 0.15F);
    tile.tufts_per_tile = std::clamp(tile.tufts_per_tile, 1U, 64U);
    auto& wind = recipe.grass_wind;
    wind.direction_degrees = clamp_finite(wind.direction_degrees, -180.F, 180.F, 32.F);
    wind.wavelength = clamp_finite(wind.wavelength, 0.5F, 32.F, 4.F);
    wind.speed = clamp_finite(wind.speed, 0.F, 8.F, 1.4F);
    wind.bend = clamp_finite(wind.bend, 0.F, 0.5F, 0.20F);
    wind.sheen = clamp_finite(wind.sheen, 0.F, 1.F, 0.65F);

    recipe.foliage_style = std::min(recipe.foliage_style, 13U);
    recipe.foliage_density = clamp_finite(recipe.foliage_density, 0.2F, 2.0F, 1.0F);
    recipe.cluster_scale = clamp_finite(recipe.cluster_scale, 0.4F, 2.0F, 1.0F);
    recipe.alpha_cutoff = clamp_finite(recipe.alpha_cutoff, 0.10F, 0.90F, 0.30F);
    recipe.foliage_gloss = clamp_finite(recipe.foliage_gloss, 0.0F, 1.0F, 0.18F);
    recipe.leaf_base_srgb = clamp_srgb(recipe.leaf_base_srgb, glm::vec3(0.20F, 0.44F, 0.14F));
    recipe.leaf_tip_srgb = clamp_srgb(recipe.leaf_tip_srgb, glm::vec3(0.44F, 0.70F, 0.22F));
    recipe.leaf_autumn_srgb = clamp_srgb(recipe.leaf_autumn_srgb, glm::vec3(0.84F, 0.42F, 0.10F));
    recipe.leaf_dry_srgb = clamp_srgb(recipe.leaf_dry_srgb, glm::vec3(0.58F, 0.48F, 0.26F));
    recipe.autumn_amount = clamp_finite(recipe.autumn_amount, 0.0F, 1.0F, 0.0F);
    recipe.dryness_amount = clamp_finite(recipe.dryness_amount, 0.0F, 1.0F, 0.0F);
    recipe.color_variation = clamp_finite(recipe.color_variation, 0.0F, 1.0F, 0.32F);
    recipe.crown_ao = clamp_finite(recipe.crown_ao, 0.0F, 1.0F, 0.42F);
    recipe.subsurface_strength = clamp_finite(recipe.subsurface_strength, 0.0F, 1.0F, 0.72F);
    if (recipe.atlas_resolution <= 384U) {
        recipe.atlas_resolution = 256U;
    } else if (recipe.atlas_resolution <= 768U) {
        recipe.atlas_resolution = 512U;
    } else if (recipe.atlas_resolution <= 1536U) {
        recipe.atlas_resolution = 1024U;
    } else {
        recipe.atlas_resolution = 2048U;
    }
    if (recipe.bark_resolution <= 192U) {
        recipe.bark_resolution = 128U;
    } else if (recipe.bark_resolution <= 384U) {
        recipe.bark_resolution = 256U;
    } else if (recipe.bark_resolution <= 768U) {
        recipe.bark_resolution = 512U;
    } else {
        recipe.bark_resolution = 1024U;
    }

    recipe.lod_keep_ratios[0] = clamp_finite(recipe.lod_keep_ratios[0], 0.15F, 0.90F, 0.55F);
    recipe.lod_keep_ratios[1] = std::min(recipe.lod_keep_ratios[0] - 0.03F, clamp_finite(recipe.lod_keep_ratios[1], 0.08F, 0.70F, 0.28F));
    recipe.lod_keep_ratios[2] = std::min(recipe.lod_keep_ratios[1] - 0.03F, clamp_finite(recipe.lod_keep_ratios[2], 0.04F, 0.50F, 0.12F));
    recipe.lod_keep_ratios[2] = std::max(0.04F, recipe.lod_keep_ratios[2]);

    recipe.lod_geometric_errors[0] = clamp_finite(recipe.lod_geometric_errors[0], 0.005F, 2.0F, 0.035F);
    recipe.lod_geometric_errors[1] = std::max(recipe.lod_geometric_errors[0] + 0.01F, clamp_finite(recipe.lod_geometric_errors[1], 0.02F, 5.0F, 0.095F));
    recipe.lod_geometric_errors[2] = std::max(recipe.lod_geometric_errors[1] + 0.01F, clamp_finite(recipe.lod_geometric_errors[2], 0.05F, 12.0F, 0.22F));

    if (recipe.paint_strokes.size() > maximum_vegetation_paint_strokes) {
        recipe.paint_strokes.erase(
            recipe.paint_strokes.begin(),
            recipe.paint_strokes.begin() + static_cast<std::ptrdiff_t>(recipe.paint_strokes.size() - maximum_vegetation_paint_strokes));
    }
    for (auto& stroke : recipe.paint_strokes) {
        stroke.radius = clamp_finite(stroke.radius, 0.05F, 12.0F, 0.85F);
        stroke.strength = clamp_finite(stroke.strength, 0.05F, 1.0F, 0.85F);
        stroke.falloff = clamp_finite(stroke.falloff, 0.0F, 1.0F, 0.50F);
        stroke.tint_srgb = clamp_srgb(stroke.tint_srgb, glm::vec3(0.85F, 0.42F, 0.14F));
        for (glm::length_t c = 0; c < 3; ++c) {
            stroke.local_center[c] = clamp_finite(stroke.local_center[c], -25.0F, 40.0F, 0.0F);
        }
    }
    return recipe;
}

PlantGraph graph_from_recipe(const VegetationRecipe& recipe) {
    return make_plant_graph(recipe, classify_botanical_species(recipe));
}

float grass_tile_pitch(const VegetationRecipe& recipe) noexcept {
    if (!recipe.grass_tile.enabled || (recipe.archetype != VegetationArchetype::grass_patch_gpu &&
        recipe.archetype != VegetationArchetype::grass_tuft)) return 0.0F;
    return grass_tile_width(recipe) * (1.0F - recipe.grass_tile.overlap);
}

std::optional<VegetationPresetInfo> find_vegetation_preset(const std::string_view preset_id) {
    for (const auto& entry : vegetation_presets()) {
        if (entry.id == preset_id) {
            return entry;
        }
    }
    return std::nullopt;
}

nlohmann::json serialize_vegetation_recipe_json(const VegetationRecipe& raw_recipe) {
    const VegetationRecipe r = sanitize_vegetation_recipe(raw_recipe);
    const auto arr3 = [](const glm::vec3 v) {
        return Json::array({v.x, v.y, v.z});
    };
    Json root = Json::object();
    root["schema"] = vegetation_recipe_schema;
    root["version"] = r.graph ? vegetation_recipe_version : 1U;
    if (r.graph) root["graph"] = serialize_plant_graph(*r.graph);
    root["asset_slug"] = r.asset_slug;
    root["display_name"] = r.display_name;
    root["archetype"] = std::string(to_token(r.archetype));
    root["seed"] = r.seed;
    if (r.archetype == VegetationArchetype::grass_patch_gpu || r.archetype == VegetationArchetype::grass_tuft) {
        const auto& tile = r.grass_tile;
        root["grass_tile"] = {{"enabled", tile.enabled}, {"center_density", tile.center_density},
            {"edge_density", tile.edge_density}, {"transition_softness", tile.transition_softness},
            {"overlap", tile.overlap}, {"tufts_per_tile", tile.tufts_per_tile}};
        root["grass_wind"] = grass_wind_json(r.grass_wind);
        root["grass_wind"]["enabled"] = r.grass_wind.enabled;
    }

    root["growth"] = Json{
        {"height_meters", r.height_meters},
        {"canopy_radius_meters", r.canopy_radius_meters},
        {"trunk_radius_meters", r.trunk_radius_meters},
        {"trunk_lean", r.trunk_lean},
        {"trunk_curve", r.trunk_curve},
        {"trunk_flare", r.trunk_flare},
        {"buttress_reach_meters", r.buttress_reach_meters},
        {"bark_roughness", r.bark_roughness},
        {"bark_color_srgb", arr3(r.bark_color_srgb)},
        {"bark_style", std::string(bark_style_to_token(r.bark_style))},
        {"primary_branches", r.primary_branches},
        {"branch_levels", r.branch_levels},
        {"fork_asymmetry", r.fork_asymmetry},
        {"branch_spread", r.branch_spread},
        {"branch_droop", r.branch_droop},
        {"whorl_count", r.whorl_count},
        {"frond_count", r.frond_count},
        {"frond_arch", r.frond_arch},
        {"dry_skirt_ratio", r.dry_skirt_ratio},
        {"grass_blade_count", r.grass_blade_count},
    };

    root["foliage"] = Json{
        {"mode", std::string(to_token(r.foliage_mode))},
        {"foliage_style", std::string(foliage_style_to_token(r.foliage_style))},
        {"density", r.foliage_density},
        {"cluster_scale", r.cluster_scale},
        {"alpha_cutoff", r.alpha_cutoff},
        {"foliage_gloss", r.foliage_gloss},
        {"leaf_base_srgb", arr3(r.leaf_base_srgb)},
        {"leaf_tip_srgb", arr3(r.leaf_tip_srgb)},
        {"leaf_autumn_srgb", arr3(r.leaf_autumn_srgb)},
        {"leaf_dry_srgb", arr3(r.leaf_dry_srgb)},
        {"autumn_amount", r.autumn_amount},
        {"dryness_amount", r.dryness_amount},
        {"color_variation", r.color_variation},
        {"crown_ao", r.crown_ao},
        {"subsurface_strength", r.subsurface_strength},
        {"atlas_resolution", r.atlas_resolution},
        {"bark_resolution", r.bark_resolution},
    };

    root["optimization"] = Json{
        {"collision", std::string(to_token(r.collision_kind))},
        {"lod_keep_ratios", Json::array({r.lod_keep_ratios[0], r.lod_keep_ratios[1], r.lod_keep_ratios[2]})},
        {"lod_geometric_errors", Json::array({r.lod_geometric_errors[0], r.lod_geometric_errors[1], r.lod_geometric_errors[2]})},
    };

    Json strokes = Json::array();
    for (const auto& s : r.paint_strokes) {
        strokes.push_back(Json{
            {"local_center", arr3(s.local_center)},
            {"radius", s.radius},
            {"strength", s.strength},
            {"falloff", s.falloff},
            {"mode", std::string(to_token(s.mode))},
            {"tint_srgb", arr3(s.tint_srgb)},
        });
    }
    root["paint_strokes"] = std::move(strokes);
    return root;
}

bool deserialize_vegetation_recipe_json(
    const nlohmann::json& root,
    VegetationRecipe& out_recipe,
    std::string& error) {
    error.clear();
    if (!root.is_object()) {
        error = "Vegetation recipe root must be a JSON object.";
        return false;
    }
    if (const auto schema_it = root.find("schema"); schema_it != root.end()) {
        if (!schema_it->is_string() || schema_it->get<std::string>() != vegetation_recipe_schema) {
            error = "Unexpected vegetation recipe schema.";
            return false;
        }
    }

    VegetationRecipe r{};
    if (const auto it = root.find("asset_slug"); it != root.end() && it->is_string()) {
        r.asset_slug = it->get<std::string>();
    }
    if (const auto it = root.find("display_name"); it != root.end() && it->is_string()) {
        r.display_name = it->get<std::string>();
    }
    if (const auto it = root.find("archetype"); it != root.end() && it->is_string()) {
        const auto parsed = parse_vegetation_archetype(it->get<std::string>());
        if (!parsed) {
            error = "Invalid vegetation archetype in recipe.";
            return false;
        }
        r.archetype = *parsed;
    }
    if (const auto it = root.find("seed"); it != root.end() && it->is_number_unsigned()) {
        r.seed = it->get<std::uint32_t>();
    }

    const auto read_f = [](const Json& obj, const char* key, float& target) {
        if (const auto it = obj.find(key); it != obj.end() && it->is_number()) {
            target = it->get<float>();
        }
    };
    const auto read_u = [](const Json& obj, const char* key, std::uint32_t& target) {
        if (const auto it = obj.find(key); it != obj.end() && it->is_number_unsigned()) {
            target = it->get<std::uint32_t>();
        }
    };
    const auto read_v3 = [](const Json& obj, const char* key, glm::vec3& target) {
        if (const auto it = obj.find(key); it != obj.end() && it->is_array() && it->size() == 3U &&
            it->at(0).is_number() && it->at(1).is_number() && it->at(2).is_number()) {
            target = glm::vec3(it->at(0).get<float>(), it->at(1).get<float>(), it->at(2).get<float>());
        }
    };
    const auto read_bark_style = [](const Json& obj, const char* key, std::uint32_t& target) {
        if (const auto it = obj.find(key); it != obj.end()) {
            if (it->is_string()) {
                if (const auto parsed = parse_bark_style(it->get<std::string>())) {
                    target = *parsed;
                }
            } else if (it->is_number_unsigned()) {
                target = it->get<std::uint32_t>();
            }
        }
    };
    const auto read_foliage_style = [](const Json& obj, const char* key, std::uint32_t& target) {
        if (const auto it = obj.find(key); it != obj.end()) {
            if (it->is_string()) {
                if (const auto parsed = parse_foliage_style(it->get<std::string>())) {
                    target = *parsed;
                }
            } else if (it->is_number_unsigned()) {
                target = it->get<std::uint32_t>();
            }
        }
    };

    if (const auto it = root.find("grass_wind"); it != root.end() && it->is_object()) {
        auto& wind = r.grass_wind;
        if (const auto enabled = it->find("enabled"); enabled != it->end() && enabled->is_boolean())
            wind.enabled = enabled->get<bool>();
        read_f(*it, "direction_degrees", wind.direction_degrees);
        read_f(*it, "wavelength_m", wind.wavelength);
        read_f(*it, "speed_mps", wind.speed);
        read_f(*it, "bend_m", wind.bend);
        read_f(*it, "sheen", wind.sheen);
    }
    if (const auto it = root.find("grass_tile"); it != root.end() && it->is_object()) {
        auto& tile = r.grass_tile;
        if (const auto enabled = it->find("enabled"); enabled != it->end() && enabled->is_boolean())
            tile.enabled = enabled->get<bool>();
        read_f(*it, "center_density", tile.center_density);
        read_f(*it, "edge_density", tile.edge_density);
        read_f(*it, "transition_softness", tile.transition_softness);
        read_f(*it, "overlap", tile.overlap);
        read_u(*it, "tufts_per_tile", tile.tufts_per_tile);
    }
    if (const auto g_it = root.find("growth"); g_it != root.end() && g_it->is_object()) {
        read_f(*g_it, "height_meters", r.height_meters);
        read_f(*g_it, "canopy_radius_meters", r.canopy_radius_meters);
        read_f(*g_it, "trunk_radius_meters", r.trunk_radius_meters);
        read_f(*g_it, "trunk_lean", r.trunk_lean);
        read_f(*g_it, "trunk_curve", r.trunk_curve);
        read_f(*g_it, "trunk_flare", r.trunk_flare);
        read_f(*g_it, "buttress_reach_meters", r.buttress_reach_meters);
        read_f(*g_it, "bark_roughness", r.bark_roughness);
        read_v3(*g_it, "bark_color_srgb", r.bark_color_srgb);
        read_bark_style(*g_it, "bark_style", r.bark_style);
        read_u(*g_it, "primary_branches", r.primary_branches);
        read_u(*g_it, "branch_levels", r.branch_levels);
        read_f(*g_it, "fork_asymmetry", r.fork_asymmetry);
        read_f(*g_it, "branch_spread", r.branch_spread);
        read_f(*g_it, "branch_droop", r.branch_droop);
        read_u(*g_it, "whorl_count", r.whorl_count);
        read_u(*g_it, "frond_count", r.frond_count);
        read_f(*g_it, "frond_arch", r.frond_arch);
        read_f(*g_it, "dry_skirt_ratio", r.dry_skirt_ratio);
        read_u(*g_it, "grass_blade_count", r.grass_blade_count);
    }

    if (const auto f_it = root.find("foliage"); f_it != root.end() && f_it->is_object()) {
        if (const auto m_it = f_it->find("mode"); m_it != f_it->end() && m_it->is_string()) {
            if (const auto parsed = parse_vegetation_foliage_mode(m_it->get<std::string>())) {
                r.foliage_mode = *parsed;
            }
        }
        read_foliage_style(*f_it, "foliage_style", r.foliage_style);
        read_f(*f_it, "density", r.foliage_density);
        read_f(*f_it, "cluster_scale", r.cluster_scale);
        read_f(*f_it, "alpha_cutoff", r.alpha_cutoff);
        read_f(*f_it, "foliage_gloss", r.foliage_gloss);
        read_f(*f_it, "gloss", r.foliage_gloss);
        read_v3(*f_it, "leaf_base_srgb", r.leaf_base_srgb);
        read_v3(*f_it, "leaf_tip_srgb", r.leaf_tip_srgb);
        read_v3(*f_it, "leaf_autumn_srgb", r.leaf_autumn_srgb);
        read_v3(*f_it, "leaf_dry_srgb", r.leaf_dry_srgb);
        read_f(*f_it, "autumn_amount", r.autumn_amount);
        read_f(*f_it, "dryness_amount", r.dryness_amount);
        read_f(*f_it, "color_variation", r.color_variation);
        read_f(*f_it, "crown_ao", r.crown_ao);
        read_f(*f_it, "subsurface_strength", r.subsurface_strength);
        read_u(*f_it, "atlas_resolution", r.atlas_resolution);
        read_u(*f_it, "bark_resolution", r.bark_resolution);
    }

    // Convenience top-level aliases so flat MCP / JSON patches apply directly.
    read_bark_style(root, "bark_style", r.bark_style);
    read_foliage_style(root, "foliage_style", r.foliage_style);
    read_f(root, "foliage_gloss", r.foliage_gloss);
    read_f(root, "alpha_cutoff", r.alpha_cutoff);
    read_f(root, "foliage_density", r.foliage_density);
    read_f(root, "bark_roughness", r.bark_roughness);

    if (const auto o_it = root.find("optimization"); o_it != root.end() && o_it->is_object()) {
        if (const auto c_it = o_it->find("collision"); c_it != o_it->end() && c_it->is_string()) {
            if (const auto parsed = parse_vegetation_collision_kind(c_it->get<std::string>())) {
                r.collision_kind = *parsed;
            }
        }
        if (const auto kr_it = o_it->find("lod_keep_ratios"); kr_it != o_it->end() && kr_it->is_array() && kr_it->size() == 3U) {
            for (std::size_t i = 0U; i < 3U; ++i) {
                if (kr_it->at(i).is_number()) {
                    r.lod_keep_ratios[i] = kr_it->at(i).get<float>();
                }
            }
        }
        if (const auto ge_it = o_it->find("lod_geometric_errors"); ge_it != o_it->end() && ge_it->is_array() && ge_it->size() == 3U) {
            for (std::size_t i = 0U; i < 3U; ++i) {
                if (ge_it->at(i).is_number()) {
                    r.lod_geometric_errors[i] = ge_it->at(i).get<float>();
                }
            }
        }
    }

    if (const auto ps_it = root.find("paint_strokes"); ps_it != root.end() && ps_it->is_array()) {
        for (const auto& sj : *ps_it) {
            if (!sj.is_object()) {
                continue;
            }
            VegetationPaintStroke s{};
            read_v3(sj, "local_center", s.local_center);
            read_f(sj, "radius", s.radius);
            read_f(sj, "strength", s.strength);
            read_f(sj, "falloff", s.falloff);
            read_v3(sj, "tint_srgb", s.tint_srgb);
            if (const auto pm_it = sj.find("mode"); pm_it != sj.end() && pm_it->is_string()) {
                if (const auto parsed = parse_vegetation_paint_mode(pm_it->get<std::string>())) {
                    s.mode = *parsed;
                }
            }
            r.paint_strokes.push_back(s);
        }
    }

    if (root.contains("version") && root["version"] != 1 && root["version"] != vegetation_recipe_version) {
        error = "Unsupported vegetation recipe version.";
        return false;
    }
    if (const auto it = root.find("graph"); it != root.end() && !it->is_null()) {
        if (!read_plant_graph(*it, r.graph.emplace(), error)) return false;
    } else if (root.contains("version") && root["version"] == vegetation_recipe_version) {
        error = "Version 2 recipes require a growth graph.";
        return false;
    }
    r = sanitize_vegetation_recipe(std::move(r));
    if (!validate_plant_graph(r, error)) return false;
    out_recipe = std::move(r);
    return true;
}

std::uint32_t GeneratedVegetationAsset::source_node(std::uint32_t first_index) const noexcept {
    if (first_index % 3) return 0;
    const auto range = std::ranges::upper_bound(growth_surfaces,first_index,{},&GrowthSurfaceRange::end_index);
    return range == growth_surfaces.end() ? 0 : range->node_id;
}

bool generate_vegetation_asset(
    const VegetationRecipe& raw_recipe,
    GeneratedVegetationAsset& out_asset,
    std::string& error) {
    error.clear();
    const VegetationRecipe recipe = sanitize_vegetation_recipe(raw_recipe);
    if (!validate_plant_graph(recipe, error)) return false;
    out_asset = GeneratedVegetationAsset{};
    out_asset.recipe = recipe;
    auto& reports = out_asset.report.nodes;
    if (recipe.graph) {
        reports.reserve(recipe.graph->nodes.size());
        for (const auto& n : recipe.graph->nodes) reports.push_back({.id = n.id});
    }
    const auto tile_roots = grass_tile_roots(recipe);
    if (grass_tile_pitch(recipe) > 0.0F && tile_roots.empty()) {
        error = "Set center or edge density above zero to generate a grass tile.";
        return false;
    }

    if (recipe.archetype == VegetationArchetype::grass_patch_gpu) {
        glm::vec3 avg_tint_srgb = recipe.leaf_base_srgb;
        const auto grass_plan = plan_grass_patch(recipe,tile_roots,reports);
        for (std::uint32_t lod = 0U; lod < model_lod_count; ++lod) {
            std::size_t pigment_boundary = 0;
            MeshAccumulator mesh{};
            glm::vec3 lod_tint{};
            build_gpu_grass_patch_lod(
                recipe,
                tile_roots,
                grass_plan,
                lod,
                mesh,
                lod_tint,
                out_asset.foliage_cluster_centers,
                out_asset.foliage_cluster_radii,
                pigment_boundary,
                lod == 0 || out_asset.lod_models.front().submeshes.size() > 1,
                out_asset.report.blade_counts[lod]);
            if (mesh.indices.empty()) {
                error = "All grass roots were removed. Check masks, density and pruning.";
                return false;
            }
            if (lod == 0U) {
                avg_tint_srgb = lod_tint;
            }
            if (recipe.graph) {
                const auto& nodes = recipe.graph->nodes;
                const auto it = std::ranges::find(nodes,GrowthKind::blades,&GrowthNode::kind);
                auto& stats = reports[std::size_t(it-nodes.begin())];
                stats.elements[lod] = out_asset.report.blade_counts[lod];
                stats.triangles[lod] = unsigned(mesh.indices.size()/3);
                if (!lod) record_surface(out_asset.growth_surfaces,mesh.indices.size(),it->id);
            }
            CookedModelAsset& model = out_asset.lod_models[lod];
            model.generate_lods = false;
            // Authored LODs refer to LOD0 material files. Keep the same
            // factors in preview when the distant strip uses one colour.
            model.materials.push_back(lod ? out_asset.lod_models.front().materials.front()
                                          : make_gpu_grass_material(recipe,avg_tint_srgb));
            model.vertices = std::move(mesh.vertices);
            model.indices = std::move(mesh.indices);
            model.submeshes.push_back(CookedModelSubmesh{
                .first_index = 0U,
                .index_count = static_cast<std::uint64_t>(pigment_boundary ? pigment_boundary : model.indices.size()),
                .material_index = 0U,
                .name = "grass_blades",
            });
            if (pigment_boundary) {
                const auto& g = *recipe.graph;
                const float mix = std::min(1.F,recipe.color_variation*2.1F)*(1.F-g.snow*.93F);
                auto late = model.materials.front();
                late.relative_path = "materials/grass_straw.nanematerial.json";
                late.name = "grass_straw";
                late.factors.base_color = glm::mix(glm::vec4(1),glm::vec4(1.F,.84F,.47F,1.F),mix);
                model.materials.front().factors.base_color = glm::mix(glm::vec4(1),glm::vec4(.43F,.89F,.93F,1.F),mix);
                model.materials.emplace_back(std::move(late));
                model.submeshes.push_back(CookedModelSubmesh{
                    .first_index = pigment_boundary,
                    .index_count = model.indices.size()-pigment_boundary,
                    .material_index = 1U,
                    .name = "grass_straw",
                });
            }
            optimize_model_geometry(model);
            for (const auto& part : model.submeshes) if (!validate_gpu_grass_submesh(model.vertices, model.indices, part, error)) {
                error.insert(0,"Internal GPU grass validation failed on LOD" + std::to_string(lod) + ": ");
                return false;
            }
        }
        const Bounds raw_bounds = compute_vertex_bounds(out_asset.lod_models[0].vertices);
        out_asset.bounds = enlarge_gpu_grass_local_bounds(raw_bounds);
        out_asset.lod_models[0].collision = build_collision_for_asset(recipe, out_asset.bounds);
        generate_grass_textures(
            recipe,
            avg_tint_srgb,
            out_asset.grass_albedo,
            out_asset.grass_normal,
            out_asset.grass_orm);
        out_asset.has_bark_textures = false;
        out_asset.has_foliage_textures = false;
        out_asset.has_grass_textures = true;
    } else {
        const BotanicalSpecies species = classify_botanical_species(recipe);
        std::array<MeshAccumulator, model_lod_count> bark_meshes{};
        std::array<std::vector<FoliageClusterSpec>, model_lod_count> lod_clusters{};
        std::vector<FoliageClusterSpec> all_clusters{};

        const bool canopy_card_archetype =
            (recipe.archetype == VegetationArchetype::broadleaf_tree ||
             recipe.archetype == VegetationArchetype::conifer_tree ||
             recipe.archetype == VegetationArchetype::bush);
        const float k1 = std::clamp(recipe.lod_keep_ratios[0], 0.45F, 0.85F);
        const float k2 = std::clamp(std::max(0.32F, recipe.lod_keep_ratios[1]), 0.25F, k1 - 0.05F);
        const float k3 = std::clamp(std::max(0.18F, recipe.lod_keep_ratios[2]), 0.14F, k2 - 0.05F);

        if (recipe.graph) {
            if (!build_graph_meshes(recipe, tile_roots, bark_meshes, lod_clusters, reports,
                                    out_asset.growth_surfaces, error)) return false;
            for (const auto& level : lod_clusters) all_clusters.insert(all_clusters.end(),level.begin(),level.end());
        }
        for (std::uint32_t lod = 0U; !recipe.graph && lod < model_lod_count; ++lod) {
            std::vector<FoliageClusterSpec> unused_bark_lod_clusters{};
            std::vector<FoliageClusterSpec>& cluster_sink =
                (canopy_card_archetype && lod > 0U) ? unused_bark_lod_clusters : lod_clusters[lod];
            switch (recipe.archetype) {
            case VegetationArchetype::broadleaf_tree:
                build_broadleaf_tree_lod(recipe, lod, bark_meshes[lod], cluster_sink);
                break;
            case VegetationArchetype::conifer_tree:
                build_conifer_tree_lod(recipe, lod, bark_meshes[lod], cluster_sink);
                break;
            case VegetationArchetype::palm_tree:
                build_palm_tree_lod(recipe, lod, bark_meshes[lod], cluster_sink);
                break;
            case VegetationArchetype::bush:
                build_bush_lod(recipe, lod, bark_meshes[lod], cluster_sink);
                break;
            case VegetationArchetype::grass_tuft:
                if (tile_roots.empty())
                    build_grass_tuft_lod(recipe, lod, bark_meshes[lod], cluster_sink);
                else
                    build_tiled_tuft_lod(recipe, lod, tile_roots, bark_meshes[lod], cluster_sink);
                break;
            case VegetationArchetype::grass_patch_gpu:
                break;
            }
            if (canopy_card_archetype) {
                if (lod == 0U) {
                    const std::size_t n0 = lod_clusters[0].size();
                    const std::uint32_t c0_cols = (n0 <= 380U) ? 3U : 2U;
                    const std::uint32_t c0_rows = (n0 <= 750U) ? 3U : 2U;
                    for (auto& c : lod_clusters[0]) {
                        c.card_cols = c0_cols;
                        c.card_rows = c0_rows;
                    }
                } else if (!lod_clusters[0].empty()) {
                    // Stratified sampling from LOD0 preserves 3D crown volume and quadrant coverage.
                    const std::size_t n0 = lod_clusters[0].size();
                    const std::array<float, model_lod_count> ratios{1.0F, k1, k2, k3, k3 * 0.46F, k3 * 0.20F};
                    const float keep = ratios[lod];
                    const std::size_t lo_n = std::min<std::size_t>(n0, 4U);
                    const std::size_t max_less = (n0 > lod) ? (n0 - lod) : 1U;
                    const std::size_t hi_n = std::max<std::size_t>(lo_n, max_less);
                    const std::size_t raw_target = static_cast<std::size_t>(
                        std::lround(static_cast<float>(n0) * keep));
                    const std::size_t target_n = std::clamp(raw_target, lo_n, hi_n);
                    lod_clusters[lod].reserve(target_n);
                    for (std::size_t k = 0U; k < target_n; ++k) {
                        const std::size_t idx = static_cast<std::size_t>(
                            (static_cast<std::uint64_t>(k) * n0 + n0 / 2U) / target_n);
                        lod_clusters[lod].push_back(lod_clusters[0][std::min(idx, n0 - 1U)]);
                    }
                }
            }
            for (const auto& c : lod_clusters[lod]) {
                all_clusters.push_back(c);
            }
        }

        const bool any_bark = !bark_meshes[0].indices.empty();
        const bool any_foliage = !all_clusters.empty();
        const bool tuft = recipe.archetype == VegetationArchetype::grass_tuft && tile_roots.empty();
        const bool shrub = recipe.archetype == VegetationArchetype::bush;
        const bool dense_crown = canopy_card_archetype && lod_clusters[0].size() >= 96 &&
                                 lod_clusters[3].size() > (shrub ? 12U : 26U);
        bool project = recipe.graph && recipe.graph->project_canopy && recipe.atlas_resolution >= 512 &&
                       (dense_crown || (tuft && !lod_clusters[0].empty() && !lod_clusters[2].empty()));
        if (project) {
            std::array<LeafSource,canopy_source_tiles> sources{};
            unsigned used = 0;
            for (const auto& c : lod_clusters[0]) {
                if (std::find(sources.begin(),sources.begin()+used,c.source) != sources.begin()+used) continue;
                if (used == sources.size()) { project = false; break; }
                sources[used++] = c.source;
            }
        }

        if (!any_bark && !any_foliage) {
            error = "Generated vegetation model has zero triangles in both bark and foliage submeshes.";
            return false;
        }

        if (any_foliage) {
            if (recipe.archetype == VegetationArchetype::palm_tree) {
                std::array<AtlasTileStyle, 8U> palm_tiles{};
                build_tile_palette<8U>(all_clusters, palm_tiles);
                std::size_t cursor = 0U;
                for (std::uint32_t lod = 0U; lod < model_lod_count; ++lod) {
                    for (auto& c : lod_clusters[lod]) {
                        c.tile_index = all_clusters[cursor++].tile_index;
                    }
                }
                generate_foliage_textures(
                    recipe,
                    species,
                    palm_tiles,
                    out_asset.foliage_atlas,
                    out_asset.foliage_normal,
                    out_asset.foliage_orm,
                    out_asset.report.alpha_coverage_ratio);
            } else {
                std::array<AtlasTileStyle, 16U> sprig_tiles{};
                const auto tile_limit = project ? canopy_source_tiles : unsigned(sprig_tiles.size());
                build_tile_palette<16U>(all_clusters, sprig_tiles, tile_limit);
                std::size_t cursor = 0U;
                for (std::uint32_t lod = 0U; lod < model_lod_count; ++lod) {
                    for (auto& c : lod_clusters[lod]) {
                        c.tile_index = all_clusters[cursor++].tile_index;
                    }
                }
                generate_foliage_textures(
                    recipe,
                    species,
                    std::span(sprig_tiles).first(tile_limit),
                    out_asset.foliage_atlas,
                    out_asset.foliage_normal,
                    out_asset.foliage_orm,
                    out_asset.report.alpha_coverage_ratio);
            }
            out_asset.has_foliage_textures = true;
            for (const auto& c : lod_clusters[0]) {
                out_asset.foliage_cluster_centers.push_back(c.center);
                out_asset.foliage_cluster_radii.push_back(c.half_extent);
            }
        }
        if (any_bark) {
            generate_bark_textures(
                recipe,
                species,
                out_asset.bark_albedo,
                out_asset.bark_normal,
                out_asset.bark_orm);
            out_asset.has_bark_textures = true;
        }

        Bounds canopy_bounds{};
        CanopyDepth canopy_depth{.compact = tuft || (shrub && lod_clusters[3].size() < 72)};
        std::array<FrondProfile,8> wings{};
        std::array<SprigProfile,16> profiles{};
        if (recipe.graph && recipe.archetype == VegetationArchetype::palm_tree && any_foliage) {
            for (unsigned i = 0; i < wings.size(); ++i)
                wings[i].measure(out_asset.foliage_atlas,i,recipe.alpha_cutoff);
        } else if (recipe.graph && canopy_card_archetype && any_foliage) {
            std::array<unsigned,16> max_rows{};
            for (const auto& c : all_clusters) {
                if (c.source.is_fruit() || c.is_ribbon_frond) continue;
                auto& rows = max_rows.at(c.tile_index);
                rows = std::max(rows,c.card_rows);
            }
            for (unsigned i=0; i<profiles.size(); ++i)
                profiles[i].measure(out_asset.foliage_atlas,i,recipe.alpha_cutoff,max_rows[i]);
        }
        for (std::uint32_t lod = 0U; lod < model_lod_count; ++lod) {
            CookedModelAsset& model = out_asset.lod_models[lod];
            model.generate_lods = false;
            MeshAccumulator combined{};

            const bool project_tuft = tuft && out_asset.report.projected_canopy && lod >= 2;
            if (project_tuft) {
                for (auto& stats : reports) {
                    stats.elements[lod] = 0;
                    stats.triangles[lod] = 0;
                }
            } else if (any_bark && !bark_meshes[lod].indices.empty()) {
                const std::uint32_t mat_idx = static_cast<std::uint32_t>(model.materials.size());
                model.materials.push_back(make_bark_material());
                const std::uint64_t first_idx = combined.indices.size();
                combined.vertices = bark_meshes[lod].vertices;
                combined.indices = bark_meshes[lod].indices;
                model.submeshes.push_back(CookedModelSubmesh{
                    .first_index = first_idx,
                    .index_count = static_cast<std::uint64_t>(combined.indices.size()) - first_idx,
                    .material_index = mat_idx,
                    .name = "bark_wood",
                });
            }

            if (!lod_clusters[lod].empty() || project_tuft) {
                const std::uint32_t mat_idx = static_cast<std::uint32_t>(model.materials.size());
                model.materials.push_back(make_foliage_material(recipe));
                const std::uint64_t first_idx = combined.indices.size();
                float size_boost = 1.0F;
                if (lod > 0U) {
                    if (canopy_card_archetype) {
                        float actual_keep =
                            static_cast<float>(lod_clusters[lod].size()) /
                            static_cast<float>(std::max<std::size_t>(1U, lod_clusters[0].size()));
                        if (recipe.graph) {
                            const auto area_sum = [](const auto& clusters) {
                                double sum = 0;
                                for (const auto& c : clusters) if (!c.source.is_fruit())
                                    sum += double(c.half_extent)*c.half_extent*c.length_ratio;
                                return sum;
                            };
                            const auto kept = area_sum(lod_clusters[lod]);
                            if (kept > 0.) actual_keep = float(kept / area_sum(lod_clusters[0]));
                        }
                        constexpr std::array<float, model_lod_count> kTargetArea{1.0F, 1.06F, 1.15F, 1.25F, 1.38F, 1.50F};
                        // A dense crown already overlaps in depth. Growing
                        // every remaining card to cover more than LOD0 wastes
                        // fragment work, especially in overlapping forests.
                        constexpr std::array kGraphArea{1.F,.94F,.87F,.81F,.85F,.91F};
                        const auto& area = recipe.graph ? kGraphArea : kTargetArea;
                        size_boost = std::clamp(
                            std::sqrt(area[lod] / std::max(0.012F, actual_keep)),
                            1.12F,
                            lod <= 3U ? 3.0F : 6.5F);
                    } else {
                        size_boost = (lod == 1U) ? 1.35F : ((lod == 2U) ? 1.75F : 2.20F);
                        if (tuft && recipe.graph && lod == 1 && !any_bark)
                            size_boost = 1.16F;
                    }
                }
                const auto first_leaf_vertex = combined.vertices.size();
                // Keep individual clumps on their actual sites. A single
                // depth proxy for a repeated tile shows long grid seams.
                const float ribbon_width = recipe.graph && !tile_roots.empty() && lod > 0 ?
                    std::clamp(std::pow(float(lod_clusters[0].size())/float(lod_clusters[lod].size()),.87F),1.F,4.95F) :
                    size_boost;
                // Keep a layer of real shoots on the first projected LOD.
                // They break the outline at grazing angles without inflating
                // individual sprays to several times their original length.
                const bool hybrid = !tuft && (lod == 2 || lod == 3) && out_asset.report.projected_canopy &&
                    (shrub || lod_clusters[3].size() >= 72);
                const bool use_slices = out_asset.report.projected_canopy && (lod >= 4 || hybrid || project_tuft);
                if (use_slices) {
                    auto volume = canopy_bounds;
                    if (lod == 2 && hybrid) volume.extent *= .92F;
                    append_canopy_slices(combined.vertices,combined.indices,volume,recipe.atlas_resolution,lod,canopy_depth);
                    out_asset.report.projection_triangles[lod] = unsigned((combined.indices.size()-first_idx)/3);
                }
                if (!use_slices || hybrid) {
                    auto samples = std::span{lod_clusters[lod]};
                    if (hybrid) {
                        samples = samples.first(lod == 2 ? samples.size() * 2 / 3 : samples.size() * 9 / 20);
                        size_boost = std::clamp(size_boost * (lod == 2 ? .92F : .95F), 1.12F, 2.35F);
                    }
                    for (const auto& c : samples) {
                        const auto base = combined.vertices.size();
                        const auto before = combined.indices.size();
                        const float boost = c.is_ribbon_frond ? ribbon_width : size_boost;
                        append_foliage_cluster_geometry(combined,c,lod,recipe.atlas_resolution,boost,
                                                       recipe.archetype == VegetationArchetype::palm_tree,wings,profiles);
                        if (recipe.graph) {
                            ++reports[c.node].elements[lod];
                            reports[c.node].triangles[lod] += unsigned((combined.indices.size()-before)/3);
                            if (!lod) record_surface(out_asset.growth_surfaces,combined.indices.size(),reports[c.node].id);
                        }
                        if (recipe.graph && canopy_card_archetype && lod > 0 && !c.source.is_fruit()) {
                            // Grow around the original sprig rather than extending
                            // every enlarged tip out of the crown. Translate whole
                            // cards at its edges so the triangles keep their area.
                            auto card = std::span{combined.vertices}.subspan(base);
                            const auto b = compute_vertex_bounds(card);
                            const auto half = glm::max(canopy_bounds.extent - b.extent,glm::vec3(0));
                            const auto pivot = c.center + (b.center - c.center) / size_boost;
                            const auto target = glm::clamp(pivot,canopy_bounds.center-half,canopy_bounds.center+half);
                            const float scale = std::min({1.F, canopy_bounds.extent.x / std::max(b.extent.x,1.e-7F),
                                canopy_bounds.extent.y / std::max(b.extent.y,1.e-7F),
                                canopy_bounds.extent.z / std::max(b.extent.z,1.e-7F)});
                            for (auto& vertex : card) {
                                auto& p = vertex.position;
                                const auto fitted = target + std::max(.01F,scale) * (glm::vec3(p[0],p[1],p[2])-b.center);
                                p = {fitted.x,fitted.y,fitted.z};
                            }
                        }
                    }
                }
                if (tuft && project && lod == 0) {
                    canopy_bounds = compute_vertex_bounds(combined.vertices);
                } else if (canopy_card_archetype && !use_slices) {
                    auto leaves = std::span{combined.vertices}.subspan(first_leaf_vertex);
                    if (lod == 0U) {
                        canopy_bounds = compute_vertex_bounds(leaves);
                    } else if (!recipe.graph) {
                        for (auto& vertex : leaves) {
                            auto& p = vertex.position;
                            const auto bounded = glm::clamp(glm::vec3(p[0], p[1], p[2]),
                                canopy_bounds.center - canopy_bounds.extent, canopy_bounds.center + canopy_bounds.extent);
                            p = {bounded.x, bounded.y, bounded.z};
                        }
                    }
                }
                model.submeshes.push_back(CookedModelSubmesh{
                    .first_index = first_idx,
                    .index_count = static_cast<std::uint64_t>(combined.indices.size()) - first_idx,
                    .material_index = mat_idx,
                    .name = "foliage_canopy",
                });
            }

            model.vertices = std::move(combined.vertices);
            model.indices = std::move(combined.indices);
            // No prepared LOD ranges yet. The SDK deduplicates vertices but
            // keeps the original triangle order used by the editor picker.
            optimize_model_geometry(model);
            // Decide after LOD1 so petioles count toward the actual budget.
            // Compact projections use 48, 36, 20 and 12 triangles at LOD2–5.
            if (lod == 1 && project && (!tuft || model.indices.size() > std::size_t{48} * 3)) {
                out_asset.report.projected_canopy = project_canopy_slices(out_asset,canopy_bounds,canopy_depth);
                std::size_t covered = 0;
                const auto& pixels = out_asset.foliage_atlas.pixels;
                const auto cutoff = to_unorm8(recipe.alpha_cutoff);
                for (std::size_t i = 3; i < pixels.size(); i += 4) covered += pixels[i] >= cutoff;
                out_asset.report.alpha_coverage_ratio = float(covered) * 4.F / float(pixels.size());
            }
        }

        out_asset.bounds = compute_vertex_bounds(out_asset.lod_models[0].vertices);
        out_asset.lod_models[0].collision = build_collision_for_asset(recipe, out_asset.bounds);
        if (any_foliage && recipe.crown_ao > 0.0F &&
            !VegetationSurfacePicker::bake_sky_visibility(out_asset, error)) return false;
    }

    if (recipe.grass_wind.enabled && (recipe.archetype == VegetationArchetype::grass_patch_gpu ||
        recipe.archetype == VegetationArchetype::grass_tuft)) {
        for (auto& lod : out_asset.lod_models) for (auto& mat : lod.materials) {
            mat.grass_wind = recipe.grass_wind;
            mat.coverage |= material_grass_wind_bit;
        }
        out_asset.bounds.extent += glm::vec3(recipe.grass_wind.bend, 0.F, recipe.grass_wind.bend);
    }
    VegetationOptimizationReport& rep = out_asset.report;
    rep.uses_gpu_grass = (recipe.archetype == VegetationArchetype::grass_patch_gpu);
    rep.has_foliage_submesh = out_asset.has_foliage_textures;
    rep.geometric_errors = {
        0.0F,
        recipe.lod_geometric_errors[0],
        recipe.lod_geometric_errors[1],
        recipe.lod_geometric_errors[2],
        recipe.lod_geometric_errors[2] * 2.1F,
        recipe.lod_geometric_errors[2] * 4.3F,
    };

    std::uint64_t total_verts = 0U;
    std::uint64_t total_indices = 0U;
    for (std::uint32_t lod = 0U; lod < model_lod_count; ++lod) {
        auto& m = out_asset.lod_models[lod];
        m.vegetation = true;
        // Each file represents one authored level. Supply its local ranges
        // to the same scan builder that prepares the final runtime asset.
        for (auto& sub : m.submeshes) {
            sub.lod_first[0] = static_cast<unsigned>(sub.first_index);
            sub.lod_count[0] = static_cast<unsigned>(sub.index_count);
            auto& tris = sub.name == "bark_wood" ? rep.wood_triangles : rep.leaf_triangles;
            tris[lod] += static_cast<unsigned>(sub.index_count / 3);
        }
        const auto prepared = prepare_meshlets(m, MeshShaderMode::vegetation,maximum_prepared_asset_bytes);
        for (const auto& ranges : prepared.submeshes) {
            rep.meshlets[lod] += ranges[0].count;
            for (unsigned j = 0; j < ranges[0].count; ++j)
                rep.meshlet_vertices[lod] += prepared.words.at(ranges[0].first_word + j*8U + 2U);
        }
        rep.meshlet_bytes_total += prepared.words.size() * sizeof(std::uint32_t);
        rep.vertices[lod] = static_cast<std::uint32_t>(m.vertices.size());
        rep.triangles[lod] = static_cast<std::uint32_t>(m.indices.size() / 3U);
        rep.submeshes[lod] = static_cast<std::uint32_t>(m.submeshes.size());
        total_verts += m.vertices.size();
        total_indices += m.indices.size();
    }
    rep.float_vertex_bytes_total = total_verts * 48ULL + total_indices * 4ULL;
    rep.packed_vertex_bytes_total = total_verts * 28ULL + total_indices * 4ULL;
    rep.texture_rgba_bytes_total = 0U;
    if (out_asset.has_bark_textures) {
        rep.texture_rgba_bytes_total += out_asset.bark_albedo.pixels.size() +
                                        out_asset.bark_normal.pixels.size() +
                                        out_asset.bark_orm.pixels.size();
    }
    if (out_asset.has_foliage_textures) {
        rep.texture_rgba_bytes_total += out_asset.foliage_atlas.pixels.size() +
                                        out_asset.foliage_normal.pixels.size() +
                                        out_asset.foliage_orm.pixels.size();
    }
    if (out_asset.has_grass_textures) {
        rep.texture_rgba_bytes_total += out_asset.grass_albedo.pixels.size() +
                                        out_asset.grass_normal.pixels.size() +
                                        out_asset.grass_orm.pixels.size();
    }

    // Estimate foliage card overdraw factor from total LOD0 foliage triangle area vs bounding silhouette
    if (rep.has_foliage_submesh && out_asset.lod_models[0].submeshes.size() >= 1U) {
        const auto& sm = out_asset.lod_models[0].submeshes.back();
        double foliage_area = 0.0;
        const auto& verts = out_asset.lod_models[0].vertices;
        const auto& inds = out_asset.lod_models[0].indices;
        for (std::uint64_t i = sm.first_index; i + 2U < sm.first_index + sm.index_count; i += 3U) {
            const auto& pa = verts[inds[static_cast<std::size_t>(i)]].position;
            const auto& pb = verts[inds[static_cast<std::size_t>(i + 1U)]].position;
            const auto& pc = verts[inds[static_cast<std::size_t>(i + 2U)]].position;
            const glm::vec3 a(pa[0], pa[1], pa[2]);
            const glm::vec3 b(pb[0], pb[1], pb[2]);
            const glm::vec3 c(pc[0], pc[1], pc[2]);
            foliage_area += 0.5 * static_cast<double>(glm::length(glm::cross(b - a, c - a)));
        }
        const float silhouette = std::max(0.25F, 4.0F * out_asset.bounds.extent.x * out_asset.bounds.extent.y);
        rep.estimated_overdraw_factor = std::clamp(
            static_cast<float>(foliage_area / silhouette) * std::max(0.25F, rep.alpha_coverage_ratio),
            1.0F,
            12.0F);
    } else if (rep.uses_gpu_grass) {
        rep.alpha_coverage_ratio = 1.0F;
        rep.estimated_overdraw_factor = 1.15F;
    }

    const std::uint32_t lod0_tris = rep.triangles[0];
    if (lod0_tris <= 15000U && rep.estimated_overdraw_factor <= 4.8F && rep.triangles[3] <= 2200U && rep.triangles[3] < rep.triangles[0]) {
        rep.budget_grade = "A";
        rep.budget_notes = "Optimal real-time instancing & GPU-driven visibility budget.";
    } else if (lod0_tris <= 28000U && rep.estimated_overdraw_factor <= 6.8F) {
        rep.budget_grade = "B";
        rep.budget_notes = "Balanced hero/forest foliage budget; good LOD dropoff.";
    } else if (lod0_tris <= 45000U) {
        rep.budget_grade = "C";
        rep.budget_notes = "Heavy LOD0 density or card overdraw; tune LOD keep ratios for dense forests.";
    } else {
        rep.budget_grade = "D";
        rep.budget_notes = "High polygon/overdraw cost; reduce density, branch levels, or blade count.";
    }
    return true;
}

static bool write_vegetation_package(
    const GeneratedVegetationAsset& asset,
    const std::filesystem::path& asset_root,
    const std::filesystem::path& rel_dir,
    VegetationExportSummary& out_summary,
    std::string& error) {
    error.clear();
    out_summary = VegetationExportSummary{};
    std::error_code ec;
    const std::string slug = sanitize_vegetation_slug(asset.recipe.asset_slug);
    const std::filesystem::path package_dir = asset_root / rel_dir;
    std::filesystem::create_directories(package_dir, ec);
    if (ec) {
        error = "Failed to create vegetation package directory: " + ec.message();
        return false;
    }

    struct TextureOutput {
        std::string_view stem, usage, color_space;
        const IconRgbaImage& image;
        std::array<std::filesystem::path, 2> files{};
        std::string error{};
        bool written = false;
    };
    std::vector<TextureOutput> textures;
    textures.reserve(9);
    if (asset.has_bark_textures) {
        textures.push_back({"bark_albedo", "base_color", "srgb", asset.bark_albedo});
        textures.push_back({"bark_normal", "normal", "linear", asset.bark_normal});
        textures.push_back({"bark_orm", "metallic_roughness", "linear", asset.bark_orm});
    }
    if (asset.has_foliage_textures) {
        textures.push_back({"foliage_atlas", "base_color", "srgb", asset.foliage_atlas});
        textures.push_back({"foliage_normal", "normal", "linear", asset.foliage_normal});
        textures.push_back({"foliage_orm", "metallic_roughness", "linear", asset.foliage_orm});
    }
    if (asset.has_grass_textures) {
        textures.push_back({"grass_albedo", "base_color", "srgb", asset.grass_albedo});
        textures.push_back({"grass_normal", "normal", "linear", asset.grass_normal});
        textures.push_back({"grass_orm", "metallic_roughness", "linear", asset.grass_orm});
    }
    parallel_for_jobs(textures.size(), [&](const std::size_t i) {
        auto& tex = textures[i];
        tex.written = write_cooked_texture_files(package_dir, tex.stem, tex.usage,
            tex.color_space, tex.image, tex.files, tex.error);
    });
    for (const auto& tex : textures) {
        if (!tex.written) { error = tex.error; return false; }
        out_summary.texture_files.insert(out_summary.texture_files.end(), tex.files.begin(), tex.files.end());
    }

    // Export unique materials used across LODs
    std::map<std::string, CookedModelMaterial> unique_materials;
    for (const auto& mat : asset.lod_models[0].materials) {
        unique_materials[path_to_generic_utf8(mat.relative_path)] = mat;
    }
    for (const auto& [rel_path, mat] : unique_materials) {
        if (!StudioAssetPublication::valid_relative_path(rel_path)) {
            error = "Invalid generated vegetation material path.";
            return false;
        }
        const std::filesystem::path mat_abs = (package_dir / std::filesystem::path(rel_path)).make_preferred();
        const Json mat_json = build_material_json(mat);
        if (!write_text_atomic(mat_abs, mat_json.dump(2), error)) {
            return false;
        }
        out_summary.material_files.push_back(mat_abs);
    }

    const std::string rel_dir_generic = path_to_generic_utf8(rel_dir);
    for (std::size_t lod = 0U; lod < model_lod_count; ++lod) {
        const std::string stem = (lod == 0U) ? slug : (slug + "_lod" + std::to_string(lod));
        if (!write_cooked_model_files(
                package_dir,
                stem,
                asset.lod_models[lod],
                lod == 0U,
                rel_dir_generic,
                grass_tile_pitch(asset.recipe),
                asset.report.geometric_errors,
                out_summary.model_files[lod],
                out_summary.mesh_files[lod],
                error)) {
            return false;
        }
    }

    // Save non-destructive sidecar recipe alongside LOD0 model
    const std::string recipe_filename = slug + ".naneveg.json";
    out_summary.recipe_file = package_dir / recipe_filename;
    const Json recipe_json = serialize_vegetation_recipe_json(asset.recipe);
    if (!write_text_atomic(out_summary.recipe_file, recipe_json.dump(2), error)) {
        return false;
    }

    out_summary.asset_root = asset_root;
    out_summary.package_directory = package_dir;
    out_summary.lod0_model_file = out_summary.model_files[0];
    out_summary.lod0_relative_path = rel_dir_generic + "/" + slug + ".naneasset.json";
    out_summary.recipe_relative_path = rel_dir_generic + "/" + recipe_filename;

    // Validate full engine cooked model & texture contracts immediately
    CookedModelLoadResult loaded = load_cooked_model_asset(asset_root, out_summary.lod0_relative_path);
    if (!loaded) {
        error = "Exported vegetation failed engine validation at " + path_to_generic_utf8(loaded.error().path) +
            ": " + loaded.error().message;
        return false;
    }
    if (asset.has_bark_textures) {
        for (const std::string_view tex_stem : {"bark_albedo", "bark_normal", "bark_orm"}) {
            const CookedTextureLoadResult tex_res = load_cooked_texture_asset(
                asset_root,
                rel_dir_generic + "/textures/" + std::string(tex_stem) + ".nanetexture.json");
            if (!tex_res) {
                error = "Exported bark texture (" + std::string(tex_stem) + ") failed engine validation: " + tex_res.error().message;
                return false;
            }
        }
    }
    if (asset.has_foliage_textures) {
        for (const std::string_view tex_stem : {"foliage_atlas", "foliage_normal", "foliage_orm"}) {
            const CookedTextureLoadResult tex_res = load_cooked_texture_asset(
                asset_root,
                rel_dir_generic + "/textures/" + std::string(tex_stem) + ".nanetexture.json");
            if (!tex_res) {
                error = "Exported foliage texture (" + std::string(tex_stem) + ") failed engine validation: " + tex_res.error().message;
                return false;
            }
        }
    }
    if (asset.has_grass_textures) {
        for (const std::string_view tex_stem : {"grass_albedo", "grass_normal", "grass_orm"}) {
            const CookedTextureLoadResult tex_res = load_cooked_texture_asset(
                asset_root,
                rel_dir_generic + "/textures/" + std::string(tex_stem) + ".nanetexture.json");
            if (!tex_res) {
                error = "Exported grass texture (" + std::string(tex_stem) + ") failed engine validation: " + tex_res.error().message;
                return false;
            }
        }
    }
    return true;
}

bool export_vegetation_package(
    const GeneratedVegetationAsset& asset,
    const std::filesystem::path& asset_root,
    const std::string_view category_subdir,
    VegetationExportSummary& out_summary,
    std::string& error) {
    error.clear();
    out_summary = {};
    const auto category = category_subdir.empty() ? std::filesystem::path("models/vegetation") :
        std::filesystem::path(std::u8string(category_subdir.begin(), category_subdir.end()));
    const auto package = (category / sanitize_vegetation_slug(asset.recipe.asset_slug)).make_preferred();
    StudioAssetPublication publication;
    if (asset_root.empty()) { error = "Asset root path cannot be empty."; return false; }
    if (!publication.begin(asset_root, package, error)) return false;
    VegetationExportSummary staged;
    const auto& staging_root = publication.staging_root();
    if (!write_vegetation_package(asset, staging_root, package, staged, error)) return false;

    std::array<std::string, model_lod_count - 1U> lod_errors;
    parallel_for_jobs(lod_errors.size(), [&](const std::size_t index) {
        const auto lod = index + 1U;
        const auto model = load_cooked_model_asset(staging_root, staged.model_files[lod].lexically_relative(staging_root));
        if (!model) lod_errors[index] = "Vegetation LOD" + std::to_string(lod) + " validation failed: " + model.error().message;
    });
    for (const auto& message : lod_errors) {
        if (!message.empty()) { error = message; return false; }
    }
    std::vector<std::filesystem::path> entries;
    const auto publish_path = [&](std::filesystem::path& path) {
        entries.push_back(path.lexically_relative(staging_root));
        path = asset_root / entries.back();
    };
    for (auto& path : staged.texture_files) publish_path(path);
    for (auto& path : staged.material_files) publish_path(path);
    for (auto& path : staged.mesh_files) publish_path(path);
    for (auto& path : staged.model_files) publish_path(path);
    publish_path(staged.recipe_file);
    staged.asset_root = asset_root;
    staged.package_directory = asset_root / package;
    staged.lod0_model_file = staged.model_files.front();
    if (!publication.commit(entries, error)) return false;
    out_summary = std::move(staged);
    return true;
}

bool export_vegetation_preview_package(
    const GeneratedVegetationAsset& asset,
    const std::filesystem::path& preview_asset_root,
    std::array<std::string, model_lod_count>& out_lod_relative_paths,
    std::string& error) {
    VegetationExportSummary main_summary{};
    if (!export_vegetation_package(asset, preview_asset_root, "preview", main_summary, error)) {
        return false;
    }
    const std::string slug = sanitize_vegetation_slug(asset.recipe.asset_slug);
    const std::string base = "preview/" + slug + "/";
    out_lod_relative_paths[0] = main_summary.lod0_relative_path;
    for (std::size_t level = 1; level < model_lod_count; ++level) {
        out_lod_relative_paths[level] = base + slug + "_lod" + std::to_string(level) + ".naneasset.json";
    }
    return true;
}

bool export_vegetation_skeleton(const std::filesystem::path& path, const VegetationRecipe& recipe, std::string& error) {
    error.clear();
    auto filename = path_to_generic_utf8(path.filename());
    for (char& c : filename) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (filename.ends_with(".naneveg.json") || filename.ends_with(".naneasset.json")) {
        error = "Choose a separate skeleton file outside the recipe and model filenames.";
        return false;
    }
    if (!recipe.graph || recipe.archetype == VegetationArchetype::grass_patch_gpu) {
        error = "Skeleton export requires a growth graph with axes or sprays. Legacy recipes and GPU patches have none.";
        return false;
    }
    const auto r = sanitize_vegetation_recipe(recipe);
    const auto& g = *r.graph;
    const auto tile_roots = grass_tile_roots(r);
    if (grass_tile_pitch(r) > 0.F && tile_roots.empty()) {
        error = "Set center or edge density above zero to generate a grass tile.";
        return false;
    }
    PlantSkeleton skeleton;
    if (!grow_graph_skeleton(r,tile_roots,skeleton,error)) return false;
    if (skeleton.axes.empty() && skeleton.sprays.empty()) {
        error = "The graph grew no axes or sprays for this season.";
        return false;
    }

    // Hero uses a different minimum radius when pruning removes the last spray.
    const bool leafless = std::ranges::all_of(skeleton.sprays,[&](const PlantSpray& s) {
        return spray_appearance(r,s,g.nodes.at(s.node)).paint.pruned;
    });
    std::vector<AxisStrip> strips(skeleton.axes.size());
    sample_graph_axes(r,skeleton,strips,0,leafless);

    const auto vec = [](glm::vec3 p) { return Json::array({p.x,p.y,p.z}); };
    const auto points = [](const auto& axis, unsigned count) {
        auto result = Json::array();
        for (unsigned k = 0; k < count; ++k) {
            const auto p = axis.points.at(k);
            result.push_back(Json::array({p.x,p.y,p.z,axis.radii.at(k)}));
        }
        return result;
    };
    const auto record = [&](const auto& item) {
        const auto& node = g.nodes.at(item.node);
        return Json{{"node",node.id}, {"kind",growth_names.at(std::to_underlying(node.kind))},
                    {"parent",item.parent == planting_site ? Json(nullptr) : Json(item.parent)},
                    {"parent_t",item.parent_t}, {"seed",item.seed}, {"length",item.length},
                    {"order",item.order}, {"rank",item.rank}};
    };
    auto axes = Json::array();
    const float size = std::max(r.height_meters,r.canopy_radius_meters);
    for (unsigned i = 0; i < skeleton.axes.size(); ++i) {
        const auto& a = skeleton.axes.at(i);
        const bool guide = g.nodes.at(a.node).guide;
        const auto collar = guide ? BranchCollar{} : shape_branch_collar(g,skeleton,strips,i,0,size);
        const auto& strip = strips[i];
        auto entry = record(a);
        entry["guide"] = guide;
        entry["azimuth"] = a.azimuth;
        entry["raw_points"] = points(a,a.segments+1U);
        entry["points"] = points(strip,strip.size);
        entry["t"] = std::span(strip.t).first(strip.size);
        entry["sides"] = strip.sides;
        entry["cone_tip"] = !guide && ends_in_cone(std::span(strip.points).first(strip.size),
                                                   std::span(strip.radii).first(strip.size));
        if (collar.strength > 0.F)
            entry["collar"] = {{"strength",collar.strength}, {"parent_radius",collar.radius},
                               {"parent_tangent",vec(collar.parent_tangent)}};
        axes.push_back(std::move(entry));
    }
    auto sprays = Json::array();
    for (const auto& s : skeleton.sprays) {
        const auto appearance = spray_appearance(r,s,g.nodes.at(s.node));
        auto entry = record(s);
        entry["raw_base"] = vec(s.base);
        entry["base"] = vec(s.base + attachment_shift(skeleton,strips,s.parent,s.parent_t));
        entry["direction"] = vec(s.direction);
        entry["width"] = s.width;
        entry["roll"] = appearance.roll;
        entry["dry"] = s.dry;
        entry["pruned"] = appearance.paint.pruned;
        sprays.push_back(std::move(entry));
    }
    Json doc{{"schema","nane.vegetation_skeleton"}, {"version",1}, {"units","m"}, {"up","Y"},
             {"slug",r.asset_slug}, {"seed",r.seed}, {"season",season_names.at(std::to_underlying(g.season))},
             {"archetype",to_token(r.archetype)}, {"foliage_mode",to_token(r.foliage_mode)}};
    doc["axes"] = std::move(axes);
    doc["sprays"] = std::move(sprays);
    return write_text_atomic(path,doc.dump(),error);
}

bool save_vegetation_recipe(const std::filesystem::path& path, const VegetationRecipe& recipe, std::string& error) {
    if (!path_to_generic_utf8(path.filename()).ends_with(".naneveg.json")) {
        error = "Use a .naneveg.json file for vegetation recipes.";
        return false;
    }
    if (!validate_plant_graph(recipe,error)) return false;
    return write_text_atomic(path, serialize_vegetation_recipe_json(recipe).dump(2),error);
}

bool open_vegetation_package(
    const std::filesystem::path& recipe_or_asset_path,
    VegetationRecipe& out_recipe,
    std::string& error) {
    error.clear();
    std::filesystem::path recipe_path = recipe_or_asset_path;
    const std::string filename = path_to_generic_utf8(recipe_or_asset_path.filename());
    if (filename.ends_with(".naneasset.json")) {
        std::string stem = filename.substr(0U, filename.size() - std::string_view(".naneasset.json").size());
        for (const std::string_view suffix : {"_lod1", "_lod2", "_lod3", "_lod4", "_lod5"}) {
            if (stem.ends_with(suffix)) {
                stem.resize(stem.size() - suffix.size());
                break;
            }
        }
        recipe_path = recipe_or_asset_path.parent_path() / (stem + ".naneveg.json");
    }

    std::ifstream in(recipe_path, std::ios::binary);
    if (!in) {
        error = "Unable to open vegetation recipe file: " + path_to_generic_utf8(recipe_path);
        return false;
    }
    Json parsed;
    try {
        in >> parsed;
    } catch (const Json::exception& ex) {
        error = std::string("Invalid JSON in vegetation recipe: ") + ex.what();
        return false;
    }
    return deserialize_vegetation_recipe_json(parsed, out_recipe, error);
}

bool list_project_vegetation_assets(
    const std::filesystem::path& asset_root,
    std::vector<ProjectVegetationEntry>& out_entries,
    std::string& error) {
    error.clear();
    out_entries.clear();
    std::error_code ec;
    if (asset_root.empty() || !std::filesystem::is_directory(asset_root, ec) || ec) {
        return true;
    }
    for (std::filesystem::recursive_directory_iterator it(
             asset_root, std::filesystem::directory_options::skip_permission_denied, ec),
         end;
         it != end && !ec;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const std::string fname = path_to_generic_utf8(it->path().filename());
        if (!fname.ends_with(".naneveg.json")) {
            continue;
        }
        VegetationRecipe rec{};
        std::string parse_err;
        if (!open_vegetation_package(it->path(), rec, parse_err)) {
            continue;
        }
        const std::filesystem::path rel = std::filesystem::relative(it->path(), asset_root, ec);
        if (ec) {
            ec.clear();
            continue;
        }
        const std::string rel_recipe = path_to_generic_utf8(rel);
        const std::string rel_lod0 = path_to_generic_utf8(rel.parent_path() / (rec.asset_slug + ".naneasset.json"));
        out_entries.push_back(ProjectVegetationEntry{
            .asset_slug = rec.asset_slug,
            .display_name = rec.display_name,
            .archetype = rec.archetype,
            .recipe_relative_path = rel_recipe,
            .lod0_relative_path = rel_lod0,
            .recipe_absolute_path = it->path(),
        });
    }
    std::sort(
        out_entries.begin(),
        out_entries.end(),
        [](const ProjectVegetationEntry& a, const ProjectVegetationEntry& b) {
            return a.recipe_relative_path < b.recipe_relative_path;
        });
    return true;
}

} // namespace nane
