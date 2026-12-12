#include "history_plot_renderer.hpp"

#include <imgui_internal.h>
#include <implot.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace divergencesplitter::ui {
namespace {
struct GetterData {
    const HistoryPlotData* data;
    double now;
    int begin;
    bool state;
};
ImPlotPoint point(int index, void* pointer) {
    const auto& context = *static_cast<GetterData*>(pointer);
    const auto i = static_cast<std::size_t>(index + context.begin);
    return {context.data->times[i] - context.now,
            context.state ? context.data->states[i] : context.data->values[i]};
}
void series(const char* label, const HistoryPlotData& data, double now, bool stairs, bool state,
    const ImVec4& color) {
    const auto& segments = state ? data.state_segments : data.segments;
    for (const auto& segment : segments) {
        GetterData getter{&data, now, segment.begin, state};
        ImPlot::SetNextLineStyle(color, 2.0f);
        if (stairs) ImPlot::PlotStairsG(label, point, &getter, segment.count);
        else ImPlot::PlotLineG(label, point, &getter, segment.count);
        // A single measurement (including zero) must remain visible.
        if (segment.count == 1) {
            ImPlot::SetNextMarkerStyle(ImPlotMarker_Circle, IMPLOT_AUTO, color, IMPLOT_AUTO, color);
            ImPlot::PlotScatterG(label, point, &getter, 1);
        }
    }
}
void markers(const char* label, const std::vector<double>& times, double now, const ImVec4& color) {
    if (times.empty()) return;
    ImPlot::SetNextLineStyle(color, 1.0f);
    // Event coordinates are tiny and copied only for visible markers.
    for (const double time : times) {
        const double x = time - now;
        ImPlot::PlotInfLines(label, &x, 1);
    }
}
void view_controls(const char* id, PlotViewport& view, double now, double seconds) {
    if (view.seconds != static_cast<int>(seconds)) {
        view.seconds = static_cast<int>(seconds);
        view.reset = true;
    }
    ImGui::PushID(id);
    if (ImGui::Button(view.follow ? "Pause live" : "Resume live")) {
        view.follow = !view.follow;
        view.anchor = now;
        if (view.follow) view.reset = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset view")) view.reset = true;
    ImGui::SameLine();
    ImGui::TextDisabled("Wheel: zoom | Drag: pan | Right-drag: select");
    ImGui::PopID();
    if (view.reset) {
        ++view.revision;
        view.x_min = -seconds;
        view.x_max = 0;
        view.follow = true;
        view.anchor = now;
    }
}
bool finish_interaction(PlotViewport* view, double origin) {
    const auto pos = ImPlot::GetPlotPos(), size = ImPlot::GetPlotSize();
    // NoInputs intentionally skips ImPlot's own hover/input update on small plots.
    const bool hovered = view ? (ImPlot::IsPlotHovered() || ImPlot::IsAxisHovered(ImAxis_X1) ||
                                  ImPlot::IsAxisHovered(ImAxis_Y1))
        : ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(pos, ImVec2(pos.x + size.x, pos.y + size.y));
    if (!view) {
        if (hovered) ImGui::SetTooltip("Click to inspect and zoom");
        return hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    }
    view->reset = false;
    if (hovered && (ImGui::GetIO().MouseWheel != 0 || ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                    ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle))) {
        view->follow = false;
        view->anchor = origin;
    }
    return false;
}

constexpr float progress_limit = 1.25f;
} // namespace

struct SharedTraceMesh {
    ImVector<ImDrawVert> vertices;
    ImVector<ImDrawIdx> indices;
    ImVector<ImDrawCmd> commands;
    ImVector<int> command_vertex_counts;
    const SharedHistoryChart* chart{};
    const ImDrawListSharedData* shared{};
    bool valid{};
    std::uint64_t chart_revision{};
    MonotonicTime sampled_at{};
    double anchor{};
    double pixels_per_second{};
    float height{};
    float right{};
    float bottom{};
    float scale{};
    float alpha{};
    float fringe{};
    std::array<float, 4> color_key{};
    ImDrawListFlags flags{};
    ImTextureID texture{};
};

struct SharedPlotRenderCache::State {
    SharedTraceMesh mesh;
};

