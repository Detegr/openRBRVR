#include "DebugOverlay.hpp"
#include "Dx.hpp"
#include "Font.hpp"
#include "OpenXR.hpp"
#include "Version.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <imgui.h>
#include <backends/imgui_impl_dx9.h>

// Compilation unit global variables
namespace g {
    constexpr std::chrono::seconds history_duration { 20 };
    constexpr ImVec4 accent { 0.70f, 0.168f, 0.168f, 1.0f };
    constexpr ImVec4 cpu_color { 0.66f, 0.82f, 1.0f, 1.0f };
    constexpr ImVec4 gpu_color { 1.0f, 0.47f, 0.47f, 1.0f };

    struct FrameSample {
        std::chrono::steady_clock::time_point sampled_at;
        float cpu_ms;
        float gpu_ms;
    };

    static ImGuiContext* context;
    static std::deque<FrameSample> history;
    static FrameTimingInfo last_frame_timing {};
    static FrameSample latest {};
    static uint32_t total_misrepresented_frames;
    static uint32_t total_dropped_frames;
}

namespace debug_overlay {
    static float ui_scale()
    {
        return ImGui::GetIO().DisplaySize.y / 768.0f;
    }

    static void draw_graph()
    {
        const float scale = ui_scale();
        ImGui::TextColored(g::cpu_color, "CPU");
        ImGui::SameLine(0, 24.0f * scale);
        ImGui::TextColored(g::gpu_color, "GPU");

        const auto start = ImGui::GetCursorScreenPos();
        const ImVec2 size { ImGui::GetContentRegionAvail().x, 84.0f * scale };
        ImGui::Dummy(size);
        auto* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(start, { start.x + size.x, start.y + size.y }, ImGui::GetColorU32(ImGuiCol_FrameBg));

        constexpr float min_scale_ms = 12.0f;
        float max_ms = min_scale_ms;
        for (const auto& sample : g::history) {
            max_ms = std::max({ max_ms, sample.cpu_ms, sample.gpu_ms });
        }
        if (max_ms > min_scale_ms) {
            max_ms = std::ceil(max_ms / 5.0f) * 5.0f;
        }
        for (const float tick_ms : { 0.0f, 5.0f, 10.0f, 15.0f }) {
            if (tick_ms > max_ms) continue;
            const float y = start.y + size.y * (1.0f - tick_ms / max_ms);
            draw->AddLine({ start.x, y }, { start.x + size.x, y }, ImGui::GetColorU32(ImGuiCol_Separator));
            const float label_size = ImGui::GetFontSize() * 0.7f;
            draw->AddText(ImGui::GetFont(), label_size, { start.x + 3.0f * scale, y - label_size }, ImGui::GetColorU32(ImGuiCol_TextDisabled), std::format("{:.0f}ms", tick_ms).c_str());
        }

        const auto window_start = g::latest.sampled_at - g::history_duration;
        const auto point = [&](const g::FrameSample& sample, float ms) -> ImVec2 {
            const auto elapsed = std::chrono::duration<float>(sample.sampled_at - window_start);
            const float column = elapsed / g::history_duration;
            return { start.x + size.x * column, start.y + size.y * (1.0f - ms / max_ms) };
        };

        int previous_gpu_index = -1;
        const auto sample_count = static_cast<int>(g::history.size());
        for (int i = 0; i < sample_count; ++i) {
            const auto& curr = g::history[i];
            if (i > 0) {
                const auto& prev = g::history[i - 1];
                draw->AddLine(point(prev, prev.cpu_ms), point(curr, curr.cpu_ms), ImGui::GetColorU32(g::cpu_color), 2.0f);
            }
            if (curr.gpu_ms > 0) {
                if (previous_gpu_index >= 0) {
                    const auto& prev = g::history[previous_gpu_index];
                    draw->AddLine(point(prev, prev.gpu_ms), point(curr, curr.gpu_ms), ImGui::GetColorU32(g::gpu_color), 2.0f);
                }
                previous_gpu_index = i;
            }
        }
        ImGui::TextDisabled("Last %d seconds (0-%.0f ms)", static_cast<int>(g::history_duration.count()), max_ms);
    }

