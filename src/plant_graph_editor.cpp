#include "plant_graph_editor.hpp"
#include <nane/ui_kit.hpp>

#include <glm/common.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace nane {
namespace {
using Json = nlohmann::json;
using Kind = GrowthKind;
constexpr std::array<const char*,growth_names.size()> titles{
    "Stem", "Branches", "Roots", "Leaf sprays", "Needles", "Fronds", "Ribbons", "Fruit & cones", "Patch", "Blades", "Mask"};
constexpr ImU32 selection_blue = IM_COL32(69,151,218,255);
constexpr ImU32 light = IM_COL32(232,241,242,255);
constexpr ImU32 muted = IM_COL32(78,78,78,255);
constexpr float node_w = 161.F, node_h = 55.F;

ImU32 accent(Kind kind) noexcept {
    if (is_growth_axis(kind)) return IM_COL32(218,118,48,255);
    if (kind == Kind::fruit) return IM_COL32(219,89,83,255);
    if (kind == Kind::patch || kind == Kind::mask) return IM_COL32(58,121,236,255);
    if (kind == Kind::needles || kind == Kind::fronds) return IM_COL32(44,151,120,255);
    return IM_COL32(107,180,59,255);
}

void draw_leaf_shape(const LeafOutline& outline) {
    const float w = std::max(32.F,ImGui::GetContentRegionAvail().x);
    constexpr float h = 124.F;
    const auto origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy({w,h});
    if (!ImGui::IsItemVisible()) return;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin,{origin.x+w,origin.y+h},IM_COL32(5,5,5,255),0);
    const float length = std::min(w*.8F,(h-12.F)/std::max(.48F,1.31F*outline.width_ratio));
    const auto point = [&](float t, float side) {
        const float y = outline.half_width(t,side)*side*outline.width_ratio*.5F;
        return ImVec2{origin.x+w*.5F+(t-.5F)*length,origin.y+h*.5F+y*length};
    };
    // Use the rasterizer's outline function directly during a drag. The
    // full atlas and plant may still be building on the preview worker.
    for (float side : {-1.F,1.F}) {
        ImVec2 prev = point(0,side);
        for (unsigned i=1; i<=160; ++i) {
            const auto tip = point(float(i)/160.F,side);
            draw->AddLine(prev,tip,selection_blue,1.5F);
            prev = tip;
        }
        for (unsigned i=0; i<outline.vein_pairs; ++i) {
            const float start = (float(i)-.044F*side) / float(outline.vein_pairs);
            const auto end = point(start+.46F/float(outline.vein_pairs),side);
            draw->AddLine(point(start,0),end,IM_COL32(88,173,106,210),1.F);
        }
    }
    draw->AddLine(point(-.08F,0),point(1,0),light,1.1F);
}

unsigned free_id(const PlantGraph& graph) {
    unsigned id = 1;
    while (std::ranges::find(graph.nodes,id,&GrowthNode::id) != graph.nodes.end()) ++id;
    return id;
}

bool gpu_plant(const VegetationRecipe& r) { return r.archetype == VegetationArchetype::grass_patch_gpu; }

void place_next_to_input(PlantGraph& graph, GrowthNode& n) {
    const auto parent = std::ranges::find(graph.nodes, n.input, &GrowthNode::id);
    n.position = parent != graph.nodes.end() ? std::array{std::min(32000.F,parent->position[0]+200.F), parent->position[1]}
                                              : std::array{0.F,0.F};
    while (std::ranges::any_of(graph.nodes, [&](const GrowthNode& p) {
        return std::abs(p.position[0] - n.position[0]) < node_w + 5 &&
               std::abs(p.position[1] - n.position[1]) < node_h + 5;
    })) n.position[1] += 68.F;
}

} // namespace

void PlantGraphEditor::reset() noexcept {
    reveal_ = false;
    undo_.clear(); redo_.clear();
    selected_ = moving_ = linking_ = gesture_ = 0;
    fit_ = true;
    changed_ = new_document_ = drag_snapshot_ = false;
    error_.clear();
}

void PlantGraphEditor::ensure_selection(const PlantGraph& graph) {
    if (!graph.nodes.empty() && std::ranges::find(graph.nodes,selected_,&GrowthNode::id) == graph.nodes.end())
        selected_ = graph.nodes.front().id;
}

void PlantGraphEditor::push(History& stack, const VegetationRecipe& recipe, unsigned selected) {
    if (stack.size() == 32) stack.erase(stack.begin());
    stack.push_back({recipe.graph, selected});
}

void PlantGraphEditor::remember(const VegetationRecipe& recipe, ImGuiID gesture) {
    if (!gesture || gesture_ != gesture) push(undo_,recipe,selected_);
    gesture_ = gesture;
    redo_.clear();
    error_.clear();
    changed_ = true;
}

bool PlantGraphEditor::take_change() noexcept { return std::exchange(changed_,false); }
bool PlantGraphEditor::take_new_document() noexcept { return std::exchange(new_document_,false); }

void PlantGraphEditor::reveal_source(unsigned id) noexcept {
    selected_ = id;
    show_graph = show_inspector = reveal_ = true;
    error_.clear();
}

Json PlantGraphEditor::state() const {
    return {{"selected",selected_},{"can_undo",!undo_.empty()},{"can_redo",!redo_.empty()},
            {"copied_nodes",copied_branch_.size()},{"visible",show_graph},{"inspector",show_inspector}};
}