namespace {
constexpr auto vertex_index_capacity =
    static_cast<std::uint64_t>(std::numeric_limits<ImDrawIdx>::max()) + 1;

bool supports_vertex_offset(const ImDrawList& draw) {
    return sizeof(ImDrawIdx) != 2 || (draw.Flags & ImDrawListFlags_AllowVtxOffset) != 0;
}

bool can_submit_vertices(const ImDrawList& draw, std::uint64_t count) {
    if (supports_vertex_offset(draw)) return true;
    const auto current = static_cast<std::uint64_t>(draw._VtxCurrentIdx);
    // Render() asserts on _VtxCurrentIdx itself, so the final slot is never usable.
    return current < vertex_index_capacity && count <= vertex_index_capacity - 1 - current;
}

bool range_within(std::uint64_t offset, std::uint64_t count, int size) {
    if (size < 0) return false;
    const auto extent = static_cast<std::uint64_t>(size);
    return offset <= extent && count <= extent - offset;
}

bool capture_trace_mesh(SharedTraceMesh& mesh, const ImDrawList& draw,
    int first_vertex, int first_index, int first_command) {
    mesh.vertices.resize(0);
    mesh.indices.resize(0);
    mesh.commands.resize(0);
    mesh.command_vertex_counts.resize(0);
    mesh.valid = false;
    if (first_vertex < 0 || first_index < 0 || first_command < 0 ||
        first_vertex > draw.VtxBuffer.Size || first_index > draw.IdxBuffer.Size ||
        first_command > draw.CmdBuffer.Size)
        return false;

    const auto vertices = draw.VtxBuffer.Size - first_vertex;
    const auto indices = draw.IdxBuffer.Size - first_index;
    mesh.vertices.resize(vertices);
    mesh.indices.resize(indices);
    if (indices == 0) return false;

    if (vertices > 0)
        std::memcpy(mesh.vertices.Data, draw.VtxBuffer.Data + first_vertex, vertices * sizeof(ImDrawVert));
    std::memcpy(mesh.indices.Data, draw.IdxBuffer.Data + first_index, indices * sizeof(ImDrawIdx));
    for (int i = first_command; i < draw.CmdBuffer.Size; ++i) {
        const auto& source = draw.CmdBuffer[i];
        if (!range_within(source.IdxOffset, source.ElemCount, draw.IdxBuffer.Size) ||
            source.VtxOffset > static_cast<unsigned int>(draw.VtxBuffer.Size) ||
            source.UserCallback != nullptr)
            return false;

        const auto start = std::max<std::uint64_t>(first_index, source.IdxOffset);
        const auto end = static_cast<std::uint64_t>(source.IdxOffset) + source.ElemCount;
        if (start >= end) continue;

        auto minimum = std::numeric_limits<std::uint64_t>::max();
        auto maximum = std::uint64_t{};
        for (auto j = start; j < end; ++j) {
            const auto index = static_cast<int>(j - first_index);
            const auto vertex = static_cast<std::uint64_t>(source.VtxOffset) + mesh.indices[index];
            if (vertex < static_cast<std::uint64_t>(first_vertex) ||
                vertex >= static_cast<std::uint64_t>(draw.VtxBuffer.Size))
                return false;
            minimum = std::min(minimum, vertex);
            maximum = std::max(maximum, vertex);
        }

        const auto vertex_count = maximum - minimum + 1;
        if (vertex_count > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
            vertex_count >= static_cast<std::uint64_t>(std::numeric_limits<ImDrawIdx>::max()) + 1)
            return false;

        ImDrawCmd command;
        command.IdxOffset = static_cast<unsigned int>(start - first_index);
        command.ElemCount = static_cast<unsigned int>(end - start);
        command.VtxOffset = static_cast<unsigned int>(minimum - first_vertex);
        for (auto j = start; j < end; ++j) {
            const auto source_index = static_cast<int>(j - first_index);
            const auto vertex = static_cast<std::uint64_t>(source.VtxOffset) + mesh.indices[source_index];
            mesh.indices[source_index] = static_cast<ImDrawIdx>(vertex - minimum);
        }
        mesh.commands.push_back(command);
        mesh.command_vertex_counts.push_back(static_cast<int>(vertex_count));
    }
    if (mesh.commands.Size == 0) return false;
    return true;
}

bool append_trace_mesh(ImDrawList& draw, const SharedTraceMesh& mesh, float x, float y) {
    // The source commands share a texture and clip rect. Each splits the mesh
    // at an ImDrawIdx boundary, so PrimReserve can rebase it in the live list.
    if (mesh.commands.Size != mesh.command_vertex_counts.Size) return false;
    const auto index_limit = static_cast<std::uint64_t>(std::numeric_limits<ImDrawIdx>::max());
    const auto split_allowed = sizeof(ImDrawIdx) != 2 || (draw.Flags & ImDrawListFlags_AllowVtxOffset) != 0;
    auto base = static_cast<std::uint64_t>(draw._VtxCurrentIdx);
    auto vertex_total = static_cast<std::uint64_t>(draw.VtxBuffer.Size);
    auto index_total = static_cast<std::uint64_t>(draw.IdxBuffer.Size);

    for (int i = 0; i < mesh.commands.Size; ++i) {
        const auto& command = mesh.commands[i];
        if (command.ElemCount == 0) continue;
        const auto count = mesh.command_vertex_counts[i];
        if (count <= 0 || command.ElemCount > static_cast<unsigned int>(std::numeric_limits<int>::max()) ||
            command.VtxOffset > static_cast<unsigned int>(mesh.vertices.Size) ||
            !range_within(command.VtxOffset, count, mesh.vertices.Size) ||
            !range_within(command.IdxOffset, command.ElemCount, mesh.indices.Size))
            return false;

        const auto indices = mesh.indices.Data + command.IdxOffset;
        for (unsigned int j = 0; j < command.ElemCount; ++j)
            if (static_cast<std::uint64_t>(indices[j]) >= static_cast<std::uint64_t>(count)) return false;

        if (static_cast<std::uint64_t>(count) >= index_limit + 1) return false;
        // Without vertex offsets the draw list must end below the 16-bit index
        // limit, so equality has to be rejected rather than accepted.
        if (!split_allowed && base + static_cast<std::uint64_t>(count) >= index_limit + 1) return false;
        if (split_allowed && base + static_cast<std::uint64_t>(count) >= index_limit + 1) base = 0;
        if (base + static_cast<std::uint64_t>(count - 1) > index_limit) return false;
        base += static_cast<std::uint64_t>(count);
        vertex_total += static_cast<std::uint64_t>(count);
        index_total += command.ElemCount;
        if (vertex_total > static_cast<std::uint64_t>(std::numeric_limits<int>::max()) ||
            index_total > static_cast<std::uint64_t>(std::numeric_limits<int>::max()))
            return false;
    }

    for (int i = 0; i < mesh.commands.Size; ++i) {
        const auto& command = mesh.commands[i];
        if (command.ElemCount == 0) continue;
        const auto count = mesh.command_vertex_counts[i];
        draw.PrimReserve(static_cast<int>(command.ElemCount), count);
        const auto* source = mesh.vertices.Data + command.VtxOffset;
        for (int j = 0; j < count; ++j) {
            auto vertex = source[j];
            vertex.pos.x += x;
            vertex.pos.y += y;
            draw._VtxWritePtr[j] = vertex;
        }
        const auto* indices = mesh.indices.Data + command.IdxOffset;
        const auto base = draw._VtxCurrentIdx;
        if (base == 0) {
            std::memcpy(draw._IdxWritePtr, indices, command.ElemCount * sizeof(ImDrawIdx));
        } else {
            for (unsigned int j = 0; j < command.ElemCount; ++j) {
                const auto index = static_cast<std::uint64_t>(base) + indices[j];
                draw._IdxWritePtr[j] = static_cast<ImDrawIdx>(index);
            }
        }
        draw._VtxWritePtr += count;
        draw._VtxCurrentIdx += count;
        draw._IdxWritePtr += command.ElemCount;
    }
    return true;
}

// AddPolyline allocates its entire mesh through one PrimReserve call, so a
// submission may not reference more vertices than fit in one ImDrawIdx span.
// Mirror ImGui's vertex accounting to avoid splitting strokes that do fit.
struct PolylineBudget {
    std::uint64_t vertices_per_point;
    // Non-antialiased lines emit four vertices per segment, so a two-point
    // stroke has four vertices rather than eight.
    std::uint64_t omitted_vertices;
};

PolylineBudget polyline_budget(const ImDrawList& draw, float thickness) {
    if ((draw.Flags & ImDrawListFlags_AntiAliasedLines) == 0) return {4, 4};
    const auto effective = std::max(thickness, 1.0f);
    const auto integer_thickness = static_cast<int>(effective);
    const auto fractional_thickness = effective - static_cast<float>(integer_thickness);
    const bool textured = (draw.Flags & ImDrawListFlags_AntiAliasedLinesUseTex) != 0 &&
        integer_thickness < IM_DRAWLIST_TEX_LINES_WIDTH_MAX &&
        fractional_thickness <= 0.00001f && draw._FringeScale == 1.0f;
    if (textured) return {2, 0};
    return {thickness > draw._FringeScale ? std::uint64_t{4} : std::uint64_t{3}, 0};
}

std::uint64_t polyline_vertex_count(const PolylineBudget& budget, std::uint64_t points) {
    return budget.vertices_per_point * points - budget.omitted_vertices;
}

std::uint64_t polyline_point_limit(const PolylineBudget& budget, std::uint64_t vertices) {
    if (vertices < budget.vertices_per_point) return 0;
    return (vertices + budget.omitted_vertices) / budget.vertices_per_point;
}

bool add_trace_polyline(ImDrawList& draw, const std::vector<ImVec2>& points, ImU32 color, float stroke) {
    if (points.size() < 2) return true;
    const auto split_allowed = supports_vertex_offset(draw);
    const auto budget = polyline_budget(draw, stroke);
    // ImGui requires _VtxCurrentIdx to stay below 65,536 at Render(), so the
    // active span must exclude the final slot.
    const auto span_vertices = vertex_index_capacity - 1;
    const auto span_points = polyline_point_limit(budget, span_vertices);
    if (span_points < 2) return false;

    // A stroke that fits in one span must stay one AddPolyline call: splitting
    // at a bend replaces its joined corner with two butt ends. When VtxOffset
    // is available PrimReserve can rebase the whole stroke near the boundary.
    if (points.size() <= span_points) {
        if (split_allowed) {
            draw.AddPolyline(points.data(), static_cast<int>(points.size()), color,
                ImDrawFlags_None, stroke);
            return true;
        }
        const auto current = std::min(static_cast<std::uint64_t>(draw._VtxCurrentIdx), span_vertices);
        if (polyline_vertex_count(budget, points.size()) <= span_vertices - current) {
            draw.AddPolyline(points.data(), static_cast<int>(points.size()), color,
                ImDrawFlags_None, stroke);
            return true;
        }
    }

    for (auto begin = std::size_t{}; begin + 1 < points.size();) {
        std::uint64_t active_capacity = span_points;
        if (!split_allowed) {
            const auto current = std::min(static_cast<std::uint64_t>(draw._VtxCurrentIdx), span_vertices);
            active_capacity = polyline_point_limit(budget, span_vertices - current);
            // Without offsets there is no valid way to continue this trace in
            // a 16-bit list once the current span is exhausted.
            if (active_capacity < 2) return false;
        }
        const auto batch_limit = static_cast<std::size_t>(std::min(span_points, active_capacity));
        const auto end = std::min(points.size(), begin + batch_limit);
        draw.AddPolyline(points.data() + begin, static_cast<int>(end - begin), color,
            ImDrawFlags_None, stroke);
        if (end == points.size()) break;
        // Repeat the boundary point so adjacent submissions stay connected.
        begin = end - 1;
    }
    return true;
}

constexpr int trace_point_segments = 6;
constexpr auto trace_point_vertex_count = static_cast<std::uint64_t>(trace_point_segments * 2);
// A two-point antialiased stroke uses up to four vertices per point.
constexpr auto line_vertex_count = std::uint64_t{8};

// ImGui's rounded rectangles are tessellated adaptively through PathArcToFast,
// so a fixed vertex budget can undercount at high DPI. Mirror that sampling to
// reserve exactly what AddRect/AddRectFilled will emit.
std::uint64_t rounded_rect_path_points(ImDrawList& draw, ImVec2 from, ImVec2 to, float rounding) {
    if (rounding < 0.5f) return 4;
    // PathRect first clamps the radius to half of the shorter side.
    const auto limit = std::min(std::fabs(to.x - from.x), std::fabs(to.y - from.y)) * 0.5f - 1.0f;
    rounding = std::min(rounding, limit);
    if (rounding < 0.5f) return 4;
    const auto segments = draw._CalcCircleAutoSegmentCount(rounding);
    const auto step = std::clamp(IM_DRAWLIST_ARCFAST_SAMPLE_MAX / segments, 1,
        IM_DRAWLIST_ARCFAST_TABLE_SIZE / 4);
    const auto range = IM_DRAWLIST_ARCFAST_SAMPLE_MAX / 4;
    const auto samples = range / step + 1 + (range % step == 0 ? 0 : 1);
    return 4 * static_cast<std::uint64_t>(samples);
}

bool add_chart_rect_filled(ImDrawList& draw, ImVec2 from, ImVec2 to, ImU32 color, float rounding) {
    std::uint64_t vertices = 4;
    if (rounding >= 0.5f) {
        const auto points = rounded_rect_path_points(draw, from, to, rounding);
        vertices = (draw.Flags & ImDrawListFlags_AntiAliasedFill) != 0 ? points * 2 : points;
    }
    if (!can_submit_vertices(draw, vertices)) return false;
    draw.AddRectFilled(from, to, color, rounding);
    return true;
}

bool add_chart_rect(ImDrawList& draw, ImVec2 from, ImVec2 to, ImU32 color, float rounding) {
    const bool antialiased = (draw.Flags & ImDrawListFlags_AntiAliasedLines) != 0;
    const ImVec2 inner_from{from.x + 0.5f, from.y + 0.5f};
    const ImVec2 inner_to = antialiased ? ImVec2{to.x - 0.5f, to.y - 0.5f}
                                        : ImVec2{to.x - 0.49f, to.y - 0.49f};
    const auto points = rounded_rect_path_points(draw, inner_from, inner_to, rounding);
    // AddRect uses a one-pixel stroke: three vertices per point when the AA
    // fringe is texture-free, four when it is thick or non-antialiased.
    const auto vertices = points * ((antialiased && 1.0f <= draw._FringeScale) ? 3 : 4);
    if (!can_submit_vertices(draw, vertices)) return false;
    draw.AddRect(from, to, color, rounding);
    return true;
}

bool add_chart_circle(ImDrawList& draw, ImVec2 position, float radius, ImU32 color) {
    if (!can_submit_vertices(draw, trace_point_vertex_count)) return false;
    draw.AddCircleFilled(position, radius, color, trace_point_segments);
    return true;
}

bool add_trace_point(ImDrawList& draw, ImVec2 position, ImU32 color, float scale) {
    return add_chart_circle(draw, position, 1.8f * scale, color);
}

bool add_chart_line(ImDrawList& draw, ImVec2 from, ImVec2 to, ImU32 color, float thickness = 1.0f) {
    if (!can_submit_vertices(draw, line_vertex_count)) return false;
    draw.AddLine(from, to, color, thickness);
    return true;
}

bool add_chart_text(ImDrawList& draw, ImVec2 position, ImU32 color, const char* text) {
    const auto vertices = static_cast<std::uint64_t>(std::strlen(text)) * 4;
    if (!can_submit_vertices(draw, vertices)) return false;
    draw.AddText(position, color, text);
    return true;
}

void draw_live_traces(ImDrawList& draw, const SharedHistoryChart& chart, double now,
    double seconds, double pixels_per_second, float right, float bottom, float height,
    const theme::ChartColors& palette, float scale, SharedTraceMesh& mesh) {
    const int first_vertex = draw.VtxBuffer.Size;
    const int first_index = draw.IdxBuffer.Size;
    const int first_command = draw.CmdBuffer.Size - 1;

    std::vector<ImVec2> points;
    bool complete = true;
    for (const auto& line : chart.series) {
        const auto ink = ImGui::GetColorU32(shared_series_color(line.path, palette, line.current));
        if (line.last_observation < now - seconds || line.segments.empty()) continue;
        // Whole-pixel strokes use ImGui's baked antialiasing texture.
        const auto stroke = std::max(1.0f, std::round((line.current ? 1.6f : 1.0f) * scale));
        for (const auto& segment : line.segments) {
            if (segment.back().time.nanoseconds / 1e9 < now - seconds) continue;
            points.clear();
            for (const auto point : segment) {
                const ImVec2 pixel{right + static_cast<float>((point.time.nanoseconds / 1e9 - now) * pixels_per_second),
                    bottom - point.value * height / progress_limit};
                // Collapse horizontal edges only in the drawing mesh.
                if (points.size() >= 2 && pixel.y == points.back().y && pixel.y == points[points.size() - 2].y &&
                    pixel.x >= points.back().x && points.back().x >= points[points.size() - 2].x)
                    points.back() = pixel;
                else
                    points.push_back(pixel);
            }
            if (points.size() == 1) complete &= add_trace_point(draw, points.front(), ink, scale);
            else complete &= add_trace_polyline(draw, points, ink, stroke);
        }
    }
    const auto captured = capture_trace_mesh(mesh, draw, first_vertex, first_index, first_command);
    mesh.valid = complete && captured;
}

void draw_shared_traces(ImDrawList& draw, const SharedHistoryChart& chart, double now,
    double seconds, double pixels_per_second, float right, float bottom, float height,
    const theme::ChartColors& palette, float scale, SharedPlotRenderCache& cache) {
    const auto alpha = ImGui::GetStyle().Alpha;
    const std::array color_key{palette.background.x, palette.background.y, palette.background.z, palette.history_alpha};
    const auto texture = draw._CmdHeader.TextureId;
    const auto shared = ImGui::GetDrawListSharedData();
    auto& cached = cache.state;
    auto* cached_mesh = cached ? &cached->mesh : nullptr;
    if (!cached_mesh || !cached_mesh->valid || cached_mesh->chart != &chart ||
        cached_mesh->chart_revision != chart.revision || cached_mesh->sampled_at != chart.sampled_at ||
        cached_mesh->shared != shared || now < cached_mesh->anchor ||
        cached_mesh->pixels_per_second != pixels_per_second || cached_mesh->height != height ||
        cached_mesh->scale != scale || cached_mesh->alpha != alpha || cached_mesh->color_key != color_key ||
        cached_mesh->flags != draw.Flags || cached_mesh->texture != texture || cached_mesh->fringe != draw._FringeScale) {
        if (!cached_mesh || cached_mesh->shared != shared)
            cached = std::make_shared<SharedPlotRenderCache::State>();
        auto& mesh = cached->mesh;
        mesh.chart = &chart;
        mesh.shared = shared;
        mesh.chart_revision = chart.revision;
        mesh.sampled_at = chart.sampled_at;
        mesh.anchor = now;
        mesh.right = right;
        mesh.bottom = bottom;
        mesh.pixels_per_second = pixels_per_second;
        mesh.height = height;
        mesh.scale = scale;
        mesh.alpha = alpha;
        mesh.color_key = color_key;
        mesh.flags = draw.Flags;
        mesh.texture = texture;
        mesh.fringe = draw._FringeScale;
        draw_live_traces(draw, chart, now, seconds, pixels_per_second, right, bottom, height,
            palette, scale, mesh);
        return;
    }
    auto& mesh = *cached_mesh;
    if (!append_trace_mesh(draw, mesh,
            right - mesh.right + static_cast<float>((mesh.anchor - now) * pixels_per_second),
            bottom - mesh.bottom)) {
        // The warmed mesh no longer fits the remaining draw-list capacity. Draw
        // it live under the same guards so this frame still shows the trace,
        // and leave a truncated capture invalid so the next frame warms again.
        mesh.valid = false;
        mesh.anchor = now;
        mesh.right = right;
        mesh.bottom = bottom;
        draw_live_traces(draw, chart, now, seconds, pixels_per_second, right, bottom, height,
            palette, scale, mesh);
    }
}
} // namespace