    static void draw_details()
    {
        const auto runtime = g::vr->get_runtime_type();
        ImGui::Text("openRBRVR %s", VERSION_STR);
        ImGui::TextUnformatted(g::dxvk_version.c_str());
        ImGui::Text("VR runtime: %s", runtime == OPENVR ? "OpenVR (SteamVR)" : "OpenXR");

        if (runtime == OPENVR) {
            ImGui::TextWrapped("CPU: render time: %.2fms, present: %.2fms, waitforpresent: %.2fms",
                g::latest.cpu_ms, g::last_frame_timing.cpu_present_call, g::last_frame_timing.cpu_wait_for_present);
            ImGui::TextWrapped("GPU: presubmit %.2fms, postSubmit: %.2fms, total: %.2fms",
                g::last_frame_timing.gpu_pre_submit, g::last_frame_timing.gpu_post_submit, g::last_frame_timing.gpu_total);
            ImGui::TextWrapped("Compositor: CPU: %.2fms, GPU: %.2fms, submit: %.2fms",
                g::last_frame_timing.compositor_cpu, g::last_frame_timing.compositor_gpu, g::last_frame_timing.compositor_submit_frame);
            ImGui::TextWrapped("Total mispresented frames: %u, Total dropped frames: %u, Reprojection flags: %X",
                g::total_misrepresented_frames, g::total_dropped_frames, g::last_frame_timing.reprojection_flags);
        } else {
            ImGui::Text("CPU: render time: %.2fms", g::latest.cpu_ms);
            ImGui::Text("GPU: render time: %.2fms", g::latest.gpu_ms);
        }

        ImGui::Text("Mods: %s", rbrhud::is_loaded() ? "RBRHUD" : "");
        ImGui::Text("Render context: %s", g::vr->get_current_render_context_name().c_str());
        const auto& [lw, lh] = g::vr->get_render_resolution(LeftEye);
        const auto& [rw, rh] = g::vr->get_render_resolution(RightEye);
        ImGui::TextWrapped("Render resolution: %ux%u (left), %ux%u (right)", lw, lh, rw, rh);
        const auto msaa = static_cast<int>(g::vr->get_current_render_context()->msaa);
        if (g::vr->is_using_quad_view_rendering()) {
            const auto& [flw, flh] = g::vr->get_render_resolution(FocusLeft);
            const auto& [frw, frh] = g::vr->get_render_resolution(FocusRight);
            ImGui::TextWrapped("                         %ux%u (focus left), %ux%u (focus right)", flw, flh, frw, frh);
            const auto native_quad_views = static_cast<OpenXR*>(g::vr)->native_quad_views;
            ImGui::TextWrapped("%soveated rendering %s", native_quad_views ? "Native F" : "F",
                native_quad_views ? "" : "via Quad-Views-Foveated OpenXR layer");
            ImGui::Text("Anti-aliasing: %dx, peripheral: %dx", msaa, static_cast<int>(g::cfg.peripheral_msaa));
        } else {
            ImGui::Text("Anti-aliasing: %dx", msaa);
        }

        if (dx::multiview_rendering_enabled()) {
            ImGui::TextUnformatted("Multiview rendering");
            if (g::failed_multiview_base_game_shaders > 0) {
                ImGui::Text("  Failed base game shaders: %d", g::failed_multiview_base_game_shaders);
            }
            if (g::failed_multiview_external_shaders > 0) {
                ImGui::Text("  Failed external shaders: %d", g::failed_multiview_external_shaders);
            }
        }
        ImGui::Text("Anisotropic filtering: %dx", g::cfg.anisotropy);
        ImGui::Text("Current stage ID: %u", rbr::get_current_stage_id());

    }

    void sample(float cpu_ms, const FrameTimingInfo& timing)
    {
        g::last_frame_timing = timing;
        g::latest.sampled_at = std::chrono::steady_clock::now();
        g::latest.cpu_ms = cpu_ms;

        const float gpu_ms = g::vr->get_runtime_type() == OPENVR ? g::last_frame_timing.gpu_total : g::last_frame_timing.gpu_total * 1000.0f;
        if (gpu_ms > 0.0f) {
            g::latest.gpu_ms = gpu_ms;
        }

        g::total_misrepresented_frames += g::last_frame_timing.mispresented_frames;
        g::total_dropped_frames += g::last_frame_timing.dropped_frames;

        const auto window_start = g::latest.sampled_at - g::history_duration;
        while (!g::history.empty() && g::history.front().sampled_at < window_start) {
            g::history.pop_front();
        }

        g::history.push_back({ g::latest.sampled_at, cpu_ms, gpu_ms });
    }

