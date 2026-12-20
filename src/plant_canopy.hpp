#pragma once

#include "vegetation_generator.hpp"

namespace nane {

struct AtlasTileUv {
    float u0 = 0.0F;
    float u1 = 1.0F;
    float v_base = 0.0F; // inUv.y corresponding to bottom edge of tile (t_along = 0)
    float v_tip = 1.0F;  // inUv.y corresponding to top edge of tile (t_along = 1)
};

[[nodiscard]] AtlasTileUv tile_uv_bounds(std::uint32_t tile_index,
    std::uint32_t atlas_resolution, bool is_palm) noexcept;

// Left and right distances from the rachis in units of the original half-width.
// The mesh and its UVs use the same distances, including at shared strip edges.
struct SprigProfile {
    using Width = std::array<float,2>;
    void measure(const IconRgbaImage& atlas, unsigned tile, float cutoff, unsigned max_rows);
    [[nodiscard]] std::span<const Width> strip(unsigned rows) const noexcept {
        if (rows >= strips.size()) return {};
        return strips[rows];
    }
private:
    std::vector<std::vector<Width>> strips;
};

void dilate_tile_alpha_bleed(std::vector<std::uint8_t>& tile_albedo, std::vector<std::uint8_t>& tile_normal,
                             std::uint32_t tile_w, std::uint32_t tile_h, std::uint8_t edge_alpha = 0);

inline constexpr unsigned canopy_source_tiles = 10;
struct CanopyDepth {
    std::array<std::array<float,25>,6> surface{};
    bool compact = false;
};
[[nodiscard]] bool project_canopy_slices(GeneratedVegetationAsset& asset, Bounds bounds, CanopyDepth& depth);
void append_canopy_slices(std::vector<CookedModelVertex>& vertices, std::vector<std::uint32_t>& indices,
                          const Bounds& bounds, unsigned resolution, unsigned lod, const CanopyDepth& depth);

} // namespace nane