ImVec4 shared_series_color(std::string_view path, const theme::ChartColors& palette, bool current) {
    const auto color = shared_series_chart_color(path,
        {palette.background.x, palette.background.y, palette.background.z, palette.background.w},
        palette.history_alpha, current);
    return {color.red, color.green, color.blue, color.alpha};
}

SharedPlotClick draw_shared_chart(const char* id, const SharedHistoryChart& chart, double now,
    double seconds, ImVec2 size, const theme::ChartColors& palette, float scale,
    SharedPlotRenderCache* cache) {
    SharedPlotRenderCache local_cache;
    auto& render_cache = cache ? *cache : local_cache;
    const auto origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, size);
    SharedPlotClick result{ImGui::IsItemClicked(), {}};
    if (!ImGui::IsItemVisible()) return result;
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 end{origin.x + size.x, origin.y + size.y};
    const float left = origin.x + 7 * scale, right = end.x - 7 * scale;
    const float top = origin.y + 6 * scale, bottom = end.y - (ImGui::GetFontSize() + 15 * scale);
    const float axis = end.y - ImGui::GetFontSize() - 2 * scale;
    const double pixels_per_second = (right - left) / seconds;
    const auto x_at = [&](MonotonicTime time) {
        return right + static_cast<float>((time.nanoseconds / 1e9 - now) * pixels_per_second);
    };
    const auto y_at = [&](float progress) { return bottom - progress * (bottom - top) / progress_limit; };
    add_chart_rect_filled(*draw, origin, end, ImGui::GetColorU32(palette.background), 4 * scale);
    add_chart_rect(*draw, origin, end, ImGui::GetColorU32(palette.border), 4 * scale);
    draw->PushClipRect(ImVec2(left, top), ImVec2(right, axis), true);
    const float goal = y_at(1);
    add_chart_line(*draw, ImVec2(left, goal), ImVec2(right, goal), ImGui::GetColorU32(palette.target));
    add_chart_line(*draw, ImVec2(left, bottom), ImVec2(right, bottom), ImGui::GetColorU32(palette.grid));

    const bool hovered = ImGui::IsItemHovered();
    const auto mouse = ImGui::GetIO().MousePos;
    float nearest = 144 * scale * scale;
    std::string_view hovered_path;
    const auto hit = [&](ImVec2 a, ImVec2 b, std::string_view path) {
        if (!hovered || std::max(a.x, b.x) < left || std::min(a.x, b.x) > right) return;
        const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
        const float t = length > 0 ? std::clamp(((mouse.x - a.x) * dx + (mouse.y - a.y) * dy) / length, 0.0f, 1.0f) : 0;
        const float x = mouse.x - a.x - t * dx, y = mouse.y - a.y - t * dy;
        const float distance = x * x + y * y;
        if (distance <= nearest) { nearest = distance; hovered_path = path; }
    };
    const bool matching_window = chart.seconds == seconds;
    if (matching_window)
        draw_shared_traces(*draw, chart, now, seconds, pixels_per_second, right, bottom, bottom - top,
            palette, scale, render_cache);
    for (std::size_t i = 0; i < chart.series.size(); ++i) {
        const auto& line = chart.series[i];
        if (!matching_window || line.last_observation < now - seconds) continue;
        if (result.path.empty() || line.current) result.path = line.path;
        if (hovered) for (const auto& segment : line.segments) {
            if (x_at(segment.back().time) < std::max(left, mouse.x - 12 * scale) ||
                x_at(segment.front().time) > std::min(right, mouse.x + 12 * scale)) continue;
            ImVec2 previous{x_at(segment.front().time), y_at(segment.front().value)};
            for (const auto point : segment) {
                const ImVec2 pixel{x_at(point.time), y_at(point.value)};
                hit(previous, pixel, line.path);
                previous = pixel;
            }
        }
        if (line.states.empty()) continue;
        const auto ink = ImGui::GetColorU32(shared_series_color(line.path, palette, line.current));
        for (const auto state : line.states) {
            const auto x = x_at(state.time);
            if (x < left || x > right) continue;
            const ImVec2 pixel{x, bottom + (state.value == 1 ? 3 : 8) * scale};
            hit(pixel, pixel, line.path);
            if (state.value == 1) add_chart_circle(*draw, pixel, 2 * scale, ink);
            else add_chart_line(*draw, ImVec2(x - 2 * scale, pixel.y),
                ImVec2(x + 2 * scale, pixel.y), ink, scale);
        }
    }
    if (matching_window) for (const auto& marker : chart.markers) {
        const float x = x_at(marker.time);
        if (x < left || x > right) continue;
        const bool timer = marker.kind == SharedMarkerKind::timer_reset;
        auto color = marker.kind == SharedMarkerKind::error ? palette.error :
            marker.kind == SharedMarkerKind::transition ? palette.transition : palette.reset;
        add_chart_line(*draw, ImVec2(x, top), ImVec2(x, bottom), ImGui::GetColorU32(color),
            (timer ? 2 : 1) * scale);
    }
    draw->PopClipRect();
    const auto label_color = ImGui::GetColorU32(palette.axis_text);
    const auto time_label = "-" + std::to_string(static_cast<int>(seconds)) + " s";
    add_chart_text(*draw, ImVec2(left, axis), label_color, time_label.c_str());
    add_chart_text(*draw, ImVec2(right - ImGui::CalcTextSize("now").x, axis), label_color, "now");
    add_chart_text(*draw, ImVec2(right - ImGui::CalcTextSize("100%").x, goal - ImGui::GetFontSize()),
        label_color, "100%");
    if (result.path.empty() && (!matching_window || chart.markers.empty())) {
        const float message_y = (goal + bottom - ImGui::GetFontSize()) * 0.5f;
        add_chart_text(*draw, ImVec2(left + 8 * scale, message_y), label_color, "No recent history");
    }
    if (hovered) {
        if (!hovered_path.empty()) {
            result.path = hovered_path;
            ImGui::SetTooltip("%.*s\nClick to inspect", static_cast<int>(hovered_path.size()), hovered_path.data());
        } else ImGui::SetTooltip("100%% = target. Dots/dashes below = true/false.\n"
                                 "Orange: reset | Red: error | Green: transition\nClick to inspect");
    }
    return result;
}

