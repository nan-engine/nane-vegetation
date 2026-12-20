#include "plant_canopy.hpp"
#include "plant_growth.hpp"

#include <glm/common.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace nane {

[[nodiscard]] AtlasTileUv tile_uv_bounds(
    const std::uint32_t tile_index,
    const std::uint32_t atlas_resolution,
    const bool is_palm) noexcept {
    const float inv_res = 1.0F / static_cast<float>(atlas_resolution);
    const std::uint32_t cols = is_palm ? 1U : 4U;
    const std::uint32_t rows = is_palm ? 8U : 4U;
    const std::uint32_t clamped = tile_index % (cols * rows);
    const std::uint32_t tx = clamped % cols;
    const std::uint32_t ty = clamped / cols;
    const std::uint32_t tile_w = atlas_resolution / cols;
    const std::uint32_t tile_h = atlas_resolution / rows;
    const std::uint32_t guard_x = std::max(4U, (is_palm ? tile_h : tile_w) / 16U);
    const std::uint32_t guard_y = std::max(4U, tile_h / 16U);

    const float px0 = static_cast<float>(tx * tile_w + guard_x) + 1.0F;
    const float px1 = static_cast<float>((tx + 1U) * tile_w - guard_x) - 1.0F;
    const float py0 = static_cast<float>(ty * tile_h + guard_y) + 1.0F;
    const float py1 = static_cast<float>((ty + 1U) * tile_h - guard_y) - 1.0F;

    return AtlasTileUv{
        .u0 = px0 * inv_res,
        .u1 = px1 * inv_res,
        .v_base = 1.0F - (py1 * inv_res),
        .v_tip = 1.0F - (py0 * inv_res),
    };
}

namespace {

// Find a supporting line over one strip. Its area is proportional to its
// height at t=1/2. For a fixed slope the most restrictive texel sets that
// height, and its side of the midpoint tells us which way to vary the slope.
SprigProfile::Width fit_edge(std::span<const SprigProfile::Width> silhouette,
                             unsigned side, unsigned row, unsigned rows) {
    constexpr float minimum = .08F;
    const auto height = unsigned(silhouette.size());
    const auto first = row*height/rows;
    const auto end = ((row+1)*height+rows-1)/rows;
    const auto scale = float(rows)/float(height);
    float lower = minimum-1.F, upper = 1.F-minimum;
    SprigProfile::Width best{1.F,1.F};
    for (unsigned step=0; step<12; ++step) {
        const float slope = .5F*(lower+upper);
        float middle = minimum + .5F*std::abs(slope);
        bool decrease = slope > 0;
        for (auto y=first; y<end; ++y) {
            // Cover the entire texel, including the part that crosses a joint.
            const auto edge = slope < 0 ? y+1 : y;
            const float t = std::clamp(float(edge)*scale-float(row),0.F,1.F);
            const float required = silhouette[y][side] + slope*(.5F-t);
            if (required > middle) {
                middle = required;
                decrease = t < .5F;
            }
        }
        if (middle + .5F*std::abs(slope) > 1.F) {
            decrease = slope > 0;
        } else if (2.F*middle < best[0]+best[1]) {
            best = {middle-.5F*slope,middle+.5F*slope};
        }
        if (decrease) upper = slope;
        else lower = slope;
    }
    return best;
}

} // namespace

void SprigProfile::measure(const IconRgbaImage& atlas, unsigned tile, float cutoff, unsigned max_rows) {
    strips.clear();
    if (!max_rows || max_rows >= max_axis_samples || tile >= 16 || atlas.width != atlas.height ||
        atlas.width < 256 || atlas.width > 2048 || atlas.pixels.size() != std::size_t(atlas.width)*atlas.width*4) return;
    const auto uv = tile_uv_bounds(tile,atlas.width,false);
    const float size = float(atlas.width);
    const auto x0 = unsigned(uv.u0*size), y1 = unsigned((1.F-uv.v_base)*size);
    const auto n = unsigned(uv.u1*size)-x0;
    const auto threshold = std::clamp(cutoff, .1F, .9F)*.3F*255.F;
    std::vector<Width> silhouette(n);
    for (unsigned y=0; y<n; ++y) {
        const auto start = (std::size_t(y1-1-y)*atlas.width+x0)*4+3;
        for (unsigned side=0; side<2; ++side) {
            for (unsigned x=0; x<n/2; ++x) {
                const auto col = side ? n-1-x : x;
                if (atlas.pixels[start+4*col] < threshold) continue;
                // A filtering margin keeps oblique views and mip transitions
                // clear of the new geometry edge.
                const float reach = std::min(1.F,1.015F+(2.F-2.F*float(x))/float(n));
                for (auto i=y ? y-1 : 0; i<std::min(n,y+2); ++i)
                    silhouette[i][side] = std::max(silhouette[i][side],reach);
                break;
            }
        }
    }
    strips.resize(max_rows+1);
    for (unsigned rows=1; rows<=max_rows; ++rows) {
        auto& widths = strips[rows];
        widths.resize(rows+1);
        for (unsigned j=0; j<rows; ++j) for (unsigned side=0; side<2; ++side) {
            const auto line = fit_edge(silhouette,side,j,rows);
            widths[j][side] = std::max(widths[j][side],line[0]);
            widths[j+1][side] = line[1];
        }
    }
}

