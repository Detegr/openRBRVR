#pragma once

#include "HandMesh.hpp"
#include "RenderTarget.hpp"
#include <array>
#include <chrono>
#include <openxr.h>
#include <string>

class VRInterface;

// Independent of the controller actions used by motion compensation.
class HandTracking {
public:
    enum class Status { NotLocated,
        Inactive,
        LocateFailed,
        ControllerSource,
        InvalidReference,
        InvalidJoints,
        Tracked };

    static void add_extensions(std::span<const XrExtensionProperties> available, std::vector<const char*>& extensions);
    static bool remove_extensions(std::vector<const char*>& extensions);
    void initialize(XrInstance instance, XrSystemId system, std::span<const char* const> extensions);
    void reset_frame();
    void update(XrSession session, XrSpace reference_space, XrTime time, XrViewStateFlags view_flags);
    void capture_lighting(IDirect3DDevice9* dev, const M4& game_view);
    void render(IDirect3DDevice9* dev, RenderTarget target, const VRInterface& vr);
    void shutdown();
    bool supported() const { return tracking_supported; }
    bool enabled() const { return view_space && hand_states[0].tracker && hand_states[1].tracker; }
    std::string status() const;

private:
    struct Hand {
        XrHandTrackerEXT tracker = XR_NULL_HANDLE;
        std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT> joints { };
        bool active = false;
        bool locate_error_reported = false;
        Status status = Status::NotLocated;
        XrResult locate_result = XR_SUCCESS;
        int invalid_joint = -1;
    };

    HandMesh hand_mesh;
    std::optional<HandLighting> hand_lighting;
    bool hand_mesh_shaded = false;
    IDirect3DTexture9* glove_texture = nullptr;
    std::chrono::steady_clock::time_point last_glove_texture_attempt { };
    std::chrono::steady_clock::time_point last_hand_frame_log { };
    std::array<std::chrono::steady_clock::time_point, 4> last_hand_draw_log { };

    void log_draw_error(RenderTarget target, const char* operation, HRESULT result);
    void hide();
    // Locate in view space and transform joints into the rendering reference space.
    void locate_joints(XrSession session, XrSpace reference_space, XrTime time);
    void destroy_trackers();
    void log_status();
    std::chrono::steady_clock::time_point last_status_log { };
    bool tracking_supported = false;
    bool use_unobstructed_source = false;
    bool creation_attempted = false;
    XrSpace view_space = XR_NULL_HANDLE;
    XrResult reference_result = XR_SUCCESS;
    XrSpaceLocationFlags reference_flags = 0;
    std::array<Hand, 2> hand_states { };
    PFN_xrCreateHandTrackerEXT create = nullptr;
    PFN_xrDestroyHandTrackerEXT destroy = nullptr;
    PFN_xrLocateHandJointsEXT locate = nullptr;
};