bool PlantGraphEditor::edit(VegetationRecipe& recipe, const Json& args) {
    error_.clear();
    const auto fail = [&](const char* text) { error_ = text; return false; };
    if (!args.is_object() || !args.contains("action") || !args["action"].is_string())
        return fail("Specify a graph action.");
    const auto& action = args["action"].get_ref<const std::string&>();
    if (action == "view") {
        for (auto key : {"visible","inspector"})
            if (args.contains(key) && !args[key].is_boolean()) return fail("Use boolean view toggles.");
        show_graph = args.value("visible",show_graph);
        show_inspector = args.value("inspector",show_inspector);
        fit_ = true;
        return true;
    }
    if (action == "undo" || action == "redo") {
        auto& from = action == "undo" ? undo_ : redo_;
        if (from.empty()) return fail("No more graph edits.");
        push(action == "undo" ? redo_ : undo_, recipe, selected_);
        recipe.graph = std::move(from.back().graph);
        selected_ = from.back().selection;
        from.pop_back();
        fit_ = changed_ = true;
        gesture_ = 0;
        return true;
    }
    if (action == "new") {
        auto archetype = recipe.archetype;
        if (args.contains("archetype")) {
            if (!args["archetype"].is_string()) return fail("Specify an archetype.");
            const auto parsed = parse_vegetation_archetype(args["archetype"].get_ref<const std::string&>());
            if (!parsed) return fail("Unknown plant archetype.");
            archetype = *parsed;
        }
        auto fresh = new_vegetation_recipe(archetype);
        if (!fresh.graph || fresh.graph->nodes.empty()) return fail("No source for the new plant.");
        reset();
        selected_ = fresh.graph->nodes.front().id;
        recipe = std::move(fresh);
        new_document_ = changed_ = show_graph = show_inspector = true;
        return true;
    }
    if (action == "clear" || action == "convert") {
        if (action == "convert" && recipe.graph) return fail("This document already has a graph.");
        remember(recipe);
        if (action == "convert") recipe.graph = graph_from_recipe(recipe);
        else if (!recipe.graph) recipe.graph = make_empty_plant(recipe);
        else recipe.graph->nodes = make_empty_plant(recipe).nodes;
        selected_ = recipe.graph->nodes.front().id;
        fit_ = show_graph = show_inspector = true;
        return true;
    }
    if (!recipe.graph) return fail("Convert the legacy recipe to a graph first.");
    ensure_selection(*recipe.graph);
    for (const char* key : {"id","input"}) {
        if (args.contains(key) && (!args[key].is_number_integer() || args[key] < 0 || args[key] > 1'000'000))
            return fail("Invalid graph id.");
    }
    const unsigned id = args.value("id",selected_);
    VegetationRecipe next = recipe;
    auto& graph = *next.graph;
    auto& nodes = graph.nodes;
    auto current = std::ranges::find(nodes,id,&GrowthNode::id);
    if (current == nodes.end()) return fail("Unknown node.");
    if (action == "select") { reveal_source(id); return true; }

    unsigned selection = id;
    bool reframe = false;
    if (action == "add" || action == "duplicate") {
        if (nodes.size() == max_growth_nodes) return fail("Maximum of 48 nodes.");
        const unsigned next_id = free_id(graph);
        GrowthNode n;
        if (action == "duplicate") {
            n = *current;
            n.id = next_id;
            n.yaw = std::remainder(n.yaw+63.F,360.F);
        } else {
            if (!args.contains("kind") || !args["kind"].is_string()) return fail("Choose a node kind.");
            const auto kind = std::ranges::find(growth_names,args["kind"].get_ref<const std::string&>());
            if (kind == growth_names.end()) return fail("Unknown node kind.");
            const auto type = static_cast<Kind>(kind - growth_names.begin());
            const auto input = current != nodes.end() && is_growth_axis(current->kind) ? id :
                               current != nodes.end() ? current->input : 0U;
            n = make_growth_node(type,next_id,args.value("input",input));
        }
        if (gpu_plant(recipe)) {
            if (n.kind != Kind::mask) return fail("Add a density mask between Patch and Blades.");
            const auto output = std::ranges::find(nodes,Kind::blades,&GrowthNode::kind);
            n.input = output->input;
            output->input = n.id;
        }
        place_next_to_input(graph,n);
        selection = n.id;
        nodes.push_back(std::move(n));
        if (gpu_plant(recipe)) arrange_plant_graph(graph);
        reframe = true;
    } else if (action == "duplicate_branch" || action == "delete_branch" ||
               action == "copy_branch" || action == "paste_branch") {
        if (gpu_plant(recipe)) return fail("Use individual masks to edit the GPU grass chain.");
        const bool paste = action == "paste_branch";
        std::vector<GrowthNode> branch;
        if (paste) {
            if (copied_branch_.empty()) return fail("Copy a branch first.");
            branch = copied_branch_;
        } else {
            // Children may precede parents in an imported document.
            branch.push_back(*current);
            for (std::size_t i=0; i<branch.size(); ++i) {
                const auto input = branch[i].id;
                for (const auto& n : nodes) if (n.input == input) branch.push_back(n);
            }
        }
        if (action == "copy_branch") {
            copied_branch_ = std::move(branch);
            return true;
        }
        if (action == "delete_branch") {
            if (branch.size() == nodes.size()) return fail("Keep at least one generator.");
            selection = current->input;
            std::erase_if(nodes,[&](const auto& n) {
                return std::ranges::find(branch,n.id,&GrowthNode::id) != branch.end();
            });
            if (!selection) selection = nodes.front().id;
        } else {
            if (nodes.size() + branch.size() > max_growth_nodes) return fail("Maximum of 48 nodes.");
            const auto parent = args.value("input",is_growth_axis(current->kind) ? id : current->input);
            std::vector<unsigned> copies;
            for (auto n : branch) {
                n.id = free_id(graph);
                if (copies.empty()) {
                    if (paste) n.input = parent;
                    else n.yaw = std::remainder(n.yaw + 63.F,360.F);
                    selection = n.id;
                } else {
                    const auto p = std::ranges::find(branch,n.input,&GrowthNode::id);
                    n.input = copies.at(std::size_t(p-branch.begin()));
                }
                copies.push_back(n.id);
                nodes.push_back(std::move(n));
            }
            arrange_plant_graph(graph);
        }
        reframe = true;
    } else if (action == "delete") {
        if (nodes.size() == 1) return fail("Keep at least one generator.");
        selection = current->input;
        for (auto& n : nodes) if (n.input == id) n.input = current->input;
        nodes.erase(current);
        if (!selection) selection = nodes.front().id;
        reframe = true;
    } else if (action == "connect") {
        if (!args.contains("input")) return fail("Specify the input id, or 0 for the ground.");
        current->input = args["input"].get<unsigned>();
    } else if (action == "toggle") {
        current->enabled = !current->enabled;
    } else if (action == "arrange") {
        arrange_plant_graph(graph);
        reframe = true;
    } else if (action != "update" && action != "output") return fail("Unknown graph action.");

    if (action == "update" || action == "output" || args.contains("parameters")) {
        if (!args.contains("parameters") || !args["parameters"].is_object()) return fail("Supply graph parameters.");
        auto doc = serialize_plant_graph(graph);
        if (action == "output") {
            for (const auto& [key,value] : args["parameters"].items()) {
                if (!doc.contains(key) || key == "nodes" || key == "version") return fail("Invalid output setting.");
                doc[key] = value;
            }
        } else for (auto& n : doc["nodes"]) if (n["id"] == selection) {
            if (args["parameters"].contains("count") && !args["parameters"].contains("source"))
                n["source"] = "local";
            for (const auto& [key,value] : args["parameters"].items()) {
                if (!n.contains(key) || key == "id" || key == "kind") return fail("Invalid node parameter.");
                n[key] = value;
            }
        }
        if (!read_plant_graph(doc,graph,error_)) return false;
    }
    if (!validate_plant_graph(next,error_)) return false;
    if (action == "arrange" && !args.contains("parameters")) {
        push(undo_,recipe,selected_);
        redo_.clear();
    } else remember(recipe);
    recipe.graph = std::move(next.graph);
    selected_ = selection;
    fit_ |= reframe;
    show_inspector = true;
    return true;
}