void dilate_tile_alpha_bleed(
    std::vector<std::uint8_t>& tile_albedo,
    std::vector<std::uint8_t>& tile_normal,
    const std::uint32_t tile_w,
    const std::uint32_t tile_h,
    const std::uint8_t edge_alpha) {
    if (tile_w < 3 || tile_h < 3) return;
    // A texel in ring k reads only rings 0..k-1. A FIFO frontier therefore
    // gives exactly the same 8-neighbour average as five double-buffered
    // scans, without copying the entire atlas on every pass. Keep border
    // texels as possible sources but never write outside the interior.
    constexpr std::uint8_t passes = 5, empty = 254, border = 255;
    const auto count = std::size_t(tile_w)*tile_h;
    std::vector<std::uint8_t> ring(count);
    for (std::size_t i=0; i<count; ++i) ring[i] = tile_albedo[i*4+3] ? 0 : empty;
    const auto protect = [&](std::size_t p) { if (ring[p]) ring[p] = border; };
    for (unsigned x=0; x<tile_w; ++x) { protect(x); protect(count-tile_w+x); }
    for (std::size_t p=0; p<count; p+=tile_w) { protect(p); protect(p+tile_w-1); }

    std::vector<std::size_t> frontier;
    frontier.reserve(count/4);
    for (std::size_t p=tile_w+1; p<count-tile_w-1; ++p) {
        if (ring[p] != empty) continue;
        if (ring[p-1] && ring[p+1] && ring[p-tile_w-1] && ring[p-tile_w] && ring[p-tile_w+1] &&
            ring[p+tile_w-1] && ring[p+tile_w] && ring[p+tile_w+1]) continue;
        frontier.push_back(p);
        ring[p] = 1;
    }
    for (std::size_t i=0; i<frontier.size(); ++i) {
        const auto p = frontier[i];
        const auto level = ring[p];
        unsigned sr=0, sg=0, sb=0, nr=0, ng=0, nb=0, hits=0;
        for (auto q : {p-tile_w-1,p-tile_w,p-tile_w+1,p-1,p+1,p+tile_w-1,p+tile_w,p+tile_w+1}) {
            if (ring[q] < level) {
                sr += tile_albedo[q*4]; sg += tile_albedo[q*4+1]; sb += tile_albedo[q*4+2];
                nr += tile_normal[q*4]; ng += tile_normal[q*4+1]; nb += tile_normal[q*4+2];
                ++hits;
            } else if (ring[q] == empty && level < passes) {
                ring[q] = std::uint8_t(level+1);
                frontier.push_back(q);
            }
        }
        // Every enqueued texel has at least one neighbour in the previous ring.
        tile_albedo[p*4] = std::uint8_t(sr/hits);
        tile_albedo[p*4+1] = std::uint8_t(sg/hits);
        tile_albedo[p*4+2] = std::uint8_t(sb/hits);
        tile_albedo[p*4+3] = std::uint8_t(((passes-level)*edge_alpha)/(passes-1));
        tile_normal[p*4] = std::uint8_t(nr/hits);
        tile_normal[p*4+1] = std::uint8_t(ng/hits);
        tile_normal[p*4+2] = std::uint8_t(nb/hits);
    }
}

namespace {
struct Layer {
    std::vector<float> depth;
    std::vector<std::uint8_t> albedo, normal, orm;
    unsigned filled = 0;

