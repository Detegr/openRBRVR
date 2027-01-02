#include "Dx.hpp"
#include "DebugOverlay.hpp"
#include "DummyVR.hpp"
#include "Globals.hpp"
#include "Menu.hpp"
#include "OpenVR.hpp"
#include "OpenXR.hpp"
#include "PerfLog.hpp"
#include "RBR.hpp"
#include "Util.hpp"

#include <algorithm>
#include <array>
#include <gtx/matrix_decompose.hpp>

// Compilation unit global variables
namespace g {
    static std::chrono::steady_clock::time_point second_start;
    static int current_frames;
    static std::vector<IDirect3DVertexShader9*> base_game_shaders;
    static std::vector<IDirect3DVertexShader9*> base_game_multiview_shaders;
    static std::vector<IDirect3DVertexShader9*> external_shaders;
    static std::vector<IDirect3DVertexShader9*> external_multiview_shaders;
    static std::unordered_map<uint32_t, std::array<float, 16>> deferred_shader_constants;
}

namespace dx {
    decltype(create_extensions) create_extensions = nullptr;

    namespace shader {
        static M4 current_projection_matrix;
        static M4 current_projection_matrix_inverse;
    }

    namespace fixedfunction {
        static D3DMATRIX current_projection_matrix[4];
        static D3DMATRIX current_view_matrix[4];
        static std::optional<M4> game_view;
    }

    // The VR projection of a view for the game's draws, moved by the sub-pixel offset of g::projection_jitter (temporal
    // anti-aliasing of another plugin). Culling, the hands, the menus and GET_VIEW_INFO keep the projection without it.
    static M4 draw_projection(RenderTarget tgt)
    {
        M4 projection = g::vr->get_projection(tgt);
        if (g::projection_jitter[0] != 0.0f || g::projection_jitter[1] != 0.0f) {
            const auto [width, height] = g::vr->get_render_resolution(tgt);
            if (width > 0 && height > 0) {
                // clip.xy += offset * clip.w, with the offset in normalized device coordinates (y up)
                const float x = 2.0f * g::projection_jitter[0] / static_cast<float>(width);
                const float y = -2.0f * g::projection_jitter[1] / static_cast<float>(height);
                for (int col = 0; col < 4; ++col) {
                    projection[col][0] += x * projection[col][3];
                    projection[col][1] += y * projection[col][3];
                }
            }
        }
        return projection;
    }

    using rbr::GameMode;

    // Call the RBR render function with a texture as the render target
    // Even though the render pipeline changes the render target while rendering,
    // the original render target is respected and restored at the end of the pipeline.
    void render_vr_eye(void* p, RenderTarget eye, bool clear)
    {
        fixedfunction::game_view.reset();
        g::vr_render_target = eye;
        if (g::vr->prepare_vr_rendering(g::d3d_dev, eye, clear)) {
            g::hooks::render.call(p);
            g::vr->render_hands(g::d3d_dev, eye);
            g::vr->finish_vr_rendering(g::d3d_dev, eye);
            switch (eye) {
                case LeftEye: perflog::gpu_mark(perflog::GpuMark::LeftEnd); break;
                case RightEye: perflog::gpu_mark(perflog::GpuMark::RightEnd); break;
                case FocusLeft: perflog::gpu_mark(perflog::GpuMark::FocusLeftEnd); break;
                case FocusRight: perflog::gpu_mark(perflog::GpuMark::FocusRightEnd); break;
                default: break;
            }
        } else {
            dbg("Failed to set 3D render target");
            g::d3d_dev->SetRenderTarget(0, g::original_render_target);
            g::d3d_dev->SetDepthStencilSurface(g::original_depth_stencil_target);
        }
        g::vr_render_target = std::nullopt;
    }

    static bool patch_spirv_shader_registers(IDirect3DVertexShader9* s)
    {
        g::d3d_vr->SetMultiViewConstantRemap(s, 0, 4, g::base_shader_data_end_register);
        g::d3d_vr->SetMultiViewConstantRemap(s, 20, 4, g::base_shader_data_end_register + 20);
        return true;
    }