void PlantGraphEditor::draw_add_menu(VegetationRecipe& recipe) {
    if (!recipe.graph || !ImGui::BeginPopup("Add operator")) return;
    const auto& nodes = recipe.graph->nodes;
    const auto it = std::ranges::find(nodes,selected_,&GrowthNode::id);
    const auto parent = it == nodes.end() ? 0U : is_growth_axis(it->kind) ? selected_ : it->input;
    if (gpu_plant(recipe)) {
        if (ImGui::MenuItem("Insert density mask")) edit(recipe,{{"action","add"},{"kind","mask"}});
    } else {
        const auto source = std::ranges::find(nodes,parent,&GrowthNode::id);
        ImGui::TextDisabled("Attach to %s", source != nodes.end() ? source->label.c_str() : "planting site");
        for (unsigned i = 0; i < unsigned(Kind::patch); ++i) {
            const auto k = Kind(i);
            if (k == Kind::leaves) ImGui::Separator();
            if (!is_growth_axis(k) && k != Kind::fruit &&
                (recipe.archetype == VegetationArchetype::palm_tree) != (k == Kind::fronds)) continue;
            if (ImGui::MenuItem(titles[i])) {
                edit(recipe,{{"action","add"},{"input",parent},{"kind",growth_names[i]}});
                break;
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem("New stem at ground")) edit(recipe,{{"action","add"},{"kind","stem"},{"input",0}});
        ImGui::Separator();
        if (ImGui::MenuItem("Copy branch","Ctrl+C")) edit(recipe,{{"action","copy_branch"}});
        if (ImGui::MenuItem("Paste branch here","Ctrl+V",false,!copied_branch_.empty()))
            edit(recipe,{{"action","paste_branch"},{"input",parent}});
        if (ImGui::MenuItem("Paste at ground",nullptr,false,!copied_branch_.empty()))
            edit(recipe,{{"action","paste_branch"},{"input",0}});
        if (!copied_branch_.empty())
            ImGui::TextDisabled("%zu copied from %s",copied_branch_.size(),copied_branch_[0].label.c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Duplicate with descendants")) edit(recipe,{{"action","duplicate_branch"}});
        if (ImGui::MenuItem("Remove with descendants")) edit(recipe,{{"action","delete_branch"}});
    }
    ImGui::EndPopup();
}

void PlantGraphEditor::draw_canvas(VegetationRecipe& recipe) {
    if (!recipe.graph) {
        ImGui::TextWrapped("This file uses the original generator. Convert a copy to start editing growth nodes.");
        if (ImGui::Button("Convert to graph")) edit(recipe,{{"action","convert"}});
        if (!redo_.empty()) {
            ImGui::SameLine();
            if (ImGui::Button("Redo")) edit(recipe,{{"action","redo"}});
        }
        return;
    }
    ensure_selection(*recipe.graph);
    const auto action = [&](const char* name) { edit(recipe,{{"action",name}}); };
    const auto button = [&](const char* label, const char* name, bool active) {
        ImGui::SameLine(0,5);
        ImGui::BeginDisabled(!active);
        if (ImGui::Button(label)) action(name);
        ImGui::EndDisabled();
    };
    if (ImGui::Button("+ Node")) ImGui::OpenPopup("Add operator");
    draw_add_menu(recipe);
    button("Duplicate","duplicate",!gpu_plant(recipe));
    button("Delete","delete",recipe.graph->nodes.size() > (gpu_plant(recipe) ? 2U : 1U));
    button("Arrange","arrange",true);
    ImGui::SameLine(0,5);
    if (ImGui::Button("Fit")) fit_ = true;
    ImGui::SameLine(0,5);
    if (ImGui::Button("New plant")) ImGui::OpenPopup("Start plant");
    if (ImGui::BeginPopup("Start plant")) {
        ImGui::TextDisabled("Replace the current document");
        constexpr std::array labels{"GPU grass tile", "Herb or fern", "Shrub", "Broadleaf tree", "Conifer", "Palm"};
        for (unsigned i : {3U,4U,5U,2U,1U,0U}) {
            if (ImGui::MenuItem(labels[i]))
                edit(recipe,{{"action","new"},{"archetype",to_token(VegetationArchetype(i))}});
        }
        ImGui::Separator();
        ImGui::TextDisabled("Keep plant dimensions and materials");
        if (ImGui::MenuItem("Clear nodes")) action("clear");
        ImGui::EndPopup();
    }
    ImGui::SameLine(0,12);
    constexpr const char* hint = "Ctrl+click plant to select    /    Drag ports to link    /    Wheel to zoom";
    if (ImGui::GetContentRegionAvail().x > ImGui::CalcTextSize(hint).x) ImGui::TextDisabled("%s",hint);
    else ImGui::NewLine();
    const auto available = ImGui::GetContentRegionAvail();
    if (available.x < 40 || available.y < 24) return;
    const auto origin = ImGui::GetCursorScreenPos();
    const ImVec2 end{origin.x + available.x, origin.y + available.y};
    ImGui::InvisibleButton("##canvas",available,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle |
                                              ImGuiButtonFlags_MouseButtonRight);
    const bool hover = ImGui::IsItemHovered();
    auto& nodes = recipe.graph->nodes;
    const auto& io = ImGui::GetIO();
    // The compact dock reads top to bottom. Map only the canvas coordinates:
    // expanding the graph or dragging a node must not transpose the recipe.
    const bool down = available.x < available.y * 2.25F;
    constexpr float column_scale = node_w / node_h, row_scale = .405F;
    const auto position = [down](const GrowthNode& n) {
        const auto& p = n.position;
        return down ? ImVec2{p[1] * column_scale, p[0] * row_scale} : ImVec2{p[0], p[1]};
    };
    if (fit_ || available.x != canvas_size_.x || available.y != canvas_size_.y) {
        canvas_size_ = available;
        auto low = position(nodes.front()), high = low;
        for (const auto& node : nodes) {
            const auto p = position(node);
            low.x = std::min(low.x,p.x); low.y = std::min(low.y,p.y);
            high.x = std::max(high.x,p.x); high.y = std::max(high.y,p.y);
        }
        const float w = high.x-low.x+node_w, h = high.y-low.y+node_h;
        zoom_ = std::clamp(std::min((available.x-24)/w,(available.y-32)/h),.22F,1.17F);
        pan_ = {(available.x - w*zoom_)*.5F-low.x*zoom_,(available.y - h*zoom_)*.5F-low.y*zoom_};
        fit_ = false;
    }
    if (std::exchange(reveal_,false)) {
        const auto node = std::ranges::find(nodes,selected_,&GrowthNode::id);
        if (node != nodes.end()) {
            const auto pos = position(*node);
            const float x = pan_.x + zoom_*pos.x, y = pan_.y + zoom_*pos.y;
            if (x < 3 || y < 3 || x + zoom_*node_w > available.x-3 || y + zoom_*node_h > available.y-3)
                pan_ = {(available.x-zoom_*node_w)*.5F-zoom_*pos.x,
                        (available.y-zoom_*node_h)*.5F-zoom_*pos.y};
        }
    }
    const auto mouse = io.MousePos;
    if (hover && io.MouseWheel != 0) {
        const float next = glm::clamp(zoom_*std::pow(1.14F,io.MouseWheel),.22F,2.F);
        const float ratio = next / zoom_;
        pan_.x += (mouse.x - origin.x - pan_.x)*(1.F-ratio);
        pan_.y += (mouse.y - origin.y - pan_.y)*(1.F-ratio);
        zoom_ = next;
    }
    const auto point = [&](const GrowthNode& n, float x, float y) {
        const auto p = position(n);
        return ImVec2{origin.x + pan_.x + (p.x+x)*zoom_, origin.y + pan_.y + (p.y+y)*zoom_};
    };
    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin,end,true);
    draw->AddRectFilled(origin,end,IM_COL32(6,6,6,255));
    const float step = (zoom_ < .65F ? 42.F : 26.F) * zoom_;
    const ImVec2 start{origin.x+std::fmod(pan_.x,step),origin.y+std::fmod(pan_.y,step)};
    const int columns = int(std::ceil((end.x-start.x)/step));
    const int rows = int(std::ceil((end.y-start.y)/step));
    for (int col = 0; col < columns; ++col) {
        const float x = start.x+float(col)*step;
        for (int row = 0; row < rows; ++row) {
            const float y = start.y+float(row)*step;
            draw->AddRectFilled({x,y},{x+1.5F,y+1.5F},IM_COL32(20,20,20,255));
        }
    }
    const auto wire = [&](ImVec2 a, ImVec2 b, ImU32 color, float stroke) {
        if (down) {
            const float arc = std::max(9.F, std::abs(b.y-a.y)*.58F);
            draw->AddBezierCubic(a,{a.x,a.y+arc},{b.x,b.y-arc},b,color,stroke);
            return;
        }
        const float arc = std::max(20.F, std::abs(b.x-a.x)*.53F);
        draw->AddBezierCubic(a,{a.x+arc,a.y},{b.x-arc,b.y},b,color,stroke);
    };
    const auto pin_at = [&](const GrowthNode& n, bool out) {
        return down ? point(n,node_w*.5F,out ? node_h : 0.F) : point(n,out ? node_w : 0.F,node_h*.5F);
    };
    unsigned hit = 0, input_port = 0, output_port = 0;
    for (const auto& n : nodes) {
        if (n.input) {
            const auto p = std::ranges::find(nodes,n.input,&GrowthNode::id);
            if (p != nodes.end()) {
                const bool active = p->id == selected_ || n.id == selected_;
                wire(pin_at(*p,true),pin_at(n,false),active ? selection_blue : IM_COL32(78,78,78,235),active ? 2.F : 1.4F);
            }
        }
        if (!hover) continue;
        const auto a = point(n,0,0), b = point(n,node_w,node_h);
        if (mouse.x >= a.x && mouse.y >= a.y && mouse.x <= b.x && mouse.y <= b.y) hit = n.id;
        if (!gpu_plant(recipe)) {
            const auto near_pin = [&](ImVec2 pin) {
                return std::abs(mouse.x-pin.x) < 8.F && std::abs(mouse.y-pin.y) < 8.F;
            };
            if (near_pin(pin_at(n,false))) input_port = n.id;
            if (is_growth_axis(n.kind) && near_pin(pin_at(n,true))) output_port = n.id;
        }
    }
    for (const auto& n : nodes) {
        const auto a = point(n,0,0), b = point(n,node_w,node_h);
        bool live = growth_active(n,recipe);
        if (!gpu_plant(recipe)) {
            const bool leaves = !is_growth_axis(n.kind);
            if (leaves && ((recipe.foliage_mode == VegetationFoliageMode::bare &&
                recipe.archetype != VegetationArchetype::grass_tuft) ||
                (recipe.graph->season == Season::winter && n.winter_keep == 0.F))) live = false;
            for (auto parent = n.input; live && parent;) {
                const auto& ancestor = *std::ranges::find(nodes,parent,&GrowthNode::id);
                live = growth_active(ancestor,recipe);
                parent = ancestor.input;
            }
        }
        const auto color = live ? accent(n.kind) : muted;
        const bool active = selected_ == n.id;
        const auto fill = !live ? IM_COL32(9,9,9,255) : active ? IM_COL32(15,31,43,255) :
                          hit == n.id ? IM_COL32(36,36,36,255) : IM_COL32(22,22,22,255);
        draw->AddRectFilled(a,b,fill,1.F);
        draw->AddRect(a,b,active ? selection_blue : IM_COL32(2,2,2,255),1.F,active ? 1.8F : 1.F);
        draw->AddRectFilled({a.x+3,a.y+3},{a.x+5,b.y-3},color);
        const float font = std::clamp(16.F*zoom_,13.5F,24.F);
        const bool details = zoom_ >= .74F;
        const auto index = std::to_underlying(n.kind);
        const char* title = n.label.empty() ? titles[index] : n.label.c_str();
        draw->PushClipRect(a,{b.x-4,b.y},true);
        draw->AddText(ImGui::GetFont(),font,{a.x+8,details ? a.y+3 : (a.y+b.y-font)*.5F},
                      n.enabled ? light : muted,title);
        std::array<char,80> info{};
        if (n.kind == Kind::blades) std::snprintf(info.data(),info.size(),"%u roots   %.0f mm",recipe.grass_blade_count,n.blade_error_mm);
        else if (n.kind == Kind::patch) std::snprintf(info.data(),info.size(),"%s",recipe.grass_tile.enabled ? "Seamless tile" : "Tussock");
        else if (n.kind == Kind::mask) std::snprintf(info.data(),info.size(),"%s mask",mask_names.at(std::to_underlying(n.mask)).data());
        else std::snprintf(info.data(),info.size(),"%s   x%u%s",titles[index],growth_count(n,recipe)*
                           (n.layout == Phyllotaxis::whorls ? n.per_whorl : 1U),n.guide ? "   guide" : "");
        if (details)
            draw->AddText(ImGui::GetFont(),font*.89F,point(n,13,28),color,
                live ? info.data() : !n.enabled ? "Muted" : growth_active(n,recipe) ?
                    "Inactive" : period_names.at(std::to_underlying(n.period)).data());
        draw->PopClipRect();
        if (hit == n.id && !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            ImGui::SetTooltip("%s\n%s", title, info.data());
        if (n.kind != Kind::patch) {
            const auto pin = pin_at(n,false);
            draw->AddCircleFilled(pin,5.F,IM_COL32(4,4,4,255));
            draw->AddCircle(pin,4.F, input_port == n.id ? light : n.input ? selection_blue : muted,12,1.7F);
        }
        if (is_growth_axis(n.kind) || n.kind == Kind::patch || n.kind == Kind::mask)
            draw->AddCircleFilled(pin_at(n,true),3.8F,output_port == n.id ? light : color);
        if (linking_ == n.id) wire(pin_at(n,true),mouse,selection_blue,2.F);
    }
    draw->PopClipRect();
    if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (output_port) linking_ = output_port;
        else if (hit) {
            moving_ = selected_ = hit;
            drag_snapshot_ = false;
            show_inspector = true;
            drag_start_ = mouse;
            const auto p = std::ranges::find(nodes,hit,&GrowthNode::id)->position;
            initial_position_ = {p[0],p[1]};
        }
    }
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle) ||
        (!moving_ && !linking_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left)))) {
        pan_.x += io.MouseDelta.x; pan_.y += io.MouseDelta.y;
    }
    if (moving_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        if (!drag_snapshot_) {
            push(undo_,recipe,selected_);
            redo_.clear();
            drag_snapshot_ = true;
        }
        const auto n = std::ranges::find(nodes,moving_,&GrowthNode::id);
        if (n != nodes.end()) {
            const float dx = (mouse.x-drag_start_.x) / zoom_, dy = (mouse.y-drag_start_.y) / zoom_;
            n->position = {std::clamp(initial_position_.x + (down ? dy/row_scale : dx),-32000.F,32000.F),
                           std::clamp(initial_position_.y + (down ? dx/column_scale : dy),-32000.F,32000.F)};
        }
    }
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        moving_ = 0;
        if (linking_ && (input_port || hit)) {
            const auto target = input_port ? input_port : hit;
            if (target != linking_) edit(recipe,{{"action","connect"},{"input",linking_},{"id",target}});
        }
        linking_ = 0;
    }
    if (hover && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        if (hit) selected_ = hit;
        ImGui::OpenPopup("Add operator");
    }
    if (hover && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete)) action("delete");
    if (hover && !io.WantTextInput && io.KeyCtrl && !gpu_plant(recipe)) {
        if (ImGui::IsKeyPressed(ImGuiKey_C,false)) action("copy_branch");
        if (ImGui::IsKeyPressed(ImGuiKey_V,false)) action("paste_branch");
    }
}