    void clear(unsigned side) {
        const auto pixels = std::size_t(side)*side;
        filled = 0;
        depth.assign(pixels,-2.F);
        albedo.assign(pixels * 4,0);
        normal.resize(pixels * 4);
        orm.resize(pixels * 4);
        for (std::size_t i = 0; i < pixels * 4; i += 4) {
            normal[i] = normal[i+1] = 128;
            normal[i+2] = normal[i+3] = 255;
            orm[i] = 229; orm[i+1] = 197; orm[i+2] = 0; orm[i+3] = 255;
        }
    }
    void store(GeneratedVegetationAsset& out, unsigned tile, unsigned side, float bias) {
        // Tune only the filtered edge of the projection. At full resolution
        // opaque samples stay above cutoff and the halo always stays below it.
        const float threshold = out.recipe.alpha_cutoff * 255.F;
        const auto edge = static_cast<std::uint8_t>((threshold-1.F)*std::max(0.F,bias));
        dilate_tile_alpha_bleed(albedo,normal,side,side,edge);
        if (bias < 0) {
            const float factor = 1.F + bias * (1.F-out.recipe.alpha_cutoff)*.75F;
            for (std::size_t i = 3; i < albedo.size(); i += 4) if (float(albedo[i]) >= threshold) {
                const float value = std::max(std::ceil(threshold),float(albedo[i])*factor);
                albedo[i] = static_cast<std::uint8_t>(std::lround(value));
            }
        }
        const auto width = out.foliage_atlas.width;
        for (unsigned i = 0; i < side; ++i) {
            const auto offset = std::size_t{4}*((tile/4U*side + i)*width + tile%4U*side);
            const auto bytes = std::size_t{4}*side;
            const auto row = bytes*i;
            std::memcpy(out.foliage_atlas.pixels.data()+offset,albedo.data()+row,bytes);
            std::memcpy(out.foliage_normal.pixels.data()+offset,normal.data()+row,bytes);
            std::memcpy(out.foliage_orm.pixels.data()+offset,orm.data()+row,bytes);
        }
    }
    void sample_surface(std::array<float,25>& surface, unsigned side, float inset, float width, bool overhead) const {
        // A crown can narrow to a single shoot at the tip. Constant offsets
        // would put edge-on slices outside the silhouette when seen sideways.
        std::array<float,25> sum{}, weights{};
        for (unsigned y = 0; y < side; ++y) for (unsigned x = 0; x < side; ++x) {
            const auto z = depth[y*side+x];
            if (z < -1.F) continue;
            const auto grid = glm::clamp(glm::vec2(float(x)+.5F-inset,float(side-y)-.5F-inset) *
                                         (4.F / width),glm::vec2(0),glm::vec2(3.99999F));
            const auto uv = glm::fract(grid);
            for (unsigned i = 0; i < 4; ++i) {
                const auto k = unsigned(grid.x)+(i%2U) + (unsigned(grid.y)+i/2U)*5U;
                const float w = ((i & 1U) ? uv.x : 1-uv.x)*((i & 2U) ? uv.y : 1-uv.y);
                sum.at(k) += z*w; weights.at(k) += w;
            }
        }
        for (unsigned i = 0; i < 25; ++i) {
            if (!overhead) {
                surface[i] = std::max(.025F,.56F * sum[i]/std::max(weights[i],.01F));
                continue;
            }
            // Empty corner knots should continue the nearest sampled slope.
            // Snapping them to y=0 creates spikes on the edges of fir skirts.
            unsigned closest = i;
            if (weights[i] < .01F) {
                int best = 100;
                for (unsigned j = 0; j < 25; ++j) {
                    const int x = int(i%5)-int(j%5), y = int(i/5)-int(j/5);
                    if (weights[j] >= .01F && x*x+y*y < best) {
                        best = x*x+y*y;
                        closest = j;
                    }
                }
            }
            surface.at(i) = .92F * sum.at(closest)/std::max(weights.at(closest),.01F);
        }
    }
};

struct ProjectedPoint {
    glm::vec2 pixel, uv;
    glm::vec3 normal;
    float depth;
};

float area(glm::vec2 a, glm::vec2 b) { return a.x*b.y - a.y*b.x; }

std::uint8_t unorm(float value) {
    return static_cast<std::uint8_t>(std::lround(std::clamp(value,0.F,1.F) * 255.F));
}
} // namespace