    void draw()
    {
        const bool fps_only = g::cfg.debug_mode == 1;
        const bool fps_and_graph = g::cfg.debug_mode == 2;
        if (fps_only && (g::fps <= 0 || g::target_fps <= 0)) {
            return;
        }

        IDirect3DSurface9* target;
        if (g::d3d_dev->GetRenderTarget(0, &target) != D3D_OK) {
            return;
        }
        D3DSURFACE_DESC desc;
        const auto result = target->GetDesc(&desc);
        target->Release();
        if (result != D3D_OK || g::d3d_dev->BeginScene() != D3D_OK) {
            return;
        }

        auto* previous = ImGui::GetCurrentContext();
        if (!g::context) {
            IMGUI_CHECKVERSION();
            g::context = ImGui::CreateContext();
            ImGui::SetCurrentContext(g::context);
            ImGui::StyleColorsDark();
            auto& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            io.ConfigFlags = ImGuiConfigFlags_NoMouse;
            ImFontConfig font_config;
            font_config.FontDataOwnedByAtlas = false;
            io.Fonts->AddFontFromMemoryTTF(debug_overlay_font, sizeof(debug_overlay_font), 18.0f, &font_config);
            ImGui_ImplDX9_Init(g::d3d_dev);
        }

        ImGui::SetCurrentContext(g::context);
        auto& io = ImGui::GetIO();
        io.DisplaySize = { float(desc.Width), float(desc.Height) };
        io.FontGlobalScale = float(desc.Height) / 768.0f;
        const float scale = ui_scale();
        if (io.Fonts->TexID || ImGui_ImplDX9_CreateDeviceObjects()) {
            ImGui::NewFrame();
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
            ImGui::SetNextWindowPos({ 8.0f * scale, 8.0f * scale }, ImGuiCond_Always);
            ImGui::SetNextWindowBgAlpha(0.0f);

            if (!fps_only && !fps_and_graph) {
                ImGui::PushStyleVarY(ImGuiStyleVar_WindowPadding, ImGui::GetStyle().WindowPadding.x * 2.0f * scale);
                ImGui::SetNextWindowSize({ std::min(600.0f * scale, io.DisplaySize.x - 16.0f * scale), 0.0f });
            }

            constexpr auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize
                | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings;
            if (ImGui::Begin("openRBRVR", nullptr, flags)) {
                if (fps_only) {
                    const float budget_ms = 1000.0f / float(g::target_fps);
                    ImVec4 color { 1.0f, 0.6f, 0.0f, 1.0f };
                    if (std::max(g::latest.cpu_ms, g::latest.gpu_ms) < budget_ms * 0.7f) {
                        color = { 0.7f, 1.0f, 0.0f, 1.0f };
                    } else if (g::fps < g::target_fps - 1) {
                        color = { 1.0f, 0.0f, 0.0f, 1.0f };
                    }
                    ImGui::TextColored(color, "%d", g::fps);
                } else if (!fps_and_graph) {
                    draw_details();
                }
            }

            ImGui::End();
            if (!fps_only) {
                ImGui::SetNextWindowPos({ io.DisplaySize.x - 330.0f * scale, io.DisplaySize.y - 130.0f * scale }, ImGuiCond_Always);
                ImGui::SetNextWindowSize({ 322.0f * scale, 122.0f * scale }, ImGuiCond_Always);
                ImGui::SetNextWindowBgAlpha(0.45f);
                if (ImGui::Begin("Frame time graph", nullptr, flags | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) draw_graph();
                ImGui::End();
            }
            ImGui::PopStyleVar(fps_only ? 1 : 2);
            ImGui::Render();
            ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
        }

        ImGui::SetCurrentContext(previous);
        g::d3d_dev->EndScene();
    }

    void shutdown()
    {
        if (g::context) {
            auto* previous = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(g::context);
            ImGui_ImplDX9_Shutdown();
            ImGui::DestroyContext(g::context);
            ImGui::SetCurrentContext(previous == g::context ? nullptr : previous);
            g::context = nullptr;
        }
    }
}