void PlantGraphEditor::draw_inspector(VegetationRecipe& recipe, const VegetationOptimizationReport& report, bool up_to_date) {
    if (!recipe.graph) {
        ImGui::TextWrapped("Legacy recipe. Convert it in the growth graph to edit individual nodes.");
        return;
    }
    auto& g = *recipe.graph;
    ensure_selection(g);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) gesture_ = 0;
    const auto slider = [&](const char* label, float& v, float low, float high, const char* fmt="%.2f") {
        float value = v;
#ifdef NANE_UI_KIT_DESKTOP
        const bool changed = EditorUiKit::parameter(label,value,low,high,fmt);
#else
        const bool changed = ImGui::SliderFloat(label,&value,low,high,fmt,ImGuiSliderFlags_AlwaysClamp);
#endif
        if (changed) {
            remember(recipe,ImGui::GetItemID()); v = std::clamp(value,low,high);
        }
    };
    const auto number = [&](const char* label, unsigned& v, int low, int high) {
        int value = int(v);
#ifdef NANE_UI_KIT_DESKTOP
        const bool changed = EditorUiKit::parameter(label,value,low,high);
#else
        const bool changed = ImGui::SliderInt(label,&value,low,high,"%d",ImGuiSliderFlags_AlwaysClamp);
#endif
        if (changed) {
            remember(recipe,ImGui::GetItemID()); v = unsigned(std::clamp(value,low,high));
        }
    };
    const auto check = [&](const char* label, bool& v) {
        bool b = v;
        if (ImGui::Checkbox(label,&b)) { remember(recipe); v = b; }
    };
    const auto field = [](const char* label) {
#ifdef NANE_UI_KIT_DESKTOP
        EditorUiKit::property_label(label);
#else
        ImGui::TextUnformatted(label);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.F);
