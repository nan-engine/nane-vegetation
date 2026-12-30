#include "plant_growth.hpp"

#include "gpu_grass.hpp"
#include "vegetation_generator.hpp"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <numeric>

namespace nane {
namespace {
using Kind = GrowthKind;
constexpr float tau = glm::two_pi<float>();
constexpr glm::vec3 up{0, 1, 0};

float unit(unsigned seed, unsigned channel) {
    return gpu_grass_hash_unit(seed + channel * 0x9e3779b9U);
}
float noise(unsigned seed, unsigned channel) { return 2.F * unit(seed, channel) - 1.F; }
glm::vec3 heading(float radians) { return {std::cos(radians), 0, std::sin(radians)}; }
glm::vec3 direction_or(glm::vec3 v, glm::vec3 fallback) {
    const auto len2 = glm::dot(v,v);
    return len2 > 1e-10F ? v / std::sqrt(len2) : fallback;
}

float envelope(const std::array<float,3>& p, float u) {
    return u < .5F ? glm::mix(p[0], p[1], u * 2.F) : glm::mix(p[1], p[2], u * 2.F - 1.F);
}

constexpr unsigned max_fillet_rings = 4;
constexpr float min_joint_width = .0051F;

struct Socket {
    glm::vec3 center, tangent;
    float radius, azimuth, length, order;
    unsigned seed;
};

Socket attach(const VegetationRecipe& r, PlantSite site, const PlantSkeleton& skeleton,
              std::uint32_t parent, float t) {
    if (parent == planting_site)
        return {site.point, up, r.trunk_radius_meters, unit(site.seed, 3) * tau, r.height_meters, .5F, site.seed};
    const auto& a = skeleton.axes.at(parent);
    const float k = t * float(a.segments);
    const auto i = std::min(unsigned(k), a.segments - 1U);
    const float f = k - float(i);
    return {glm::mix(a.points[i], a.points[i+1], f), direction_or(a.points[i+1] - a.points[i],up),
            glm::mix(a.radii[i], a.radii[i+1], f),
            a.azimuth, a.length, a.order, a.seed};
}

struct Bud {
    std::uint32_t node, parent, seed;
    glm::vec3 base, radial, direction;
    float length, azimuth, t, order, radius, rank;
    bool dry;
};

Bud make_bud(const VegetationRecipe& r, const GrowthNode& n, unsigned node, unsigned parent,
             const Socket& socket, unsigned seed, unsigned i, unsigned j, unsigned count,
             float t, float order, unsigned siblings) {
    const bool stem = n.kind == Kind::stem;
    const bool axis = is_growth_axis(n.kind);
    const float sign = (i & 1U) ? 1.F : -1.F;
    float yaw = socket.azimuth + glm::radians(n.yaw);
    switch (n.layout) {
    case Phyllotaxis::spiral:
        yaw += float(i) * 2.39996323F;
        break;
    case Phyllotaxis::whorls:
        yaw += float(i) * 2.39996323F + tau * float(j) / float(siblings);
        break;
    case Phyllotaxis::alternate:
        yaw += sign * glm::radians(n.sweep) * (.51F - .24F * order);
        break;
    case Phyllotaxis::fan:
        yaw += glm::radians(n.sweep) * (order - .5F);
        break;
    case Phyllotaxis::radial:
        yaw += tau * float(i) / float(count);
        break;
    }
    yaw += noise(seed, 3) * n.jitter * (n.layout == Phyllotaxis::whorls ? .51F : .81F);
    const glm::vec3 radial = heading(yaw);
    // Only the main spiral inherits the dry skirt. Secondary groups can
    // produce a separate set of upright, newly emerging spears.
    const float skirt = n.kind == Kind::fronds && n.source == CountSource::fronds ? r.dry_skirt_ratio : 0.F;
    const bool dry = order < skirt;
    const float age = dry ? order : (order - skirt) / (1.F - skirt);
    const float pitch = glm::radians(glm::clamp((dry ? -25.F : glm::mix(n.pitch, n.tip_pitch, age)) +
                                    noise(seed, 7) * n.jitter * 28.F, -89.99F, 89.99F));
    auto dir = radial * std::cos(pitch) + up * std::sin(pitch);
    float scale = 1.F;
    switch (n.basis) {
    case LengthBasis::metres: break;
    case LengthBasis::height: scale = r.height_meters; break;
    case LengthBasis::canopy: scale = r.canopy_radius_meters; break;
    case LengthBasis::parent: scale = socket.length; break;
    }
    const auto& graph = *r.graph;
    if (n.kind == Kind::roots && r.buttress_reach_meters > 0.F && n.basis == LengthBasis::canopy)
        scale = r.buttress_reach_meters / .37F;
    if (n.kind == Kind::branches) {
        scale *= 1.F + noise(seed, 22) * .30F * r.fork_asymmetry;
        dir.x *= r.branch_spread / .8F;
        dir.z *= r.branch_spread / .8F;
        dir = glm::normalize(dir);
    }
    if (parent != planting_site && n.alignment > 0.F)
        dir = direction_or(glm::mix(dir, socket.tangent, n.alignment), dir);
    if (!axis) {
        if (n.kind != Kind::fruit) {
            scale *= r.cluster_scale;
            if (graph.season == Season::spring && n.winter_keep < .5F) scale *= .88F;
        }
        if (n.kind == Kind::needles && parent != planting_site && n.basis == LengthBasis::canopy)
            scale *= glm::clamp(.29F + socket.length / r.canopy_radius_meters, .26F, 1.F);
        if (dry) scale *= .67F;
    }
    const float length = std::clamp(scale * n.length * envelope(n.profile, order) *
                                    (1.F + noise(seed, 4) * n.variation * .94F), .004F, 64.F);
    const float distance = n.offset * r.canopy_radius_meters * std::sqrt(unit(seed, 30));
    const float radius = std::clamp((stem ? r.trunk_radius_meters : socket.radius) * n.width * envelope(n.width_profile,order) *
        (1.F + noise(seed, 9) * n.variation * .5F), .0022F, std::max(.0022F, std::min(length * .30F, 3.F)));
    return {node, parent, seed, socket.center + radial * distance, radial, dir, length, yaw, t, order,
            radius, unit(seed, 13), dry};
}

PlantAxis grow_axis(const VegetationRecipe& r, const GrowthNode& n, const Bud& b) {
    const bool stem = n.kind == Kind::stem;
    const bool root = n.kind == Kind::roots;
    PlantAxis a;
    a.node = b.node; a.seed = b.seed; a.parent = b.parent; a.parent_t = b.t;
    a.order = b.order; a.length = b.length; a.azimuth = b.azimuth; a.rank = b.rank;
    a.segments = n.segments;
    const auto normal = direction_or(glm::cross(glm::cross(b.radial, up), b.direction), up);
    const auto lateral = direction_or(glm::cross(b.direction,normal), glm::cross(b.radial,up));
    const auto phase = unit(b.seed, 10) * tau;
    const float lean = stem ? r.trunk_lean * (r.archetype == VegetationArchetype::palm_tree ? .39F : .14F) : 0;
    const float curve = stem ? r.trunk_curve * .085F : 0;
    const float gravity = n.gravity + (n.kind == Kind::branches ? (r.branch_droop - .22F) * .29F : 0.F);
    const glm::vec3 bias(n.tropism[0], n.tropism[1], n.tropism[2]);
    if (!root && b.direction.y < -.5F && b.base.y > .01F)
        a.length = std::min(a.length, (b.base.y - .008F) / std::max(.5F,gravity - b.direction.y - bias.y));
    for (unsigned k = 0; k <= a.segments; ++k) {
        const float t = float(k) / float(a.segments);
        const float s = 4.F * t * (1.F-t);
        const float wobble = n.noise * std::sin(t * 4.9F) * (1.F - .32F * t);
        const float ripple = n.noise * s * (stem ? .18F : .38F);
        const auto cubic = [t,s](const std::array<float,2>& handles) {
            return .75F * s * glm::mix(handles[0], handles[1], t);
        };
        const float side = (std::sin(t * 7.4F + phase) * wobble + ripple * noise(b.seed, 90 + k)) +
                           n.twist * .1F * t * t + std::sin(t * 5.F) * curve + cubic(n.curve_side);
        const float arch = s * n.bend + wobble * std::cos(phase + t * 5.F) +
                           ripple * noise(b.seed, 153 + k) + cubic(n.curve_lift);
        auto p = b.base + a.length * (b.direction * t + lateral * side + normal * arch +
                                      b.radial * (lean * t) + (bias - up * gravity) * (t * t));
        if (root) {
            // A surface root drops steeply from the collar, follows the soil
            // and buries its tip. Projecting a straight branch here leaves a
            // triangular gap under the root, particularly on tall conifers.
            const float shoulder = (1.F-t)*(1.F-t)*(1.F-t);
            const float depth = .31F*b.radius + .16F*std::max(0.F,-b.direction.y)*a.length;
            const float rise = (.08F + .21F*noise(b.seed,77))*b.radius + a.length*n.bend;
            p.y = b.base.y * shoulder - t*depth + s*rise + a.length*cubic(n.curve_lift);
        } else if (k && p.y < .005F && b.base.y >= 0.F) {
            p.y = .005F;
        }
        a.points[k] = p;
        const float flare = stem ? r.trunk_flare * std::pow(1.F - t, 12.F) : .19F * std::pow(1.F-t, 8.F);
        const float taper = n.taper + (1.F - n.taper) * std::pow(1.F - t, stem ? .83F : 1.08F);
        a.radii[k] = std::max(.002F, b.radius * (taper + flare) * (1.F + noise(b.seed, 51 + k) * n.noise * .56F));
    }
    return a;
}
} // namespace

bool grow_plant(const VegetationRecipe& r, std::span<const PlantSite> sites, PlantSkeleton& out, std::string& error) {
    if (!r.graph || !validate_plant_graph(r,error)) return false;
    const auto& g = *r.graph;
    out = {};
    std::array<unsigned, max_growth_nodes> order{};
    std::iota(order.begin(), order.end(), 0U);
    auto sorted = std::span(order).first(g.nodes.size());
    std::ranges::sort(sorted, [&](unsigned a, unsigned b) { return g.nodes[a].id < g.nodes[b].id; });
    std::size_t candidates = 0, vertices = 0;
    const auto grow = [&](auto&& self, PlantSite site, unsigned input, unsigned parent) -> bool {
        for (const auto node : sorted) {
            const auto& n = g.nodes.at(node);
            if (n.input != input || !growth_active(n,r)) continue;
            const bool axis = is_growth_axis(n.kind);
            if (!axis && r.foliage_mode == VegetationFoliageMode::bare &&
                r.archetype != VegetationArchetype::grass_tuft) continue;
            const auto parent_site = attach(r, site, out, parent, .5F);
            const auto stream = gpu_grass_hash_u32(parent_site.seed ^ (0x7feb352dU * n.id) ^ gpu_grass_hash_u32(n.seed));
            float probability = n.probability;
            if (!axis) {
                if (r.foliage_mode != VegetationFoliageMode::full) probability *= .52F;
                if (g.season == Season::winter) probability *= n.winter_keep;
                if (g.season == Season::autumn) probability *= glm::mix(.96F,1.F,n.winter_keep);
                probability *= std::min(1.F, r.foliage_density);
            }
            const auto count = unsigned(std::ceil(float(growth_count(n, r)) *
                (axis ? 1.F : std::max(r.foliage_density, 1.F))));
            const auto siblings = n.layout == Phyllotaxis::whorls ? n.per_whorl : 1U;
            for (unsigned i = 0; i < count; ++i) for (unsigned j = 0; j < siblings; ++j) {
                // Bound work even on muted outputs and low-probability graphs.
                if (++candidates > 250000) { error = "Growth graph exceeds 250,000 buds. Reduce branching."; return false; }
                const auto seed = gpu_grass_hash_u32(stream ^ (i * 37U + j));
                if (unit(seed, 1) >= probability) continue;
                const float uniform = (float(i) + .5F + noise(seed, 2) * .47F * n.jitter) / float(count);
                const float tier = n.attachment_bias == 0.F ? uniform : std::pow(uniform, std::exp2(-2.F*n.attachment_bias));
                const float f = count > 1 ? tier : parent_site.order;
                const float t = glm::mix(n.start, n.end, tier);
                const auto bud = make_bud(r, n, node, parent, attach(r, site, out, parent, t),
                                          seed, i, j, count, t, f, siblings);
                if (axis) {
                    const auto rings = n.segments+1U;
                    // Reserve the same absolute bound as the near LOD. Narrow
                    // shoots never allocate the extra bends or collar ring.
                    const float size = std::max(r.height_meters,r.canopy_radius_meters);
                    const auto grown = grow_axis(r, n, bud);
                    const unsigned extra = grown.radii[0] >= size*min_joint_width ?
                        (n.rounding > 0.F ? max_fillet_rings : 0U) + unsigned(n.collar > 0.F) : 0U;
                    vertices += n.guide ? 0U : std::min(rings+extra,unsigned(max_axis_samples)) * (n.sides + 1U) + 1U;
                    if (out.axes.size() >= max_growth_axes || vertices > 450000) {
                        error = "Growth graph exceeds its branch or vertex budget at " + n.label + ". Reduce counts or sides.";
                        return false;
                    }
                    const auto index = static_cast<unsigned>(out.axes.size());
                    out.axes.push_back(grown);
                    if (!self(self, site, n.id, index)) return false;
                } else {
                    if (n.kind == Kind::fronds) vertices += 380U;
                    else if (n.kind == Kind::fruit) vertices += (n.segments-1U)*(n.sides+1U)+2U;
                    else if (n.foliage_style == cattail_style) vertices += (n.segments+4U)*(n.sides+1U)+1U;
                    else vertices += 3U*(n.segments+1U);
                    if (out.sprays.size() >= max_growth_leaves || vertices > 450000) {
                        error = "Growth graph exceeds its leaf or vertex budget at " + n.label + ". Reduce density.";
                        return false;
                    }
                    out.sprays.push_back({node, seed, parent, bud.base, bud.direction, bud.length,
                        bud.length * n.width * envelope(n.width_profile,f) * (1.F + noise(seed, 17) * n.variation * .52F),
                        bud.rank, f, t, bud.dry});
                }
            }
        }
        return true;
    };
    for (const auto& site : sites)
        if (!grow(grow, site, 0U, planting_site)) return false;
    return true;
}

glm::vec3 AxisStrip::sample(float at) const noexcept {
    for (unsigned i = 1; i < size; ++i) {
        if (t[i] >= at) return glm::mix(points[i-1], points[i], (at-t[i-1]) / (t[i]-t[i-1]));
    }
    return size ? points[size - 1] : glm::vec3(0);
}

std::vector<unsigned> rank_bare_branches(const PlantGraph& graph, const PlantSkeleton& skeleton) {
    // Retain a spatially spread set of outer twigs, including the entire
    // path to each trunk. Diameter alone deletes the silhouette of bare trees.
    const auto& axes = skeleton.axes;
    const bool only_roots = std::ranges::none_of(axes,[&](const PlantAxis& a) {
        const auto& node = graph.nodes[a.node];
        return !node.guide && node.kind != Kind::roots;
    });
    std::vector<unsigned> last(axes.size());
    std::vector<float> distance(axes.size(),1.e12F);
    auto pivot = axes.front().points[0];
    for (unsigned k = 0; k < 119; ++k) {
        float best = 0;
        unsigned next = planting_site;
        for (unsigned i = 0; i < axes.size(); ++i) {
            const auto& a = axes[i];
            if (last[i] || graph.nodes[a.node].guide ||
                (!only_roots && graph.nodes[a.node].kind == Kind::roots)) continue;
            const auto delta = a.points[a.segments] - pivot;
            distance[i] = std::min(distance[i],glm::dot(delta,delta));
            if (distance[i] > best) { best = distance[i]; next = i; }
        }
        if (next == planting_site) break;
        pivot = axes[next].points[axes[next].segments];
        for (auto id = next; id != planting_site && !last[id]; id = axes[id].parent)
            last[id] = k < 19 ? 5U : k < 29 ? 4U : k < 44 ? 3U : k < 73 ? 2U : 1U;
    }
    return last;
}

void support_forks(const PlantGraph& graph, const PlantSkeleton& skeleton, std::span<AxisStrip> strips) {
    // A retained twig can be wider than its parent's tapered end, especially
    // after decimation. Propagate the required girth back towards the trunk.
    // Axes are stored parent first, so one reverse pass covers every fork.
    for (std::size_t i = strips.size(); i-- > 0;) {
        const auto& a = skeleton.axes[i];
        const auto& n = graph.nodes[a.node];
        if (!strips[i].size || a.parent == planting_site || n.kind != Kind::branches ||
            n.guide || n.offset > 0.F) continue;
        auto& parent = strips[a.parent];
        if (!parent.size) continue;
        const auto end = parent.t.begin() + parent.size;
        const auto upper = std::lower_bound(parent.t.begin()+1, end, a.parent_t);
        const auto k = std::min(unsigned(upper-parent.t.begin()), parent.size-1);
        const auto girth = std::min(strips[i].radii[0] * 1.16F, parent.radii[0] * 1.36F);
        const float t = (a.parent_t-parent.t[k-1]) / (parent.t[k]-parent.t[k-1]);
        // Across the last span a cone tapers to zero. Past its midpoint
        // keep a terminal ring when the daughter still needs a collar.
        const float high = k+1 == parent.size && parent.radii[k] <= parent.radii[0]*.31F ?
                           0.F : parent.radii[k];
        if (glm::mix(parent.radii[k-1],high,t) >= girth) continue;
        parent.radii[k] = std::max(parent.radii[k], girth * (.68F + .32F*t));
        for (unsigned j=k; j > 0 && parent.radii[j-1] < girth; --j) parent.radii[j-1] = girth;
    }
}

float preserve_branch_coverage(const PlantGraph& graph, const PlantSkeleton& skeleton,
                               std::span<AxisStrip> strips, float size, float reference) {
    // The mean projected width of a regular polygon is its perimeter / pi.
    // Integrate that width along each strip. This captures both the loss of
    // fine twigs and the change in cross section as the rings lose sides.
    const auto gain = [&](std::size_t i) {
        const auto& node = graph.nodes[skeleton.axes[i].node];
        const auto& s = strips[i];
        if (node.guide || node.kind == Kind::roots || !s.size) return 0.F;
        // Redistribute missing area mainly to thin, long shoots. Enlarging
        // the whole trunk to compensate for missing twigs changes its shape.
        const float relative = s.radii[0]/(.012F*size);
        const float aspect = skeleton.axes[i].length/std::max(.002F,s.radii[0]);
        return std::min(1.F,aspect*.094F)/(1.F+relative*relative);
    };
    float area = 0.F, adjustable = 0.F;
    for (std::size_t i = 0; i < strips.size(); ++i) {
        const auto& s = strips[i];
        const float weight = gain(i);
        if (weight <= 0.F) continue;
        const float angle = glm::pi<float>() / float(s.sides);
        const auto end = s.size-1;
        float integral = 0.F;
        for (unsigned k = 1; k <= end; ++k) {
            const float length = glm::distance(s.points[k],s.points[k-1]);
            const bool tip = k == end && s.radii[k] <= .31F*s.radii[0] && s.radii[k] < .22F*length;
            integral += length * (s.radii[k-1] + (tip ? 0.F : s.radii[k]));
        }
        integral *= std::sin(angle)/angle;
        area += integral;
        adjustable += integral * weight;
    }
    if (reference <= 0.F) return area;
    const float scale = std::clamp((reference-area)/std::max(.00001F,adjustable),0.F,2.1F);
    for (std::size_t i = 0; i < strips.size(); ++i) {
        auto& s = strips[i];
        const float factor = 1.F + scale*gain(i);
        for (auto& radius : std::span{s.radii}.first(s.size)) radius *= factor;
    }
    return reference;
}

namespace {
// Round the largest turns with a short quadratic arc. Store the original
// parameter along the arc as well, so every child still samples the same fork.
void round_bends(AxisStrip& strip, float size, const GrowthNode& node, unsigned lod) {
    if (node.rounding <= 0.F || strip.size < 3 || lod > 1) return;
    // Inserting a ring can overwrite a later control point in the source strip.
    const auto raw = strip;
    struct Bend {
        float before{}, after{}, length{}, turn{};
        bool split{};
    };
    std::array<Bend,max_axis_samples> bends{};
    for (std::size_t i = 1; i+1 < raw.size; ++i) {
        const auto a = raw.points.at(i-1)-raw.points.at(i), b = raw.points.at(i+1)-raw.points.at(i);
        const float before = glm::length(a), after = glm::length(b);
        const float radius = raw.radii.at(i);
        const float turn = 1.F + std::clamp(glm::dot(a,b)/std::max(.000001F,before*after),-1.F,1.F);
        const float length = node.rounding*std::min({before*.49F,after*.49F,2.2F*radius});
        if (turn > .013F && turn < 1.7F && length > size*.0019F && radius > size*.003F)
            bends.at(i) = {before,after,length,turn};
    }
    // An existing ring at the exit from a parent can serve as the collar.
    // Moving it farther out may force another full ring. Spend the remaining
    // budget on the sharpest turns, with ties in growth order.
    const bool collar = node.input && node.collar > 0.F && node.offset == 0.F;
    const auto candidates = std::span(bends).first(raw.size);
    for (std::size_t k = 0; !lod && k < max_fillet_rings && raw.size+k+1 < max_axis_samples; ++k) {
        const auto best = collar && bends.at(1).turn > .052F ? candidates.begin()+1 :
            std::ranges::max_element(candidates,{},&Bend::turn);
        if (best->turn <= .052F) break;
        best->split = true;
        best->turn = 0.F;
    }
    unsigned written = 1;
    for (std::size_t i = 1; i+1 < raw.size; ++i) {
        const auto& bend = bends.at(i);
        const auto a = raw.points.at(i-1)-raw.points.at(i), b = raw.points.at(i+1)-raw.points.at(i);
        const auto sample = [&](float u) {
            const float l = bend.length > 0.F ? bend.length*(1.F-u)*(1.F-u)/bend.before : 0.F;
            const float r = bend.length > 0.F ? bend.length*u*u/bend.after : 0.F;
            strip.points.at(written) = raw.points.at(i) + a*l + b*r;
            strip.t.at(written) = raw.t.at(i)*(1.F-l-r)+raw.t.at(i-1)*l+raw.t.at(i+1)*r;
            strip.radii.at(written) = raw.radii.at(i)*(1.F-l-r)+raw.radii.at(i-1)*l+raw.radii.at(i+1)*r;
            ++written;
        };
        if (bend.split) {
            sample(.16F);
            sample(.84F);
        } else sample(.5F);
    }
    strip.points.at(written) = raw.points.at(raw.size-1);
    strip.t.at(written) = 1.F;
    strip.radii.at(written) = raw.radii.at(raw.size-1);
    strip.size = written+1;
}
} // namespace

BranchCollar shape_branch_collar(const PlantGraph& graph, const PlantSkeleton& skeleton,
    std::span<AxisStrip> strips, unsigned index, unsigned lod, float size) {
    const auto& a = skeleton.axes[index];
    const auto& node = graph.nodes[a.node];
    if (lod > 1 || node.collar <= 0.F || a.parent == planting_site || node.offset > 0.F ||
        a.radii[0] < size*min_joint_width || graph.nodes[skeleton.axes[a.parent].node].guide) return {};
    const auto& parent = strips[a.parent];
    auto& child = strips[index];
    if (parent.size < 2 || parent.size > max_axis_samples || child.size < 2) return {};
    unsigned k = 1;
    while (k < parent.size-1 && parent.t[k] < a.parent_t) ++k;
    const auto tangent = direction_or(parent.points.at(k)-parent.points.at(k-1),up);
    const float interval = parent.t.at(k)-parent.t.at(k-1);
    if (interval <= 0.F) return {};
    const float t = (a.parent_t-parent.t.at(k-1)) / interval;
    const float radius = glm::mix(parent.radii.at(k-1),parent.radii.at(k),t);
    const auto span = child.points[1]-child.points[0];
    const float run = glm::length(span-tangent*glm::dot(span,tangent));
    // A short first span already has a ring near the parent surface.
    // Split only long spans at the exit from the parent. This is a linear
    // split, so existing attachment positions remain valid.
    const float reach = radius + .32F*child.radii[0];
    if (lod == 0 && child.size < max_axis_samples && run > 1.42F*reach && reach > .001F) {
        const float u = reach/run;
        for (unsigned j = child.size; j > 1; --j) {
            child.points[j] = child.points[j-1];
            child.t[j] = child.t[j-1];
            child.radii[j] = child.radii[j-1];
        }
        child.points[1] = child.points[0]+u*span;
        child.t[1] = child.t[2]*u;
        child.radii[1] = glm::mix(child.radii[0],child.radii[2],u);
        ++child.size;
    }
    return {tangent,radius,node.collar};
}

AxisStrip sample_plant_axis(const VegetationRecipe& recipe, const PlantAxis& a,
                            unsigned lod, bool leafless, glm::vec3 translation, bool preserve) {
    const auto& g = *recipe.graph;
    const auto& n = g.nodes.at(a.node);
    AxisStrip strip;
    const bool stem = n.kind == Kind::stem;
    const bool root = n.kind == Kind::roots;
    const float detail = g.detail;
    const float size = std::max(recipe.height_meters, recipe.canopy_radius_meters);
    constexpr std::array thresholds{0.F,.0027F,.0065F,.014F,.025F,.048F};
    constexpr std::array sides{1.F,.76F,.52F,.38F,.28F,.21F};
    constexpr std::array errors{.00062F,.0026F,.006F,.015F,.037F,.079F};
    // Keep the large forks on a bare tree. Crown interiors have a shorter
    // visibility range. Ranking uses the same stable key at every level.
    const float weight = (a.radii[0] + a.length * .012F) * (1.36F - .68F * a.rank);
    const bool tuft = recipe.archetype == VegetationArchetype::grass_tuft;
    const float retention = leafless ? 1.08F : tuft ? .35F : recipe.archetype == VegetationArchetype::bush ? .48F : 1.F;
    if (!preserve && (!stem || n.input || growth_count(n, recipe) > 1) &&
        weight < thresholds.at(lod) * size / (detail * retention)) return strip;
    if (root && lod >= 3U && !preserve) return strip;
    strip.sides = std::clamp(unsigned(std::lround(float(n.sides) * sides.at(lod) * std::min(1.F,detail))), 3U, n.sides);
    const bool scaffold = stem || a.radii[0] >= size*.009F;
    // A bend in the trunk moves all its descendants. Bound the error on
    // these shared paths even when individual twigs reduce to a cone.
    const float error = leafless && scaffold ? std::min(.010F,errors.at(lod)*.68F) :
                        leafless ? errors.at(lod)*1.55F : errors.at(lod);
    const float tolerance = (lod ? error : errors.front()) * size / detail *
                            (a.radii[0] < size * .0024F ? 2.7F : 1.F);
    const float min_radius = leafless ? size * (.00131F + .00017F * float(lod*lod)) :
        recipe.archetype == VegetationArchetype::conifer_tree ? size*.00064F : .002F;
    const auto emit = [&](unsigned k) {
        strip.t[strip.size] = float(k) / float(a.segments);
        strip.points[strip.size] = a.points[k] + translation;
        // Keep small bare twigs readable without thickening the tip enough
        // to force another full ring and cap instead of a cone.
        const float floor = min_radius * (1.F - .76F * strip.t[strip.size]);
        strip.radii[strip.size] = std::max(a.radii[k], floor);
        ++strip.size;
    };
    // Split at the greatest centreline or radius deviation. Straight, slender
    // twigs need few rings, while a bent trunk retains its flared root collar.
    const auto simplify = [&](auto&& self, unsigned lo, unsigned hi) -> void {
        float maximum = tolerance * tolerance;
        unsigned mid = lo;
        for (unsigned k = lo+1; k < hi; ++k) {
            const float t = float(k-lo) / float(hi-lo);
            const auto delta = a.points[k] - glm::mix(a.points[lo], a.points[hi], t);
            const float dr = a.radii[k] - glm::mix(a.radii[lo], a.radii[hi], t);
            const float score = glm::dot(delta,delta) + dr * dr;
            if (score > maximum) { maximum = score; mid = k; }
        }
        if (mid != lo) {
            self(self, lo, mid);
            self(self, mid, hi);
        } else emit(hi);
    };
    emit(0);
    simplify(simplify, 0, a.segments);
    // Narrow branches do not need the same radial budget as the trunk.
    // Spend the spared faces on the bend of the branch instead.
    if (!lod && !root && !stem && !tuft && !leafless && detail <= 1.F) {
        const float radius = a.radii.front()/size;
        if (radius < .0016F) strip.sides = 3U;
        else if (radius < .0042F) strip.sides = std::min(strip.sides,4U);
    }
    if (a.radii.front() >= size*min_joint_width && !n.guide) round_bends(strip,size,n,lod);
    return strip;
}
} // namespace nane
