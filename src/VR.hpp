#pragma once

#include "GpuTimer.hpp"
#include "RenderTarget.hpp"
#include "Util.hpp"

#include <d3d9_extensions.h>

#include <array>
#include <d3d9.h>
#include <openvr.h>
#include <openxr.h>
#include <optional>
#include <unordered_map>

// We pass multiview view/projection matrices in D3DTS_WORLDMATRIX indices in
// the openRBRVR modified DXVK version, see dxvk-openRBRVR d3d9_device.cpp
constexpr auto D3DTS_VIEW_LEFT = D3DTS_VIEW;
constexpr auto D3DTS_VIEW_RIGHT = D3DTS_WORLDMATRIX(10);
constexpr auto D3DTS_PROJECTION_LEFT = D3DTS_PROJECTION;
constexpr auto D3DTS_PROJECTION_RIGHT = D3DTS_WORLDMATRIX(11);

enum HorizonLock : uint8_t {
    LOCK_NONE = 0x0,
    LOCK_ROLL = 0x1,
    LOCK_PITCH = 0x2,
    LOCK_YAW = 0x4,
};

enum VRRuntime {
    OPENVR = 1,
    OPENXR = 2,
    DUMMY = 3,
};

enum class Projection {
    Stage,
    Cockpit,
    MainMenu,
};

enum class CompanionMode {
    Off,
    VREye,
    Static,
};

inline const std::string companion_mode_str(CompanionMode m)
{
    switch (m) {
        case CompanionMode::Off: return "off";
        case CompanionMode::VREye: return "vreye";
        case CompanionMode::Static: return "static";
    }
    std::unreachable();
}

inline const std::string companion_mode_str_pretty(CompanionMode m)
{
    switch (m) {
        case CompanionMode::Off: return "Off";
        case CompanionMode::VREye: return "VR view";
        case CompanionMode::Static: return "Bonnet camera";
    }
    std::unreachable();
}

inline CompanionMode companion_mode_from_str(const std::string& s)
{
    if (s == "off")
        return CompanionMode::Off;
    if (s == "vreye")
        return CompanionMode::VREye;
    if (s == "static")
        return CompanionMode::Static;
    return CompanionMode::VREye;
}

struct FrameTimingInfo {
    float gpu_pre_submit;
    float gpu_post_submit;
    float compositor_gpu;
    float compositor_cpu;
    float compositor_submit_frame;
    float gpu_total;
    float frame_interval;
    float wait_for_present;
    float cpu_present_call;
    float cpu_wait_for_present;
    uint32_t reprojection_flags;
    uint32_t mispresented_frames;
    uint32_t dropped_frames;
    // OpenXR only: time between the predicted display times of the last two frames, and xrWaitFrame returning shouldRender = false
    float display_delta_ms;
    bool should_render_false;
};

struct RenderContext {
    // One for each possible view (2 for stereo, 4 for quad views)
    uint32_t width[4];
    uint32_t height[4];
    HANDLE dx_shared_handle[4] = { 0 };

    // One for each eye/focus render target
    // The 2D targets (menus, overlay) are shared between render contexts
    IDirect3DTexture9* dx_texture[4] = { 0 };
    IDirect3DSurface9* dx_surface[4] = { 0 };
    IDirect3DSurface9* dx_depth_stencil_surface[4] = { 0 };

    D3DMULTISAMPLE_TYPE msaa;

    bool quad_view_rendering;
    bool multiview_rendering;

    void* ext;
};

constexpr float menu_quad_base_size = 1.25f;
constexpr float menu_quad_z = 2.4f;
constexpr float overlay_quad_base_size = 0.6f;
constexpr float overlay_quad_z = 1.0f;

class VRInterface {
protected:
    struct SharedRenderTarget {
        IDirect3DTexture9* dx_texture = nullptr;
        IDirect3DSurface9* dx_surface = nullptr;
        IDirect3DSurface9* dx_depth_stencil_surface = nullptr;
    };

    std::unordered_map<std::string, RenderContext> render_contexts;
    std::string current_render_context_name;
    RenderContext* current_render_context;
    std::array<SharedRenderTarget, shared_render_target_count> shared_targets;
    IDirect3DTexture9* overlay_border = nullptr;