    bool add_vertex_shader(IDirect3DVertexShader9* shader)
    {
        if (!g::d3d_vr) {
            return false;
        }

        patch_spirv_shader_registers(shader);
        g::base_game_multiview_shaders.push_back(shader);
        return true;
    }

    HRESULT __stdcall CreateVertexShader(IDirect3DDevice9* This, const DWORD* pFunction, IDirect3DVertexShader9** ppShader)
    {
        static int i = 0;

        auto ret = g::hooks::create_vertex_shader.call(g::d3d_dev, pFunction, ppShader);
        if (i < 40) {
            // These are the base game shaders for RBR that need
            // to be patched with the VR projection.
            g::base_game_shaders.push_back(*ppShader);

            if (!g::cfg.experimental.disable_multiview) {
                // Determine shader bytecode length. Valid shaders end at double word with value 65535.
                const DWORD* pp;
                for (pp = pFunction; *pp != 65535; ++pp) { }

                std::vector<DWORD> bytecode(pFunction, pp);

                // Add a zero-length comment opcode in the shader code to make DXVK
                // handle this as a new shader and not reuse the one we just created
                bytecode.push_back(65534);
                bytecode.push_back(65535);

                // Create the same shader again for multiview patching
                IDirect3DVertexShader9* multiview_shader;
                ret |= g::hooks::create_vertex_shader.call(g::d3d_dev, bytecode.data(), &multiview_shader);
                g::base_game_multiview_shaders.push_back(multiview_shader);
            }
        }

        i++;
        if (!g::cfg.experimental.disable_multiview && i == 40) {
            // Base game shaders are loaded, patch them for multiview and run the SPIR-V optimizer

            // Maximum number of float constants that is discovered to be present in a shader.
            // Base game shaders have maximum of 90-something constants, leave some room for shaders from other plugins.
            g::base_shader_data_end_register = 110;

            for (auto j = 0; j < i; ++j) {
                const auto original_shader = g::base_game_shaders[j];
                const auto multiview_shader = g::base_game_multiview_shaders[j];

                if (!patch_spirv_shader_registers(multiview_shader)) {
                    // If the patching fails, use the original shader
                    // This will probably cause rendering glitches but should not crash the game
                    g::base_game_multiview_shaders[j] = original_shader;
                    g::failed_multiview_base_game_shaders++;
                }
            }
        }

        return ret;
    }

    HRESULT __stdcall GetVertexShader(IDirect3DDevice9* This, IDirect3DVertexShader9** pShader)
    {
        const auto ret = g::hooks::get_vertex_shader.call(This, pShader);
        if (multiview_rendering_enabled()) {
            auto shader_it = std::find(g::base_game_shaders.cbegin(), g::base_game_shaders.cend(), *pShader);
            if (shader_it != g::base_game_shaders.cend()) {
                const auto index = std::distance(g::base_game_shaders.cbegin(), shader_it);
                auto shader = g::base_game_multiview_shaders[index];
                shader->AddRef();
                (*pShader)->Release();
                *pShader = shader;
            }
        }
        return ret;
    }

    HRESULT __stdcall SetVertexShader(IDirect3DDevice9* This, IDirect3DVertexShader9* pShader)
    {
        IDirect3DVertexShader9* shader = pShader;
        if (multiview_rendering_enabled()) {
            auto shader_it = std::find(g::base_game_shaders.cbegin(), g::base_game_shaders.cend(), pShader);
            if (shader_it != g::base_game_shaders.cend()) {
                const auto index = std::distance(g::base_game_shaders.cbegin(), shader_it);
                shader = g::base_game_multiview_shaders[index];
            }
        }

        const auto ret = g::hooks::set_vertex_shader.call(This, shader);

        // If the shader was a null pointer while SetVertexShaderConstantF
        // we have been collecting the data to g::deferred_shader_constants
        // As we now have the shader present, apply the constants so we run
        // our shader patching and data relocation correctly.
        if (pShader && !g::deferred_shader_constants.empty()) {
            for (const auto& it : g::deferred_shader_constants) {
                // We can just call our patched SetVertexShaderConstantF function
                // It will handle supplying the data for multiview correctly
                SetVertexShaderConstantF(This, it.first, it.second.data(), 4);
            }
            g::deferred_shader_constants.clear();
        }

        return ret;
    }