bool draw_history_plot(const char* id, const ConditionDiagnosticsNode& condition,
    const HistoryPlots& history, double now, double seconds, float height,
    const theme::ChartColors& palette, bool detail, bool state, PlotViewport* viewport) {
    if (!ImGui::IsRectVisible(ImVec2(ImGui::GetContentRegionAvail().x, height))) {
        ImGui::Dummy(ImVec2(0, height));
        return false;
    }
    PlotViewport fallback;
    auto& view = viewport ? *viewport : fallback;
    if (detail) view_controls(id, view, now, seconds);
    const double origin = detail && !view.follow ? view.anchor : now;
    bool clicked = false;
    if (detail) ImGui::PushID(static_cast<int>(view.revision));
    const auto flags = detail ? ImPlotFlags_NoMenus : ImPlotFlags_CanvasOnly | ImPlotFlags_NoInputs;
    if (ImPlot::BeginPlot(id, ImVec2(-1, height), flags)) {
        const auto axis_flags = detail ? ImPlotAxisFlags_None : ImPlotAxisFlags_NoDecorations | ImPlotAxisFlags_Lock;
        ImPlot::SetupAxes(detail ? (view.follow ? "Time (seconds ago)" : "Time (s from paused view)") : nullptr,
                          detail ? (state ? "result" : condition.measurement.unit.c_str()) : nullptr,
                          axis_flags, axis_flags);
        if (detail) ImPlot::SetupAxisLinks(ImAxis_X1, &view.x_min, &view.x_max);
        else ImPlot::SetupAxisLimits(ImAxis_X1, -seconds, 0, ImPlotCond_Always);
        double minimum = state ? 0.0 : std::min(0.0, condition.measurement.target.value_or(0.0));
        double maximum = state ? 1.0 : std::max(0.0, condition.measurement.target.value_or(1.0));
        const auto found = history.find(condition.path);
        if (found != history.end() && !state)
            for (std::size_t i = 0; i < found->second.values.size(); ++i)
                if (found->second.times[i] >= origin - seconds) {
                    minimum = std::min(minimum, found->second.values[i]);
                    maximum = std::max(maximum, found->second.values[i]);
                }
        if (condition.measurement.unit == "score") maximum = std::max(1.0, maximum);
        const double range = maximum > minimum ? maximum - minimum : 1.0;
        ImPlot::SetupAxisLimits(ImAxis_Y1, minimum - 0.05 * range,
                                maximum + 0.1 * range, detail ? ImPlotCond_Once : ImPlotCond_Always);
        if (found != history.end()) {
            series(state ? "Result" : "Value", found->second, origin, state || condition.measurement.stairs, state, palette.trace);
            markers("Reset", found->second.resets, origin, palette.reset);
            markers("Transition", found->second.transitions, origin, palette.transition);
            markers("Error", found->second.errors, origin, palette.error);
        }
        if (condition.measurement.target && !state) {
            const double target = *condition.measurement.target;
            ImPlot::SetNextLineStyle(palette.target, 1.0f);
            ImPlot::PlotInfLines("Target", &target, 1, ImPlotInfLinesFlags_Horizontal);
        }
        clicked = finish_interaction(detail ? &view : nullptr, origin);
        ImPlot::EndPlot();
    }
    if (detail) ImGui::PopID();
    return clicked;
}

