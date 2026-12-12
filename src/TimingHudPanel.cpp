// SPDX-License-Identifier: BSD-3-Clause
// Panel layout and software rasterizer adapted from Model2EmuEx Libretro.
#include "TimingHud.h"
#include "SamsungFrontPanel.h"
#include "TimingHudPanel.h"
#include <imgui_impl_opengl3.h>
#ifndef NUANCE_GLES
#include "gl_headers.h"
#include <imgui_impl_opengl2.h>
#endif
#include <span>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace TimingHud {
namespace {

ImGuiContext* context = nullptr;
enum class Renderer { None, Legacy, Modern };
Renderer renderer = Renderer::None;
ImFont* fonts[4]{};

void prepare(unsigned height)
{
    if (context) {
        ImGui::SetCurrentContext(context);
        return;
    }
    IMGUI_CHECKVERSION();
    context = ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    // Nuance has one fixed framebuffer height per build.
    const float scale = std::max(1.0f, height / 384.0f);
    for (unsigned i = 0; i < 4; ++i) {
        ImFontConfig cfg;
        cfg.SizePixels = (11 + i) * scale;
        fonts[i] = io.Fonts->AddFontDefault(&cfg);
    }
}
constexpr float kBaseHeight = 384.0f;
constexpr float kPanelMargin = 8.0f;

void coloured_value(const char* label, float value, float warning, float critical,
                    const char* suffix)
{
    const ImVec4 colour = value >= critical ? ImVec4(1.0f, 0.3f, 0.3f, 1.0f)
        : value >= warning ? ImVec4(1.0f, 1.0f, 0.0f, 1.0f)
        : ImVec4(0.4f, 1.0f, 0.4f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::Text("%-12s: %5.1f %s", label, static_cast<double>(value), suffix);
    ImGui::PopStyleColor();
}

std::uint32_t blend_xrgb(std::uint32_t destination, float red, float green,
                         float blue, float alpha)
{
    alpha = std::clamp(alpha, 0.0f, 1.0f);
    const float inverse = 1.0f - alpha;
    const auto channel = [inverse, alpha](unsigned current, float source) {
        return static_cast<unsigned>(std::clamp(
            std::lround(current * inverse + source * 255.0f * alpha), 0l, 255l));
    };
    const unsigned r = channel((destination >> 16) & 0xffu, red);
    const unsigned g = channel((destination >> 8) & 0xffu, green);
    const unsigned b = channel(destination & 0xffu, blue);
    return (r << 16) | (g << 8) | b;
}

void rasterize_triangle(std::span<std::uint32_t> frame, unsigned width, unsigned height,
                        const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c,
                        const ImVec4& clip, const unsigned char* texture,
                        int texture_width, int texture_height)
{
    const float area = (b.pos.x - a.pos.x) * (c.pos.y - a.pos.y)
                     - (b.pos.y - a.pos.y) * (c.pos.x - a.pos.x);
    if (std::abs(area) < 0.0001f) return;
    const float inverse_area = 1.0f / area;
    const int min_x = std::max(0, static_cast<int>(std::floor(std::max(
        clip.x, std::min({a.pos.x, b.pos.x, c.pos.x})))));
    const int min_y = std::max(0, static_cast<int>(std::floor(std::max(
        clip.y, std::min({a.pos.y, b.pos.y, c.pos.y})))));
    const int max_x = std::min(static_cast<int>(width), static_cast<int>(std::ceil(std::min(
        clip.z, std::max({a.pos.x, b.pos.x, c.pos.x})))));
    const int max_y = std::min(static_cast<int>(height), static_cast<int>(std::ceil(std::min(
        clip.w, std::max({a.pos.y, b.pos.y, c.pos.y})))));

    for (int y = min_y; y < max_y; ++y) {
        for (int x = min_x; x < max_x; ++x) {
            const float px = static_cast<float>(x) + 0.5f;
            const float py = static_cast<float>(y) + 0.5f;
            const float wa = ((b.pos.x - px) * (c.pos.y - py)
                            - (b.pos.y - py) * (c.pos.x - px)) * inverse_area;
            const float wb = ((c.pos.x - px) * (a.pos.y - py)
                            - (c.pos.y - py) * (a.pos.x - px)) * inverse_area;
            const float wc = 1.0f - wa - wb;
            if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;

            const float u = wa * a.uv.x + wb * b.uv.x + wc * c.uv.x;
            const float v = wa * a.uv.y + wb * b.uv.y + wc * c.uv.y;
            const int tx = std::clamp(static_cast<int>(u * texture_width), 0,
                                      texture_width - 1);
            const int ty = std::clamp(static_cast<int>(v * texture_height), 0,
                                      texture_height - 1);
            const unsigned char* texel = texture + (ty * texture_width + tx) * 4;
            const auto component = [wa, wb, wc](ImU32 ca, ImU32 cb, ImU32 cc,
                                                unsigned shift) {
                return (wa * static_cast<float>((ca >> shift) & 0xffu)
                      + wb * static_cast<float>((cb >> shift) & 0xffu)
                      + wc * static_cast<float>((cc >> shift) & 0xffu)) / 255.0f;
            };
            const float red = component(a.col, b.col, c.col, IM_COL32_R_SHIFT)
                            * static_cast<float>(texel[0]) / 255.0f;
            const float green = component(a.col, b.col, c.col, IM_COL32_G_SHIFT)
                              * static_cast<float>(texel[1]) / 255.0f;
            const float blue = component(a.col, b.col, c.col, IM_COL32_B_SHIFT)
                             * static_cast<float>(texel[2]) / 255.0f;
            const float alpha = component(a.col, b.col, c.col, IM_COL32_A_SHIFT)
                              * static_cast<float>(texel[3]) / 255.0f;
            auto& pixel = frame[static_cast<std::size_t>(y) * width + x];
            pixel = blend_xrgb(pixel, red, green, blue, alpha);
        }
    }
}


void drawTiming(const Metrics& data, float layout_scale)
{
    ImGui::PushFont(fonts[data.font_pixels - 11]);
    ImGui::SetNextWindowPos(
        ImVec2(kPanelMargin * layout_scale, kPanelMargin * layout_scale),
        ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.55f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(8.0f * layout_scale, 8.0f * layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(8.0f * layout_scale, 4.0f * layout_scale));
    ImGui::Begin("##timings", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus |
        ImGuiWindowFlags_AlwaysAutoResize);

    ImGui::Text("Nuance Timing (%.3f Hz)", data.target);
    ImGui::Separator();
    ImGui::Text("61-frame averages");
    coloured_value("Machine", data.machine_ms, 12.0f, 17.0f, "ms");
    coloured_value("Video", data.video_ms, 12.0f, 17.0f, "ms");
    coloured_value("Audio", data.audio_ms, 4.0f, 8.0f, "ms");
    // Frontend submission can wait for sync; it is not synthesis overload.
    ImGui::Text("Audio Submit: %5.1f ms", static_cast<double>(data.audio_submit_ms));
    coloured_value("retro_run", data.run_ms, 16.0f, 20.0f, "ms");
    coloured_value("Worst", data.worst_ms, 20.0f, 34.0f, "ms");
    ImGui::Text("Actual      : %5.1f FPS", static_cast<double>(data.actual_fps));
    ImGui::Text("Engine cap  : %5.1f FPS", static_cast<double>(data.engine_cap_fps));
    ImGui::Text("Callback cap: %5.1f FPS", static_cast<double>(data.callback_cap_fps));
    ImGui::Separator();
    ImGui::Text("Output      : %5.1f fields/s", data.output);
    ImGui::Text("Speed       : %5.1f %%", data.output * 100.0 / data.target);
    ImGui::Text("Repeats     : %5.1f /s", data.repeats);
    if (data.game_fps >= 0)
        ImGui::Text("Game        : %5.1f FPS", data.game_fps);
    else
        ImGui::TextUnformatted("Game        :    -- FPS");
    ImGui::End();
    ImGui::PopStyleVar(2);
    ImGui::PopFont();
}

ImDrawData* build(const Metrics& data, unsigned width, unsigned height, const SamsungFrontPanel* panel)
{
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));
    io.DeltaTime = static_cast<float>(1.0 / (data.target > 0 ? data.target : 60.0));
    const float layout_scale = std::max(1.0f, height / kBaseHeight);
    ImGui::NewFrame();
    if (panel) panel->Draw(width, height);
    if (data.valid && data.font_pixels) drawTiming(data, layout_scale);
    ImGui::Render();
    return ImGui::GetDrawData();
}
}  // namespace