    M4 hmd_pose[4];
    M4 eye_pos[4];
    M4 projection[4];

    void init_surfaces(IDirect3DDevice9* dev, RenderContext& ctx);
    void init_common_surfaces(IDirect3DDevice9* dev, uint32_t res_x_2d, uint32_t res_y_2d, HANDLE* game_menu_shared_handle = nullptr, HANDLE* overlay_shared_handle = nullptr);
    void release_common_surfaces();

    IDirect3DTexture9*& target_texture(RenderTarget tgt);
    IDirect3DSurface9*& target_surface(RenderTarget tgt);
    IDirect3DSurface9*& target_depth_stencil(RenderTarget tgt);

    static constexpr float z_near = 0.01f;
    static constexpr float z_far = 10000.0f;

public:
    virtual ~VRInterface()
    {
    }

    double companion_window_width;
    double companion_window_height;
    double companion_window_aspect_ratio;

    virtual void shutdown_vr() = 0;
    virtual bool update_vr_poses() = 0;
    virtual IDirect3DSurface9* prepare_vr_rendering(IDirect3DDevice9* dev, RenderTarget tgt, bool clear = true);
    virtual void finish_vr_rendering(IDirect3DDevice9* dev, RenderTarget tgt);
    virtual void render_hands(IDirect3DDevice9* dev, RenderTarget target) { }
    virtual bool supports_hand_tracking() const { return false; }
    virtual std::string get_hand_tracking_status() const { return "Unavailable"; }
    virtual void prepare_frames_for_hmd(IDirect3DDevice9* dev) = 0;
    virtual void submit_frames_to_hmd(IDirect3DDevice9* dev) = 0;
    bool is_using_quad_view_rendering() const;
    std::tuple<uint32_t, uint32_t> get_render_resolution(RenderTarget tgt) const
    {
        return std::make_tuple(current_render_context->width[tgt], current_render_context->height[tgt]);
    }
    virtual FrameTimingInfo get_frame_timing() = 0;
    // HMD display period (frame budget) in milliseconds, 0 if unknown
    virtual float get_display_period_ms() const { return 0.0f; }
    // Name and version of the VR runtime, for diagnostics
    virtual std::string get_runtime_info() const { return ""; }

    const M4& get_projection(RenderTarget tgt) const
    {
        return projection[tgt];
    }
    const M4& get_eye_pos(RenderTarget tgt) const { return eye_pos[tgt]; }
    const M4& get_pose(RenderTarget tgt) const { return hmd_pose[tgt]; }
    IDirect3DTexture9* get_texture(RenderTarget tgt) const
    {
        return is_shared_render_target(tgt)
            ? shared_targets[shared_render_target_index(tgt)].dx_texture
            : current_render_context->dx_texture[tgt];
    }
    IDirect3DTexture9* get_overlay_border() const { return overlay_border; }
    RenderContext* get_current_render_context() const { return current_render_context; }
    const std::string& get_current_render_context_name() const { return current_render_context_name; }
    bool create_companion_window_buffer(IDirect3DDevice9* dev);

    virtual void reset_view() = 0;
    virtual VRRuntime get_runtime_type() const = 0;
    virtual bool uses_menu_composition_layer() const { return false; }
    virtual void set_render_context(const std::string& name);
    virtual void projection_changed(const M4& proj) { }
};

bool create_quad(IDirect3DDevice9* dev, float size, float aspect, IDirect3DVertexBuffer9** dst);
void render_overlay_border(IDirect3DDevice9* dev, IDirect3DTexture9* tex);
void render_menu_quad(IDirect3DDevice9* dev, VRInterface* vr, IDirect3DTexture9* texture, RenderTarget renderTarget3D, RenderTarget render_target_2d, float size, glm::vec3 translation, const std::optional<M4>& horizon_lock);
void render_2d_fullscreen(IDirect3DDevice9* dev, IDirect3DTexture9* texture);
void render_companion_window_from_render_target(IDirect3DDevice9* dev, VRInterface* vr, RenderTarget tgt);