    // Render `renderTarget2d` on a plane for both eyes
    static void render_vr_overlay(RenderTarget render_target_2d, bool clear)
    {
        const auto& size = render_target_2d == GameMenu ? 1.0f : g::cfg.overlay_size;
        const auto& translation = render_target_2d == Overlay ? g::cfg.overlay_translation : (g::cfg.menu_scene ? glm::vec3 { 0.0f, -0.1f, 0.65f - g::cfg.menu_size } : glm::vec3 { 0.0f, -0.1f, 0.65f - g::cfg.menu_size });
        const auto& horizon_lock = render_target_2d == Overlay ? std::make_optional(rbr::get_horizon_lock_matrix()) : std::nullopt;
        const auto& texture = g::vr->get_texture(render_target_2d);

        const auto render_2d = [&](RenderTarget render_target_3d) {
            if (g::vr->uses_menu_composition_layer()) {
                // The 2D content is displayed with an OpenXR composition layer,
                // nothing to be rendered here.
                return;
            }
            if (g::vr->get_runtime_type() == DUMMY) {
                // Without a headset, the 2D content is drawn as it's drawn without VR
                render_2d_fullscreen(g::d3d_dev, texture);
            } else {
                render_menu_quad(g::d3d_dev, g::vr, texture, render_target_3d, render_target_2d, size, translation, horizon_lock);
            }
        };

        if (g::vr->prepare_vr_rendering(g::d3d_dev, LeftEye, clear)) {
            render_2d(LeftEye);
            g::vr->finish_vr_rendering(g::d3d_dev, LeftEye);
        } else {
            dbg("Failed to render left eye overlay");
        }

        if (g::vr->is_using_quad_view_rendering()) {
            if (g::vr->prepare_vr_rendering(g::d3d_dev, FocusLeft, clear)) {
                render_2d(FocusLeft);
                g::vr->finish_vr_rendering(g::d3d_dev, FocusLeft);
            } else {
                dbg("Failed to render left eye overlay");
            }
        }

        if (!multiview_rendering_enabled()) {
            if (g::vr->prepare_vr_rendering(g::d3d_dev, RightEye, clear)) {
                render_2d(RightEye);
                g::vr->finish_vr_rendering(g::d3d_dev, RightEye);
            } else {
                dbg("Failed to render left eye overlay");
            }
            if (g::vr->is_using_quad_view_rendering()) {
                if (g::vr->prepare_vr_rendering(g::d3d_dev, FocusRight, clear)) {
                    render_2d(FocusRight);
                    g::vr->finish_vr_rendering(g::d3d_dev, FocusRight);
                } else {
                    dbg("Failed to render left eye overlay");
                }
            }
        }
    }

