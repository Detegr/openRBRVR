#pragma once

#include <d3d11.h>
#include <d3d11_4.h>

#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_PLATFORM_WIN32
#include <openxr.h>
#include <openxr_platform.h>
#include <openxr_reflection.h>
#include <optional>

#include "Config.hpp"
#include "HandMesh.hpp"
#include "VR.hpp"
#include <array>
#include <atomic>
#include <d3d9.h>
#include <mutex>
#include <thread>

struct OpenXRRenderContext {
    std::vector<ID3D11Texture2D*> shared_textures;
    std::vector<XrView> views;
    std::vector<XrCompositionLayerProjectionView> projection_views;

    OpenXRRenderContext(size_t view_count)
        : shared_textures(view_count)
        , views(view_count)
        , projection_views(view_count)
    {
    }
};

namespace Side {
    const int LEFT = 0;
    const int RIGHT = 1;
    const int COUNT = 2;
}

struct InputState {
    XrActionSet action_set { XR_NULL_HANDLE };
    XrAction pose_action { XR_NULL_HANDLE };
    std::array<XrPath, Side::COUNT> hand_subaction_path;
    std::array<XrSpace, Side::COUNT> hand_space;
};

class OpenXR : public VRInterface {
private:
    XrSession session;
    XrInstance instance;
    XrSystemId system_id;
    XrSpace space = XR_NULL_HANDLE;
    XrSpace view_space = XR_NULL_HANDLE;
    XrFrameState frame_state;
    int64_t swapchain_format;
    std::vector<XrSwapchain> swapchains;
    std::vector<std::vector<XrSwapchainImageD3D11KHR>> swapchain_images;
    XrPosef view_pose;
    XrViewConfigurationType primary_view_config_type;
    InputState input_state; // For sending poses to OpenXR-MotionCompensation https://github.com/BuzzteeBear/OpenXR-MotionCompensation
    bool reset_view_requested;
    HandTracking hand_tracking;
    HandMesh hand_mesh;
    std::optional<HandLighting> hand_lighting;
    bool hand_mesh_shaded = false;
    IDirect3DTexture9* glove_texture = nullptr;
    std::chrono::steady_clock::time_point last_glove_texture_attempt { };
    std::chrono::steady_clock::time_point last_hand_frame_log { };
    std::array<std::chrono::steady_clock::time_point, 4> last_hand_draw_log { };
    XrViewStateFlags hand_view_flags = 0;
    // Shared 2D render targets (GameMenu, Overlay)
    std::array<ID3D11Texture2D*, shared_render_target_count> overlay_textures { };
    std::array<HANDLE, shared_render_target_count> overlay_handles { };
    const bool menu_composition_layer;
    std::optional<RenderTarget> prepared_overlay_target;

    // The watchdog resubmits the last released images with their original poses.
    // A zero layer count means there is no successful submission to replay yet.
    struct {
        uint32_t count = 0;
        std::vector<XrCompositionLayerProjectionView> views;
        XrCompositionLayerProjection projection {};
        XrCompositionLayerQuad overlay {};
        XrDuration display_time_offset = 0;
    } last_layers;

    enum class FramePhase { Idle, Rendering, Taken, Submitting };
    using Clock = std::chrono::steady_clock;
    static constexpr auto takeover_delay = std::chrono::milliseconds(100);
    FramePhase phase = FramePhase::Idle;
    Clock::time_point takeover_at;
    std::mutex frame_mutex;
    std::atomic<bool> game_waiting { false };
    std::jthread watchdog;
    std::unique_lock<std::mutex> lock_frame();
    void run_watchdog(std::stop_token stop);
    bool wait_and_begin_frame(XrFrameState& state);
    bool end_frame(XrTime display_time);

    PFN_xrConvertWin32PerformanceCounterToTimeKHR xr_convert_win32_performance_counter_to_time;

    struct {
        uint64_t value;
        ID3D11Fence* fence;
        HANDLE shared_handle;
    } cross_api_fence {};