// Split the LOD0 crown at its centre on X and Z. For Y take the actual
// upper and lower envelope of each column, even when both are below the
// centre. Keep the outermost opaque pigment and roughness in each layer.
// These six projections occupy unused atlas cells. No extra material, runtime
// billboard orientation, camera dependency or extra texture binding is needed.
bool project_canopy_slices(GeneratedVegetationAsset& out, Bounds bounds, CanopyDepth& surface) {
    const auto& model = out.lod_models.front();
    if (!out.recipe.graph || model.submeshes.empty()) return false;
    const auto& sub = model.submeshes.back();
    // Tufts lose their petioles before the far LODs. Bake them into the
    // foliage instead of leaving disconnected fronds floating in the air.
    const auto start = out.recipe.archetype == VegetationArchetype::grass_tuft ? 0ULL : sub.first_index;
    const auto indices = std::span{model.indices}.subspan(start,sub.first_index+sub.index_count-start);
    const auto res = out.foliage_atlas.width;
    const auto side = res / 4U;
    const auto cutoff = unorm(out.recipe.alpha_cutoff);
    if (std::min({bounds.extent.x,bounds.extent.y,bounds.extent.z}) < .001F) return false;
    const auto inset_texels = side/16U + 1U;
    const float inset = float(inset_texels);
    const float width = float(side) - 2.F*inset;
    std::array<Layer,2> layers;
    // A pathological recipe can stack thousands of full-coverage planes.
    // Fall back to its regular progressive LODs before unbounded raster work.
    std::uint64_t remaining = 56'000'000;
    for (int d = 0; d < 3; ++d) {
        const int u = (d+1)%3, v = (d+2)%3;
        for (auto& layer : layers) layer.clear(side);
        const auto project = [&](const CookedModelVertex& vertex) {
            const auto& p = vertex.position;
            auto q = (glm::vec3(p[0],p[1],p[2]) - bounds.center) / bounds.extent;
            return ProjectedPoint{
                glm::vec2(inset) + width * .5F * glm::vec2(1.F+q[u],1.F-q[v]),
                {vertex.texcoord[0],1.F - vertex.texcoord[1]},
                {vertex.normal[u],vertex.normal[v],vertex.normal[d]},q[d]
            };
        };
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            const bool stem = start+i < sub.first_index;
            const auto& albedo = stem ? out.bark_albedo : out.foliage_atlas;
            const auto& orm = stem ? out.bark_orm : out.foliage_orm;
            const auto a = project(model.vertices[indices[i]]);
            const auto b = project(model.vertices[indices[i+1]]);
            const auto c = project(model.vertices[indices[i+2]]);
            const auto ab = b.pixel-a.pixel, ac = c.pixel-a.pixel;
            const auto det = area(ab,ac);
            if (std::abs(det) < 1e-6F) continue;
            const auto lo = glm::ivec2(glm::max(glm::min(a.pixel,glm::min(b.pixel,c.pixel)),glm::vec2(0)));
            const auto hi = glm::ivec2(glm::min(glm::max(a.pixel,glm::max(b.pixel,c.pixel)),glm::vec2(float(side-1U))));
            const auto cost = std::uint64_t(hi.x-lo.x+1) * std::uint64_t(hi.y-lo.y+1);
            if (cost > remaining) return false;
            remaining -= cost;
            for (int y = lo.y; y <= hi.y; ++y) for (int x = lo.x; x <= hi.x; ++x) {
                const auto point = glm::vec2(float(x)+.5F,float(y)+.5F) - a.pixel;
                const float wb = area(point,ac)/det, wc = area(ab,point)/det, wa = 1.F - wb - wc;
                if (std::min({wa,wb,wc}) < 0.F) continue;
                const auto depth = std::clamp(wa*a.depth + wb*b.depth + wc*c.depth,-1.F,1.F);
                const auto pixel = unsigned(y)*side + unsigned(x);
                const bool front = (d == 1 || depth > 0) && depth > layers[1].depth[pixel];
                const bool back = (d == 1 || depth <= 0) && -depth > layers[0].depth[pixel];
                if (!front && !back) continue;
                const auto st = wa*a.uv + wb*b.uv + wc*c.uv;
                const auto uv = glm::clamp(stem ? glm::fract(st) : st, glm::vec2(0),glm::vec2(.99999F));
                const auto src = (unsigned(uv.y*float(albedo.height))*albedo.width + unsigned(uv.x*float(albedo.width))) * 4U;
                if (!stem && albedo.pixels[src+3] < cutoff) continue;
                const auto shade = [&](Layer& layer, float distance) {
                    if (layer.depth[pixel] < -1.F) ++layer.filled;
                    layer.depth[pixel] = distance;
                    const auto target = pixel*4U;
                    std::memcpy(layer.albedo.data()+target,albedo.pixels.data()+src,4);
                    std::memcpy(layer.orm.data()+target,orm.pixels.data()+src,4);
                    if (stem) layer.albedo[target+3] = 255;
                    // The proxy has fewer overlapping shadow casters and more
                    // exposed texels than the full crown.
                    layer.orm[target] = static_cast<std::uint8_t>(float(layer.orm[target]) * .82F);
                    for (unsigned j = 0; j < 3; ++j)
                        layer.albedo[target+j] = static_cast<std::uint8_t>(float(layer.albedo[target+j]) * .90F);
                    const glm::vec3 n = wa*a.normal + wb*b.normal + wc*c.normal;
                    const float sign = n.z < 0 ? -1.F : 1.F;
                    const auto tangent = glm::normalize(glm::vec3(n.x*sign*.65F,n.y*sign*.65F,.60F+.40F*std::abs(n.z)));
                    layer.normal[target] = unorm(tangent.x*.5F+.5F);
                    layer.normal[target+1] = unorm(tangent.y*.5F+.5F);
                    layer.normal[target+2] = unorm(tangent.z*.5F+.5F);
                };
                if (front) shade(layers[1], depth);
                if (back) shade(layers[0], -depth);
            }
        }
        for (unsigned part = 0; part < 2; ++part) {
            if (layers[part].filled < 8U) return false;
            layers[part].sample_surface(surface.surface[unsigned(d)*2+part],side,inset,width,d==1);
            layers[part].store(out, canopy_source_tiles + unsigned(d)*2 + part, side,
                               out.recipe.graph->edge_coverage);
        }
    }
    return true;
}