#endif
    };
    const auto combo = [&]<class T>(const char* label, T& v, const auto& names) {
        field(label);
        ImGui::PushID(label);
        if (ImGui::BeginCombo("##value",names.at(std::to_underlying(v)).data())) {
            for (unsigned i = 0; i < names.size(); ++i) {
                const auto value = static_cast<T>(i);
                if (ImGui::Selectable(names.at(i).data(),v == value) && v != value) { remember(recipe); v = value; }
            }
            ImGui::EndCombo();
        }
        ImGui::PopID();
    };
    auto& n = *std::ranges::find(g.nodes,selected_,&GrowthNode::id);
    const auto kind = n.kind;
    ImGui::PushItemWidth(std::max(74.F,ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Winter retention").x - 11.F));
    const auto section = [](const char* title, bool opened = true) {
        ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
        const bool expanded = ImGui::CollapsingHeader(title, opened ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        ImGui::PopStyleColor();
        return expanded;
    };
    if (section(up_to_date ? "Plant output and season###output" : "Plant output (last preview)###output",false)) {
        combo("Season",g.season,season_names);
        if (!gpu_plant(recipe)) combo("Botanical source",g.botany,botanical_names);
        slider("Snow cover",g.snow,0,1);
        slider("Mesh detail",g.detail,.25F,2.F,"%.2f x");
        if (recipe.archetype == VegetationArchetype::broadleaf_tree ||
            recipe.archetype == VegetationArchetype::conifer_tree || recipe.archetype == VegetationArchetype::bush ||
            (recipe.archetype == VegetationArchetype::grass_tuft && !recipe.grass_tile.enabled)) {
            check("Project distant canopy",g.project_canopy);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Bake six depth layers of the near plant into its atlas for distant LODs. Requires enough shoots and at least 512 px.");
            if (g.project_canopy) {
                slider("Distant edges",g.edge_coverage,-1,1);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Increase to retain thin leaves after filtering. Decrease for a lighter distant silhouette.");
            }
        }
    }
    ImGui::Spacing();
    ImGui::PushID(int(n.id));
    ImGui::SeparatorText(titles.at(std::to_underlying(n.kind)));
    const auto stats = std::ranges::find(report.nodes,n.id,&GrowthNodeReport::id);
    if (stats != report.nodes.end()) {
        if (n.kind == Kind::patch || n.kind == Kind::mask) {
            ImGui::TextDisabled("%u roots after this filter",stats->elements[0]);
        } else {
            const auto share = [&](unsigned lod) {
                return 100. * double(stats->triangles[lod]) / std::max(1U,report.triangles[lod]);
            };
            ImGui::TextDisabled("%u grown   /   %u tris   /   %.1f%% of LOD 0",
                                stats->elements[0], stats->triangles[0], share(0));
            if (ImGui::TreeNode("Cost per LOD")) {
                if (ImGui::BeginTable("##cost",4,ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchSame)) {
                    for (auto label : {"LOD","Count","Tris","Share"}) ImGui::TableSetupColumn(label);
                    ImGui::TableHeadersRow();
                    for (unsigned lod=0; lod<model_lod_count; ++lod) {
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn(); ImGui::Text("%u",lod);
                        ImGui::TableNextColumn(); ImGui::Text("%u",stats->elements[lod]);
                        ImGui::TableNextColumn(); ImGui::Text("%u",stats->triangles[lod]);
                        ImGui::TableNextColumn(); ImGui::Text("%.1f%%",share(lod));
                    }
                    ImGui::EndTable();
                }
                if (report.projected_canopy) ImGui::TextWrapped("Distant canopy projections are shared by all shoots and counted separately.");
                ImGui::TreePop();
            }
        }
    }
    std::array<char,65> name{};
    std::memcpy(name.data(), n.label.data(), n.label.size());
    field("Node");
    if (ImGui::InputText("##Node",name.data(),name.size(),ImGuiInputTextFlags_EnterReturnsTrue) ||
        ImGui::IsItemDeactivatedAfterEdit()) {
        if (n.label != name.data()) { remember(recipe); n.label = name.data(); }
    }
    if (!gpu_plant(recipe)) {
        const auto current = std::ranges::find(g.nodes,n.input,&GrowthNode::id);
        unsigned link = n.input;
        field("Input");
        if (ImGui::BeginCombo("##Input",n.input ? current->label.c_str() : "Ground")) {
            if (ImGui::Selectable("Ground",n.input == 0)) link = 0;
            for (const auto& p : g.nodes) {
                if (p.id == n.id || !growth_link_allowed(kind,p.kind)) continue;
                ImGui::PushID(int(p.id));
                if (ImGui::Selectable(p.label.c_str(),p.id == n.input)) link = p.id;
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (link != n.input) {
            edit(recipe,{{"action","connect"},{"input",link}});
            ImGui::PopID(); ImGui::PopItemWidth(); return;
        }
        check("Enabled",n.enabled);
        if (is_growth_axis(kind)) {
            ImGui::SameLine();
            check("Guide only",n.guide);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Attach children to an invisible growth curve.");
        }
    } else if (kind == Kind::mask) check("Enabled",n.enabled);
    if (!gpu_plant(recipe) || kind == Kind::mask) {
        combo("Grow during",n.period,period_names);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Dormant means winter or a bare plant. In leaf covers the other states.");
    }
    if (kind != Kind::blades) {
        auto seed = n.seed;
        field("Local seed");
        if (ImGui::InputScalar("##Local seed",ImGuiDataType_U32,&seed)) {
            remember(recipe,ImGui::GetItemID()); n.seed = seed;
        }
    }
    if (gpu_plant(recipe)) {
        if (kind == Kind::blades) {
            number("Max segments",n.segments,1,8);
            slider("Bend error",n.blade_error_mm,1,80,"%.1f mm");
            ImGui::BeginDisabled(!recipe.grass_wind.enabled);
            slider("Blade fold",n.rounding,0,1);
            slider("Tip roll",n.twist,0,1.6F);
            ImGui::EndDisabled();
            if (!recipe.grass_wind.enabled)
                ImGui::TextWrapped("Enable authored wind to shade the folded blade surfaces.");
            ImGui::TextWrapped("Blades with stronger curvature use more segments. The segment cap takes priority over the error target.");
        } else {
            if (kind == Kind::mask) {
                combo("Field",n.mask,mask_names);
                slider("Keep from",n.start,0,n.end);
                slider("Keep until",n.end,n.start,1);
                if (n.mask == MaskField::bands) slider("Angle",n.yaw,-180,180,"%.0f deg");
            }
            slider("Density",n.probability,0,1);
            slider(kind == Kind::mask ? "Strength" : "Patchiness",n.patchiness,0,1);
            if (kind == Kind::patch || n.mask == MaskField::noise || n.mask == MaskField::bands)
                slider("Frequency",n.patch_scale,.25F,32.F);
            ImGui::TextWrapped("Use + Node to insert another mask. Height, width and bend select from the spread of reference blades.");
        }
    } else {
        if (section("Distribution")) {
            combo("Count source",n.source,count_names);
            if (n.source == CountSource::local) number("Per input",n.count,1,128);
            else ImGui::TextDisabled("%u per input from plant settings",growth_count(n,recipe));
            combo("Pattern",n.layout,phyllotaxis_names);
            if (n.layout == Phyllotaxis::whorls) number("Per whorl",n.per_whorl,1,12);
            if (n.input) {
                slider("Start",n.start,0,n.end);
                slider("End",n.end,n.start,1);
                slider("Attach bias",n.attachment_bias,-1,1);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Place more shoots near the base (-1) or tip (+1).");
                slider("Follow parent",n.alignment,0,1);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Blend the launch direction toward the tangent at the attachment point.");
            }
            slider("Probability",n.probability,0,1);
            slider("Offset",n.offset,0,2);
            slider("Azimuth",n.yaw,-360,360,"%.0f deg");
            if (n.layout == Phyllotaxis::alternate || n.layout == Phyllotaxis::fan)
                slider("Sweep",n.sweep,0,360,"%.0f deg");
            slider("First pitch",n.pitch,-90,90,"%.0f deg");
            slider("Last pitch",n.tip_pitch,-90,90,"%.0f deg");
            slider("Jitter",n.jitter,0,1);
        }
        if (section("Shape")) {
            combo("Length unit",n.basis,basis_names);
            slider("Length",n.length,.001F,n.basis == LengthBasis::metres ? 40.F : 3.F,"%.3f");
            slider(is_growth_axis(n.kind) ? "Radius ratio" : "Width / length",n.width,.001F,3.F,"%.3f");
            slider("Variation",n.variation,0,1);
            // A profile is sampled along the parent. The two control handles
            // instead bend one axis in its own local frame, with fixed ends.
            const auto profile_editor = [&]<std::size_t N>(
                const char* title, std::array<float,N>& values, float lo, float hi) {
                constexpr bool cubic = N == 2;
                ImGui::PushID(title);
                ImGui::TextDisabled("%s",title);
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                const float w = std::max(36.F, ImGui::GetContentRegionAvail().x);
                constexpr float h = 64.F;
                const auto pt = [&](float x, float y) {
                    return ImVec2{origin.x+8.F+(w-16.F)*x, origin.y+h-7.F-(h-14.F)*(y-lo)/(hi-lo)};
                };
                const auto handle_x = [](unsigned i) { return N == 2 ? float(i+1)/3.F : float(i)*.5F; };
                ImGui::InvisibleButton("##curve",{w,h});
                if (ImGui::IsItemActivated()) {
                    const float x = std::clamp((ImGui::GetIO().MousePos.x-origin.x-8.F)/(w-16.F),0.F,1.F);
                    active_knot_ = cubic ? (x < .5F ? 0U : 1U) : unsigned(std::lround(x * 2.F));
                }
                if (ImGui::IsItemActive() && active_knot_ < N) {
                    const float y = std::clamp((origin.y+h-7.F-ImGui::GetIO().MousePos.y)/(h-14.F),0.F,1.F);
                    const float v = glm::mix(lo,hi,y);
                    auto& handle = values.at(active_knot_);
                    if (v != handle) { remember(recipe,ImGui::GetItemID()); handle = v; }
                }
                auto* draw = ImGui::GetWindowDrawList();
                draw->AddRectFilled(origin,{origin.x+w,origin.y+h},IM_COL32(1,2,3,255),4.F);
                draw->AddLine(pt(0,cubic ? 0.F : 1.F),pt(1,cubic ? 0.F : 1.F),IM_COL32(30,46,54,255));
                const auto color = accent(kind);
                if constexpr (cubic) {
                    const auto a = pt(handle_x(0),values.front()), b = pt(handle_x(1),values.back());
                    draw->AddLine(pt(0,0),a,muted);
                    draw->AddLine(pt(1,0),b,muted);
                    draw->AddBezierCubic(pt(0,0),a,b,pt(1,0),color,2.F);
                }
                for (unsigned i = 0; i < N; ++i) {
                    const auto knot = pt(handle_x(i),values[i]);
                    if constexpr (!cubic) {
                        if (i) draw->AddLine(pt(handle_x(i-1),values[i-1]),knot,color,2.F);
                    }
                    draw->AddCircleFilled(knot,4.F,ImGui::IsItemActive() && active_knot_ == i ? light : color);
                }
                if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
                    ImGui::SetTooltip("Drag a handle vertically. Double-click to reset.");
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                        remember(recipe, ImGui::GetItemID());
                        values.fill(cubic ? 0.F : 1.F);
                    }
                }
                auto input = values;
                ImGui::SetNextItemWidth(-1);
                if (ImGui::SliderScalarN("##handles",ImGuiDataType_Float,input.data(),int(N),&lo,&hi,
                                         "%.2f",ImGuiSliderFlags_AlwaysClamp)) {
                    remember(recipe,ImGui::GetItemID());
                    values = input;
                }
                ImGui::PopID();
            };
            profile_editor("Length along input",n.profile,0.F,2.F);
            profile_editor(is_growth_axis(kind) ? "Radius along input" : "Width along input",n.width_profile,.05F,2.F);
            if (is_growth_axis(kind) && ImGui::TreeNode("Bend curve")) {
                if (n.segments < 3) ImGui::TextWrapped("Use at least three segments to resolve bends.");
                ImGui::TextDisabled("Offsets as a fraction of length");
                profile_editor("Side",n.curve_side,-1.F,1.F);
                profile_editor("Lift",n.curve_lift,-1.F,1.F);
                ImGui::TreePop();
            }
            if (is_growth_axis(kind)) {
                slider("Taper to",n.taper,0,1);
                slider("Round bends",n.rounding,0,1);
                if (n.input && !n.guide && n.offset == 0.F) slider("Branch collar",n.collar,0,1);
            }
            if (is_growth_axis(kind) && kind != Kind::roots) {
                auto bias = n.tropism;
                field("Growth bias");
                if (ImGui::SliderFloat3("##Growth bias",bias.data(),-1,1,"%.2f",ImGuiSliderFlags_AlwaysClamp)) {
                    remember(recipe,ImGui::GetItemID());
                    n.tropism = bias;
                }
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Curve toward a direction in plant space (X, Y up, Z).");
            }
            if (kind != Kind::fronds && kind != Kind::fruit) slider("Arch",n.bend,-1,1);
            if (kind != Kind::roots && kind != Kind::fruit) slider("Gravity",n.gravity,-1,2);
            if (kind != Kind::fronds && (is_growth_axis(kind) || kind == Kind::ribbons))
                slider("Noise",n.noise,0,.5F);
            slider("Twist",n.twist,-3.14F,3.14F);
            if (kind == Kind::fruit) {
                combo("Form",n.fruit,fruit_names);
            } else if (!is_growth_axis(kind)) {
                const auto style = n.foliage_style;
                field("Leaf source");
                if (ImGui::BeginCombo("##Leaf source", leaf_source_names.at(style).data())) {
                    for (unsigned i = 0; i < leaf_source_names.size(); ++i) {
                        if (kind == Kind::fronds && !frond_style(i)) continue;
                        if (i == cattail_style && kind != Kind::ribbons) continue;
                        if (i == 14) ImGui::SeparatorText("Procedural");
                        if (ImGui::Selectable(leaf_source_names[i].data(),style == i) && i != style) {
                            remember(recipe);
                            n.foliage_style = i;
                            if ((i == 17 || i == 18) && n.leaflets == 12) n.leaflets = 36;
                        }
                    }
                    ImGui::EndCombo();
                }
                if (n.foliage_style >= 14) {
                    const bool cones = n.foliage_style == 17 || n.foliage_style == 18;
                    const bool flowers = n.foliage_style == 20;
                    const bool spike = n.foliage_style == 21 || n.foliage_style == cattail_style;
                    number(cones ? "Needles / shoot" : flowers ? "Flowers / spray" : spike ? "Seeds" : "Leaves / spray",
                           n.leaflets,1,64);
                    if (blade_style(n.foliage_style) && ImGui::IsItemHovered())
                        ImGui::SetTooltip("Use 1 for a folded single leaf. Larger counts grow a twig with petioles.");
                    slider(cones ? "Needle size" : flowers ? "Flower size" : spike ? "Spike width" : "Leaf size",
                           n.leaflet_scale,.25F,1.75F);
                    if (blade_style(n.foliage_style)) {
                        slider("Leaf curl",n.leaf_curl,0,2);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Cross-fold and tip roll in the normal map, independent of the twig bend.");
                        slider("Vein contrast",n.vein_contrast,0,2);
                        slider("Weathering",n.weathering,0,1);
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Local dry patches, separate from seasonal colour.");
                    }
                    if (n.foliage_style == custom_leaf_style) {
                        draw_leaf_shape(n.outline);
                        profile_editor("Leaf outline",n.outline.profile,.05F,1.3F);
                        slider("Leaf width",n.outline.width_ratio,.1F,1.2F);
                        number("Vein pairs",n.outline.vein_pairs,1,16);
                        slider("Lobe depth",n.outline.lobe_depth,0,.85F);
                        slider("Serration",n.outline.serration,0,.20F);
                    }
                }
            }
            if (!is_growth_axis(kind)) {
                auto color = n.pigment;
                if (ImGui::ColorEdit3("Pigment",color.data(),ImGuiColorEditFlags_NoInputs)) {
                    remember(recipe,ImGui::GetItemID()); n.pigment = color;
                    if (n.pigment_mix == 0.F) n.pigment_mix = .75F;
                }
                slider("Pigment mix",n.pigment_mix,0,1);
                slider("Tint",n.tint,-1,1);
                slider("Autumn response",n.autumn_response,0,1);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("0 keeps summer colour. 1 uses the full autumn palette.");
                slider("Winter retention",n.winter_keep,0,1);
            }
            number("Segments",n.segments,kind == Kind::fruit ? 2 : 1,kind == Kind::fronds ? 12 : 32);
            if (is_growth_axis(kind) || kind == Kind::fruit || n.foliage_style == cattail_style)
                number("Ring sides",n.sides,3,24);
        }
    }
    ImGui::PopID();
    ImGui::PopItemWidth();
}
} // namespace nane