    std::vector<char> device_extensions;
    std::vector<char> instance_extensions;

    GpuTimer gpu_timer;

    void resolve_eye_surfaces(IDirect3DDevice9* dev);
    ID3D11Texture2D* acquire_swapchain_image(size_t index);
    bool wait_swapchain_image(size_t index);
    bool release_swapchain_image(size_t index);
    bool copy_swapchain_images();
    void cache_frame_layers();
    size_t overlay_swapchain_index() const { return swapchains.size() - 1; }
    void apply_prediction_dampening();
    std::optional<XrViewState> update_views();
    bool update_poses();
    bool get_projection_matrix(XrViewState view_state);
    void recenter_view();
    bool synchronize_graphics_apis(bool wait_for_cpu = false);
    OpenXRRenderContext* xr_context()
    {
        return reinterpret_cast<OpenXRRenderContext*>(current_render_context->ext);
    }

    std::optional<std::string> init_motion_compensation_support();
    bool set_interaction_profile_bindings();
    std::vector<XrInteractionProfileSuggestedBinding> get_supported_interaction_profiles(const std::array<XrActionSuggestedBinding, 2>& bindings);
    void update_motion_compensation_input();
    void update_hands(bool valid_views);
    void log_hand_draw_error(RenderTarget target, const char* operation, HRESULT result);

public:
    OpenXR();
    OpenXR(const OpenXR&) = delete;
    OpenXR(const OpenXR&&) = delete;
    OpenXR& operator=(const OpenXR&) = delete;
    OpenXR& operator=(const OpenXR&&) = delete;

    bool native_quad_views;

    void init(IDirect3DDevice9* dev, IDirect3DExtensions9** vrdev, uint32_t companionWindowWidth, uint32_t companionWindowHeight, std::optional<XrPosef> old_view_pose = std::nullopt);
    virtual ~OpenXR()
    {
        shutdown_vr();
    }

    void shutdown_vr() override;
    bool update_vr_poses() override;
    void prepare_frames_for_hmd(IDirect3DDevice9* dev) override;
    void submit_frames_to_hmd(IDirect3DDevice9* dev) override;
    void stop_watchdog();
    void reset_view() override;
    void render_hands(IDirect3DDevice9* dev, RenderTarget target) override;
    void capture_hand_lighting(IDirect3DDevice9* dev, const M4& game_view);
    bool supports_hand_tracking() const override { return hand_tracking.supported(); }
    std::string get_hand_tracking_status() const override { return hand_tracking.status(); }
    FrameTimingInfo get_frame_timing() override;
    VRRuntime get_runtime_type() const override { return OPENXR; }
    bool uses_menu_composition_layer() const override { return menu_composition_layer; }

    constexpr XrInstance get_instance() const { return instance; }
    constexpr XrSystemId get_system_id() const { return system_id; }
    XrPosef get_view_pose() const { return view_pose; }

    template <typename T>
    static T get_extension(XrInstance instance, const std::string& fnName)
    {
        T fn = nullptr;
        if (auto err = xrGetInstanceProcAddr(instance, fnName.c_str(), reinterpret_cast<PFN_xrVoidFunction*>(&fn)); err != XR_SUCCESS) {
            throw std::runtime_error(std::format("Failed to initialize OpenXR: xrGetInstanceProcAddr(\"{}\") {}", fnName, XrResultToString(instance, err)));
        }
        if (!fn) {
            throw std::runtime_error(std::format("Failed to initialize OpenXR: Could not get extension function {}", fnName));
        }
        return fn;
    }

    static std::string XrResultToString(const XrInstance& instance, XrResult res)
    {
        char buf[XR_MAX_RESULT_STRING_SIZE] = { 0 };

        if (auto err = xrResultToString(instance, res, buf); err != XR_SUCCESS) {
            dbg("Could not convert XrResult to string");
            return "";
        }

        return buf;
    }
};