void append_canopy_slices(std::vector<CookedModelVertex>& vertices, std::vector<std::uint32_t>& indices,
                          const Bounds& bounds, unsigned resolution, unsigned lod, const CanopyDepth& depth) {
    // The near set and the coarser far set share sampling coordinates.
    // Each pair has parallax at grazing angles and stays inside the LOD0 hull.
    for (unsigned i = 0; i < 6; ++i) {
        const int d = int(i / 2), u = (d+1)%3, v = (d+2)%3;
        const auto divisions = [&](int axis) {
            if (depth.compact) return lod == 2 || (lod == 3 && d != 1) || (lod == 4 && axis == 1) ? 2U : 1U;
            return lod == 2 || (lod <= 4 && axis == 1) || (lod == 3 && d == 1) ? 4U : 2U;
        };
        const unsigned cols = divisions(u), rows = divisions(v);
        const float sign = i % 2 == 0 ? -1.F : 1.F;
        const auto uv = tile_uv_bounds(canopy_source_tiles+i,resolution,false);
        const auto base = unsigned(vertices.size());
        for (unsigned y = 0; y <= rows; ++y) for (unsigned x = 0; x <= cols; ++x) {
            const float s = float(x)/float(cols), t = float(y)/float(rows);
            glm::vec3 q{};
            const float scale = d == 1 ? (depth.compact ? .91F : .87F) : 1.F;
            q[u] = scale * (2*s - 1); q[v] = scale * (2*t - 1);
            // The corners of a single quad normally sample empty texels.
            // Use the inner knots for its slope, keeping depth on both sides.
            const auto knot = [](unsigned k,unsigned count) { return count == 1 ? 1U + 2U*k : k*4/count; };
            const float offset = depth.surface[i][knot(y,rows)*5 + knot(x,cols)];
            q[d] = sign * offset;
            const auto p = bounds.center + q * bounds.extent;
            glm::vec3 normal = q * .72F;
            normal[d] = sign;
            normal = glm::normalize(normal);
            glm::vec3 tangent{};
            tangent[u] = 1;
            tangent = glm::normalize(tangent - normal * normal[u]);
            CookedModelVertex vertex{};
            vertex.position = {p.x,p.y,p.z};
            vertex.normal = {normal.x,normal.y,normal.z};
            vertex.tangent = {tangent.x,tangent.y,tangent.z,sign};
            vertex.texcoord = {glm::mix(uv.u0,uv.u1,s),glm::mix(uv.v_base,uv.v_tip,t)};
            vertices.push_back(vertex);
        }
        for (unsigned y = 0; y < rows; ++y) for (unsigned x = 0; x < cols; ++x) {
            const auto a = base + y*(cols+1)+x, b = a+1, c = a+cols+1, e = c+1;
            if (sign > 0) indices.insert(indices.end(),{a,b,e,a,e,c});
            else indices.insert(indices.end(),{a,e,b,a,c,e});
        }
    }
}

} // namespace nane