    HRESULT __stdcall Present(IDirect3DDevice9* This, const RECT* pSourceRect, const RECT* pDestRect, HWND hDestWindowOverride, const RGNDATA* pDirtyRegion)
    {
        update_menu_focus();
        if (g::vr && !g::vr_error) [[likely]] {
            if (g::current_2d_render_target) {
                if (g::draw_overlay_border) {
                    render_overlay_border(g::d3d_dev, g::vr->get_overlay_border());
                }
                if (g::cfg.debug) {
                    debug_overlay::draw();
                }
                g::vr->finish_vr_rendering(g::d3d_dev, g::current_2d_render_target.value());
                render_vr_overlay(g::current_2d_render_target.value(), !rbr::is_rendering_3d());
            }
        }

        if (g::original_render_target && g::d3d_dev->SetRenderTarget(0, g::original_render_target) != D3D_OK) {
            dbg("Failed to reset render target to original");
        }
        if (g::original_depth_stencil_target && g::d3d_dev->SetDepthStencilSurface(g::original_depth_stencil_target) != D3D_OK) {
            dbg("Failed to reset depth stencil surface to original");
        }
        auto ret = 0;
        if (g::vr && !g::vr_error) {
            auto game_mode = rbr::get_game_mode();
            // With quad views, the focus view is drawn on top of the peripheral view
            const auto companion_eye = g::cfg.companion_eye;
            if (g::cfg.companion_mode == CompanionMode::Static) {
                if (game_mode == GameMode::Driving || game_mode == GameMode::Pause) {
                    // Render the overlay over the 3D content, if we're running the static view on desktop window
                    // Otherwise, the help texts, pause menu, pacenote plugin UI etc. won't be visible
                    render_companion_window_from_render_target(g::d3d_dev, g::vr, Overlay);
                } else if (game_mode == GameMode::PreStage) {
                    render_companion_window_from_render_target(g::d3d_dev, g::vr, g::cfg.render_prestage_3d ? companion_eye : GameMenu);
                } else if (game_mode != GameMode::Driving) {
                    render_companion_window_from_render_target(g::d3d_dev, g::vr, rbr::is_rendering_3d() && game_mode != GameMode::MainMenu ? companion_eye : GameMenu);
                }
            } else if (g::cfg.companion_mode == CompanionMode::VREye || game_mode != GameMode::Driving) {
                render_companion_window_from_render_target(g::d3d_dev, g::vr, (rbr::is_rendering_3d() && rbr::get_game_mode() != GameMode::MainMenu) ? companion_eye : GameMenu);
            }

            if (g::vr->uses_menu_composition_layer() && g::current_2d_render_target == Overlay) {
                const bool desktop_window_off = g::cfg.companion_mode == CompanionMode::Off && game_mode == GameMode::Driving;
                const bool already_rendered = g::cfg.companion_mode == CompanionMode::Static
                    && (game_mode == GameMode::Driving || game_mode == GameMode::Pause);
                if (!desktop_window_off && !already_rendered) {
                    render_companion_window_from_render_target(g::d3d_dev, g::vr, Overlay);
                }
            }
            if (g::cfg.debug && !g::current_2d_render_target && g::original_render_target) {
                debug_overlay::draw();
            }
            g::vr->prepare_frames_for_hmd(g::d3d_dev);
        }

        auto frame_end = std::chrono::steady_clock::now();
        const float cpu_ms = g::frame_start == std::chrono::steady_clock::time_point {}
            ? 0.0f
            : std::chrono::duration<float, std::milli>(frame_end - g::frame_start).count();
        const auto frame_start = g::frame_start;
        g::frame_start = {};

        ret = g::hooks::present.call(g::d3d_dev, pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
        g::current_frames++;

        if (g::vr && !g::vr_error) {
            g::vr->submit_frames_to_hmd(g::d3d_dev);

            if (g::cfg.debug || g::cfg.perf_log) {
                // Query the frame timing once per frame, it's shared by the debug overlay and the performance log
                const auto t = g::vr->get_frame_timing();
                if (g::cfg.debug) {
                    debug_overlay::sample(cpu_ms, t);
                }
                if (perflog::is_recording()) {
                    perflog::on_frame({
                        .frame_start = frame_start,
                        .frame_end = frame_end,
                        .cpu_ms = cpu_ms,
                        // OpenXR reports the GPU time in seconds, OpenVR in milliseconds
                        .gpu_ms = g::vr->get_runtime_type() == OPENXR ? t.gpu_total * 1000.0f : t.gpu_total,
                        .wait_ms = t.cpu_wait_for_present,
                        .present_ms = t.cpu_present_call,
                        .display_delta_ms = t.display_delta_ms,
                        .late = t.dropped_frames > 0 || t.mispresented_frames > 0,
                        .skipped = t.should_render_false,
                    });
                }
            }
        }

        if (g::original_render_target) {
            g::original_render_target->Release();
            g::original_render_target = nullptr;
        }
        if (g::original_depth_stencil_target) {
            g::original_depth_stencil_target->Release();
            g::original_depth_stencil_target = nullptr;
        }

        if (std::chrono::steady_clock::now() - g::second_start > std::chrono::seconds(1)) {
            g::second_start = std::chrono::steady_clock::now();
            g::fps = g::current_frames - 1;
            g::target_fps = std::max(g::fps, g::target_fps);
            g::current_frames = 0;
        }

        g::vr_error = false;
        return ret;
    }

    HRESULT __stdcall SetVertexShaderConstantF(IDirect3DDevice9* This, UINT StartRegister, const float* pConstantData, UINT Vector4fCount)
    {
        IDirect3DVertexShader9* shader = nullptr;
        if (auto ret = g::d3d_dev->GetVertexShader(&shader); ret != D3D_OK) {
            dbg("Could not get vertex shader");
            return ret;
        }

        auto reg = multiview_rendering_enabled() ? StartRegister + g::base_shader_data_end_register : StartRegister;
        if (!shader && Vector4fCount == 4) {
            // DirectX allows setting shader constants even though the shader isn't bound (yet)
            // Therefore we need to defer setting the constants for such shaders in order to be able to
            // correctly patch them for multiview and supply the data accordingly.
            std::array<float, 16> m;
            std::copy_n(pConstantData, 16, m.begin());
            g::deferred_shader_constants.insert_or_assign(StartRegister, m);
        } else if (shader && Vector4fCount != 4) {
            // Not a matrix, nothing to patch
            shader->Release();
        } else if (shader && Vector4fCount == 4) {
            shader->Release();

            if (rbr::is_rendering_cube_map()) {
                // The environment cube map faces must be rendered with the game's own matrices
                auto ret = g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, StartRegister, pConstantData, Vector4fCount);
                if (multiview_rendering_enabled() && (StartRegister == 0 || StartRegister == 20)) {
                    ret |= g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, reg, pConstantData, Vector4fCount);
                }
                return ret;
            }

            if (g::vr_render_target) {
                const auto target = g::vr_render_target.value();
                if (StartRegister == 0) {
                    const auto orig = glm::transpose(m4_from_shader_constant_ptr(pConstantData));
                    const auto projection = draw_projection(target);
                    const auto& eyepos = g::vr->get_eye_pos(target);
                    const auto& pose = g::vr->get_pose(target);

                    // MVP matrix
                    // MV = P^-1 * MVP
                    // MVP[VRRenderTarget] = P[VRRenderTarget] * MV
                    const auto mv = shader::current_projection_matrix_inverse * orig;
                    const auto mvp = glm::transpose(projection * eyepos * pose * g::flip_z_matrix * rbr::get_horizon_lock_matrix() * mv);
                    auto ret = g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, StartRegister, glm::value_ptr(mvp), Vector4fCount);

                    if (multiview_rendering_enabled()) {
                        const auto right = render_target_counterpart(target);
                        const auto projection = draw_projection(right);
                        const auto& eyepos = g::vr->get_eye_pos(right);
                        const auto& pose = g::vr->get_pose(right);
                        const auto mvp = glm::transpose(projection * eyepos * pose * g::flip_z_matrix * rbr::get_horizon_lock_matrix() * mv);
                        ret |= g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, reg, glm::value_ptr(mvp), Vector4fCount);
                    }
                    return ret;
                } else if (StartRegister == 20) {
                    // Sky/fog
                    // It seems this parameter contains the orientation of the car and the
                    // skybox and fog is rendered correctly only in the direction where the car
                    // points at. By rotating this with the HMD's rotation, the skybox and possible
                    // fog is rendered correctly.
                    const auto orig = glm::transpose(m4_from_shader_constant_ptr(pConstantData));
                    glm::vec4 perspective;
                    glm::vec3 scale, translation, skew;
                    glm::quat orientation;

                    // Always use left eye for the pose, as some effects (like the "darkness" effect in Mitterbach Tarmac night version)
                    // may render differently in each eye, especially if the object is far away, which makes it look awful.
                    // For the fog, the orientation is close enough for both eyes when always rendered with the same eye.
                    glm::decompose(g::vr->get_pose(LeftEye), scale, orientation, translation, skew, perspective);
                    const auto m = glm::transpose(glm::mat4_cast(glm::conjugate(orientation)) * orig);

                    auto ret = g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, StartRegister, glm::value_ptr(m), Vector4fCount);
                    if (multiview_rendering_enabled()) {
                        ret |= g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, reg, glm::value_ptr(m), Vector4fCount);
                    }

                    return ret;
                }
            } else if (multiview_rendering_enabled() && (StartRegister == 0 || StartRegister == 20)) {
                // Place the data in the multiview locations also when rendering the main menu (g::vr_render_target is not set)
                g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, StartRegister, pConstantData, Vector4fCount);
                return g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, reg, pConstantData, Vector4fCount);
            }
        }

        return g::hooks::set_vertex_shader_constant_f.call(g::d3d_dev, StartRegister, pConstantData, Vector4fCount);
    }

    HRESULT __stdcall SetTransform(IDirect3DDevice9* This, D3DTRANSFORMSTATETYPE State, const D3DMATRIX* pMatrix)
    {
        if (rbr::is_rendering_cube_map()) {
            // Use the game's own matrices for the environment cube map faces, see SetVertexShaderConstantF
            return g::hooks::set_transform.call(g::d3d_dev, State, pMatrix);
        }

        if (rbr::is_rendering_car_shadow()) {
            // Use the game's own matrices for the car shadow
            // Otherwise it'll end up as a quad floating on top of the car
            if (multiview_rendering_enabled()) {
                if (State == D3DTS_PROJECTION) {
                    g::hooks::set_transform.call(g::d3d_dev, D3DTS_PROJECTION_RIGHT, pMatrix);
                } else if (State == D3DTS_VIEW) {
                    g::hooks::set_transform.call(g::d3d_dev, D3DTS_VIEW_RIGHT, pMatrix);
                }
            }
            return g::hooks::set_transform.call(g::d3d_dev, State, pMatrix);
        }

        if (g::vr_render_target) {
            const auto target = g::vr_render_target.value();

            if (State == D3DTS_PROJECTION) {
                // Store the inverse of the matrix passed to the function in order to cancel it out later on
                shader::current_projection_matrix = m4_from_d3d(*pMatrix);
                shader::current_projection_matrix_inverse = glm::inverse(shader::current_projection_matrix);
                g::vr->projection_changed(shader::current_projection_matrix);

                // Change projection matrix to current VR render target matrix
                fixedfunction::current_projection_matrix[target] = d3d_from_m4(draw_projection(target));
                auto ret = g::hooks::set_transform.call(g::d3d_dev, D3DTS_PROJECTION_LEFT, &fixedfunction::current_projection_matrix[target]);

                if (multiview_rendering_enabled()) {
                    const auto multiview_target = render_target_counterpart(target);
                    fixedfunction::current_projection_matrix[multiview_target] = d3d_from_m4(draw_projection(multiview_target));
                    ret |= g::hooks::set_transform.call(g::d3d_dev, D3DTS_PROJECTION_RIGHT, &fixedfunction::current_projection_matrix[multiview_target]);
                }

                return ret;
            } else if (State == D3DTS_VIEW) {
                const auto game_view = m4_from_d3d(*pMatrix);
                if (target == LeftEye) {
                    fixedfunction::game_view = game_view;
                }
                fixedfunction::current_view_matrix[target] = d3d_from_m4(
                    g::vr->get_eye_pos(target) * g::vr->get_pose(target) * g::flip_z_matrix * rbr::get_horizon_lock_matrix() * game_view);
                auto ret = g::hooks::set_transform.call(g::d3d_dev, D3DTS_VIEW_LEFT, &fixedfunction::current_view_matrix[target]);

                if (multiview_rendering_enabled()) {
                    const auto multiview_target = render_target_counterpart(target);
                    fixedfunction::current_view_matrix[multiview_target] = d3d_from_m4(
                        g::vr->get_eye_pos(multiview_target) * g::vr->get_pose(multiview_target) * g::flip_z_matrix * rbr::get_horizon_lock_matrix() * game_view);
                    ret |= g::hooks::set_transform.call(g::d3d_dev, D3DTS_VIEW_RIGHT, &fixedfunction::current_view_matrix[multiview_target]);
                }

                return ret;
            }
        } else if (multiview_rendering_enabled()) {
            // Update right view because some other plugin may draw on the 2D plane
            // using the data from the left eye location
            if (State == D3DTS_PROJECTION) {
                g::hooks::set_transform.call(g::d3d_dev, D3DTS_PROJECTION_RIGHT, pMatrix);
            } else if (State == D3DTS_VIEW) {
                g::hooks::set_transform.call(g::d3d_dev, D3DTS_VIEW_RIGHT, pMatrix);
            }
        }

        return g::hooks::set_transform.call(g::d3d_dev, State, pMatrix);
    }

    HRESULT __stdcall DrawIndexedPrimitive(IDirect3DDevice9* This, D3DPRIMITIVETYPE PrimitiveType, INT BaseVertexIndex, UINT MinVertexIndex, UINT NumVertices, UINT startIndex, UINT primCount)
    {
        if (g::vr_render_target && rbr::is_rendering_wet_windscreen()) {
            const bool is_windscreen = BaseVertexIndex == 0 && NumVertices == 4;
            if (is_windscreen) {
                // TODO: This method of detecting the windscreen is quite bad.
                //
                // It would be better to detect it from the texture I think.
                // However, the texture is such that it is not loaded in the hooked
                // load_texture function. This will do unless some rendering bugs are found.
                //
                // We can't render the windscreen for two reasons:
                // - The windscreen needs to be rendered with cockpit projection to not clip it too early,
                //   but doing so makes its Z-values be wrong compared to the stage. Maybe another projection
                //   for it would work, but here comes the second point:
                // - It looks pretty bad anyway, and it is just a 2D plane floating somewhere in front of the
                //   opening for a windscreen. In VR where your FoV is large the effect does not really work
                //   that well.
                return 0;
            }
        }
        if (g::vr_render_target && g::cfg.perf_log) {
            perflog::count_draw(primCount);
        }
        if (rbr::is_rendering_car() && fixedfunction::game_view && g::vr && g::vr->get_runtime_type() == OPENXR) {
            static_cast<OpenXR*>(g::vr)->capture_hand_lighting(This, *fixedfunction::game_view);
        }
        return g::hooks::draw_indexed_primitive.call(g::d3d_dev, PrimitiveType, BaseVertexIndex, MinVertexIndex, NumVertices, startIndex, primCount);
    }

    HRESULT __stdcall CreateDevice(
        IDirect3D9* This,
        UINT Adapter,
        D3DDEVTYPE DeviceType,
        HWND hFocusWindow,
        DWORD BehaviorFlags,
        D3DPRESENT_PARAMETERS* pPresentationParameters,
        IDirect3DDevice9** ppReturnedDeviceInterface)
    {
        IDirect3DDevice9* dev = nullptr;

        pPresentationParameters->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

        if (multiview_rendering_enabled()) {
            // Unused BehaviorFlags in D3D9 is used to enable multiview in DXVK
            // The view count goes to bits 17-20
            BehaviorFlags |= D3DCREATE_DXVK_MULTIVIEW | (multiview_view_count << 17);
        }

        auto ret = g::hooks::create_device.call(This, Adapter, DeviceType, hFocusWindow, BehaviorFlags, pPresentationParameters, &dev);

        if (FAILED(ret)) {
            dbg("D3D initialization failed: CreateDevice");
            return ret;
        }

        D3DCAPS9 caps;
        dev->GetDeviceCaps(&caps);

        if (static_cast<int32_t>(caps.MaxAnisotropy) < g::cfg.anisotropy) {
            g::cfg.anisotropy = caps.MaxAnisotropy;
        }

        *ppReturnedDeviceInterface = dev;
        create_extensions(dev, &g::d3d_vr);

        dev->SetRenderState(D3DRS_MULTISAMPLEANTIALIAS, 1);
        for (auto i = D3DVERTEXTEXTURESAMPLER0; i <= D3DVERTEXTEXTURESAMPLER3; ++i) {
            dev->SetSamplerState(i, D3DSAMP_MAXANISOTROPY, g::cfg.anisotropy);
        }

        auto devvtbl = get_vtable<IDirect3DDevice9Vtbl>(dev);
        try {
            g::hooks::set_vertex_shader_constant_f = Hook(devvtbl->SetVertexShaderConstantF, SetVertexShaderConstantF);
            g::hooks::set_transform = Hook(devvtbl->SetTransform, SetTransform);
            g::hooks::present = Hook(devvtbl->Present, Present);
            g::hooks::create_vertex_shader = Hook(devvtbl->CreateVertexShader, CreateVertexShader);
            g::hooks::get_vertex_shader = Hook(devvtbl->GetVertexShader, GetVertexShader);
            g::hooks::set_vertex_shader = Hook(devvtbl->SetVertexShader, SetVertexShader);
            g::hooks::draw_indexed_primitive = Hook(devvtbl->DrawIndexedPrimitive, DrawIndexedPrimitive);
        } catch (const std::runtime_error& e) {
            dbg(e.what());
            MessageBoxA(hFocusWindow, e.what(), "Hooking failed", MB_OK);
        }

        debug_overlay::shutdown();
        g::d3d_dev = dev;

        try {
            if (g::vr) {
                const auto companion_window_width = pPresentationParameters->BackBufferWidth;
                const auto companion_window_height = pPresentationParameters->BackBufferHeight;

                if (g::vr->get_runtime_type() == OPENXR) {
                    reinterpret_cast<OpenXR*>(g::vr)->init(dev, &g::d3d_vr, companion_window_width, companion_window_height);
                } else if (g::vr->get_runtime_type() == OPENVR) {
                    reinterpret_cast<OpenVR*>(g::vr)->init(dev, &g::d3d_vr, companion_window_width, companion_window_height);
                } else if (g::vr->get_runtime_type() == DUMMY) {
                    reinterpret_cast<DummyVR*>(g::vr)->init(dev, &g::d3d_vr, companion_window_width, companion_window_height);
                }
            }
        } catch (const std::runtime_error& e) {
            MessageBoxA(hFocusWindow, e.what(), "VR init failed", MB_OK);
        }

        return ret;
    }

    IDirect3D9* __stdcall Direct3DCreate9(UINT SDKVersion)
    {
        if (g::cfg.runtime == OPENXR) {
            // OpenXR must be initialized before calling Direct3DCreate9
            // because it will query extensions when initializing DXVK
            try {
                g::vr = new OpenXR();
            } catch (const std::runtime_error& e) {
                MessageBoxA(nullptr, e.what(), "OpenXR init failed", MB_OK);
            }
        } else if (g::cfg.runtime == OPENVR) {
            // OpenVR must be initialized before creating the d3d device
            // otherwise it cause a crash when the Reshade VK layer is used
            // while SteamVR is already running and vrclient.dll loaded
            try {
                g::vr = new OpenVR();
            } catch (const std::runtime_error& e) {
                MessageBoxA(nullptr, e.what(), "OpenVR init failed", MB_OK);
            }
        } else {
            g::vr = new DummyVR();
        }

        auto d3d = g::hooks::create.call(SDKVersion);
        if (!d3d) {
            dbg("Could not initialize Vulkan");
            return nullptr;
        }
        auto d3d_vtbl = get_vtable<IDirect3D9Vtbl>(d3d);
        try {
            g::hooks::create_device = Hook(d3d_vtbl->CreateDevice, CreateDevice);
        } catch (const std::runtime_error& e) {
            dbg(e.what());
            MessageBoxA(nullptr, e.what(), "Hooking failed", MB_OK);
        }
        return d3d;
    }
}