bool draw_detector_comparison(const std::vector<const ConditionDiagnosticsNode*>& conditions,
    const HistoryPlots& history, double now, double seconds, float height, const theme::ChartColors& palette, PlotViewport* viewport) {
    if (!viewport && !ImGui::IsRectVisible(ImVec2(ImGui::GetContentRegionAvail().x, height))) {
        ImGui::Dummy(ImVec2(0, height));
        return false;
    }
    if (viewport) view_controls("comparison", *viewport, now, seconds);
    const double origin = viewport && !viewport->follow ? viewport->anchor : now;
    bool clicked = false;
    if (viewport) ImGui::PushID(static_cast<int>(viewport->revision));
    if (ImPlot::BeginPlot("##detector_comparison", ImVec2(-1, height), viewport ? ImPlotFlags_NoMenus : ImPlotFlags_NoInputs | ImPlotFlags_NoMenus)) {
        ImPlot::SetupAxes(viewport && !viewport->follow ? "Time (s from paused view)" : "Time (seconds ago)", "score", viewport ? ImPlotAxisFlags_None : ImPlotAxisFlags_Lock, viewport ? ImPlotAxisFlags_None : ImPlotAxisFlags_Lock);
        if (viewport) ImPlot::SetupAxisLinks(ImAxis_X1, &viewport->x_min, &viewport->x_max);
        else ImPlot::SetupAxisLimits(ImAxis_X1, -seconds, 0, ImPlotCond_Always);
        double minimum = 0, maximum = 1;
        for (const auto* condition : conditions) {
            minimum = std::min(minimum, condition->minimum_score.value_or(0));
            maximum = std::max(maximum, condition->minimum_score.value_or(1));
        }
        ImPlot::SetupAxisLimits(ImAxis_Y1, minimum - 0.05, maximum + 0.1, viewport ? ImPlotCond_Once : ImPlotCond_Always);
        for (const auto* condition : conditions) {
            const auto found = history.find(condition->path);
            if (found == history.end()) continue;
            const auto label = condition->path + " (" + condition->detector_type + ")";
            const auto color = shared_series_color(condition->path, palette);
            series(label.c_str(), found->second, origin, false, false, color);
            if (condition->minimum_score) {
                const auto target_label = condition->path + " target";
                const double target = *condition->minimum_score;
                ImPlot::SetNextLineStyle(color, 1.0f);
                ImPlot::PlotInfLines(target_label.c_str(), &target, 1, ImPlotInfLinesFlags_Horizontal);
            }
        }
        clicked = finish_interaction(viewport, origin);
        ImPlot::EndPlot();
    }
    if (viewport) ImGui::PopID();
    return clicked;
}
} // namespace divergencesplitter::ui