void DrawSoftware(uint32_t* frame, unsigned width, unsigned height, const SamsungFrontPanel* panel)
{
    const auto& data = CurrentMetrics();
    if (!panel && !data.valid) return;
    prepare(height);
    unsigned char* pixels = nullptr;
    int texture_width = 0, texture_height = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &texture_width, &texture_height);
    ImDrawData* draw_data = build(data, width, height, panel);

    for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index) {
        const ImDrawList* list = draw_data->CmdLists[list_index];
        for (const ImDrawCmd& command : list->CmdBuffer) {
            if (command.UserCallback)
                continue;
            for (unsigned index = 0; index + 2 < command.ElemCount; index += 3) {
                const auto vertex = [&](unsigned offset) -> const ImDrawVert& {
                    const ImDrawIdx i = list->IdxBuffer[command.IdxOffset + index + offset];
                    return list->VtxBuffer[command.VtxOffset + i];
                };
                rasterize_triangle({frame, static_cast<size_t>(width) * height}, width, height, vertex(0), vertex(1), vertex(2),
                                   command.ClipRect, pixels, texture_width, texture_height);
            }
        }
    }
}


void DrawGL(unsigned width, unsigned height, bool coreProfile, const SamsungFrontPanel* panel)
{
    const auto& data = CurrentMetrics();
    if (!panel && !data.valid) return;
    prepare(height);
#ifndef NUANCE_GLES
    if (!coreProfile) {
        if (renderer == Renderer::None) {
            if (!ImGui_ImplOpenGL2_Init()) return;
            renderer = Renderer::Legacy;
        }
        // The GL2 backend draws with fixed-function client arrays. Preserve
        // the game's GL2.1 shader, texture units and buffer bindings.
        GLint program, buffers[2], units;
        glGetIntegerv(GL_CURRENT_PROGRAM, &program);
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &buffers[0]);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &buffers[1]);
        glPushAttrib(GL_TEXTURE_BIT);
        glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT | GL_CLIENT_PIXEL_STORE_BIT);
        glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units);
        for (GLint i = 1; i < units; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glDisable(GL_TEXTURE_2D);
        }
        glActiveTexture(GL_TEXTURE0);
        glClientActiveTexture(GL_TEXTURE0);
        glUseProgram(0);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        ImGui_ImplOpenGL2_NewFrame();
        ImGui_ImplOpenGL2_RenderDrawData(build(data, width, height, panel));
        glPopClientAttrib();
        glPopAttrib();
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        glUseProgram(program);
        return;
    }
    const char* dialect = "#version 150";
#else
    const char* dialect = "#version 300 es";
#endif
    if (renderer == Renderer::None) {
        if (!ImGui_ImplOpenGL3_Init(dialect)) return;
        renderer = Renderer::Modern;
    }
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplOpenGL3_RenderDrawData(build(data, width, height, panel));
}

static void releaseRenderer(bool contextLost)
{
    if (renderer == Renderer::None) return;
    ImGui::SetCurrentContext(context);
#ifndef NUANCE_GLES
    if (renderer == Renderer::Legacy)
        ImGui_ImplOpenGL2_Shutdown(contextLost);
    else
#endif
        ImGui_ImplOpenGL3_Shutdown(contextLost);
    renderer = Renderer::None;
}

void DestroyContext() { releaseRenderer(false); }
// RetroArch may replace a lost context without a preceding destroy callback.
void ResetContext() { releaseRenderer(true); }

void Shutdown()
{
    ResetContext();
    if (context) ImGui::DestroyContext(context);
    context = nullptr;
    Configure("disabled");
}
}
