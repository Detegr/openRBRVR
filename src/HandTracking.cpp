#include "HandTracking.hpp"
#include "Dx.hpp"
#include "Globals.hpp"
#include "HandTexture.hpp"
#include "RBR.hpp"
#include "Util.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>

static bool valid_pose(const XrPosef& pose)
{
    const auto& p = pose.position;
    const auto& q = pose.orientation;
    const float norm = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    for (const auto value : { p.x, p.y, p.z, norm }) {
        if (!std::isfinite(value)) {
            return false;
        }
    }
    return norm > 0.5f && norm < 1.5f;
}

static bool valid_joint(const XrHandJointLocationEXT& joint)
{
    constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    return (joint.locationFlags & valid) == valid
        && valid_pose(joint.pose)
        && joint.radius >= 0.0f && joint.radius < 0.1f;
}

template <typename Function>
static bool load_hand_function(XrInstance instance, const char* name, Function& function)
{
    PFN_xrVoidFunction address = nullptr;
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name, &address)) || !address) {
        return false;
    }
    function = reinterpret_cast<Function>(address);
    return true;
}

void HandTracking::add_extensions(std::span<const XrExtensionProperties> available, std::vector<const char*>& extensions)
{
    const auto has_extension = [&](std::string_view name) {
        return std::ranges::any_of(available, [name](const auto& ext) { return name == ext.extensionName; });
    };
    // Allow toggling hands without rebuilding the OpenXR instance.
    if (has_extension(XR_EXT_HAND_TRACKING_EXTENSION_NAME)) {
        extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
        if (has_extension(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME)) {
            extensions.push_back(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
        }
    }
}

bool HandTracking::remove_extensions(std::vector<const char*>& extensions)
{
    return std::erase_if(extensions, [](std::string_view name) {
        return name == XR_EXT_HAND_TRACKING_EXTENSION_NAME || name == XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME;
    }) != 0;
}

void HandTracking::initialize(XrInstance instance, XrSystemId system, std::span<const char* const> extensions)
{
    shutdown();
    const auto enabled = [&](std::string_view name) {
        return std::ranges::find(extensions, name) != extensions.end();
    };
    if (!enabled(XR_EXT_HAND_TRACKING_EXTENSION_NAME)) {
        return;
    }

    XrSystemHandTrackingPropertiesEXT hand_properties { XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT };
    XrSystemProperties properties { XR_TYPE_SYSTEM_PROPERTIES, &hand_properties };
    const auto result = xrGetSystemProperties(instance, system, &properties);
    if (XR_FAILED(result) || !hand_properties.supportsHandTracking) {
        dbg(std::format("Hand tracking unavailable: system query result={}, supportsHandTracking={}", static_cast<int>(result), hand_properties.supportsHandTracking));
        return;
    }

    if (!load_hand_function(instance, "xrCreateHandTrackerEXT", create)
        || !load_hand_function(instance, "xrDestroyHandTrackerEXT", destroy)
        || !load_hand_function(instance, "xrLocateHandJointsEXT", locate)) {
        dbg("Hand tracking unavailable: required extension functions could not be loaded");
        return;
    }

    tracking_supported = true;
    use_unobstructed_source = enabled(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);
    dbg(std::format("Hand tracking supported; unobstructed source selection={}", use_unobstructed_source));
}

void HandTracking::reset_frame()
{
    hide();
    hand_mesh.clear();
    hand_lighting.reset();
    hand_mesh_shaded = false;
}

void HandTracking::hide()
{
    reference_flags = 0;
    reference_result = XR_SUCCESS;
    for (auto& hand : hand_states) {
        hand.active = false;
        hand.joints = { };
        hand.status = Status::NotLocated;
        hand.invalid_joint = -1;
    }
}

void HandTracking::destroy_trackers()
{
    hide();

    for (auto& hand : hand_states) {
        if (hand.tracker && destroy) {
            destroy(hand.tracker);
        }
        hand = { };
    }
    if (view_space) {
        xrDestroySpace(view_space);
    }
    view_space = XR_NULL_HANDLE;
}

void HandTracking::shutdown()
{
    destroy_trackers();
    hand_mesh.clear();
    if (glove_texture) {
        glove_texture->Release();
        glove_texture = nullptr;
    }
    tracking_supported = false;
    creation_attempted = false;
    use_unobstructed_source = false;
    create = nullptr;
    destroy = nullptr;
    locate = nullptr;
}

void HandTracking::locate_joints(XrSession session, XrSpace reference_space, XrTime time)
{
    hide();

    if (!g::cfg.openxr_hand_tracking) {
        destroy_trackers();
        creation_attempted = false;
        return;
    }

    if (!tracking_supported || !session || !reference_space || time <= 0) {
        return;
    }

    if (!creation_attempted) {
        creation_attempted = true;
        const XrReferenceSpaceCreateInfo view_info {
            XR_TYPE_REFERENCE_SPACE_CREATE_INFO, nullptr, XR_REFERENCE_SPACE_TYPE_VIEW,
            { { 0, 0, 0, 1 }, { 0, 0, 0 } }
        };
        if (const auto result = xrCreateReferenceSpace(session, &view_info, &view_space); XR_FAILED(result)) {
            view_space = XR_NULL_HANDLE;
            dbg(std::format("Hand VIEW space creation failed ({}); hands hidden until toggled or restarted", static_cast<int>(result)));
            return;
        }
        XrHandTrackingDataSourceEXT source = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
        XrHandTrackingDataSourceInfoEXT source_info { XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT, nullptr, 1, &source };
        for (size_t i = 0; i < hand_states.size(); ++i) {
            const XrHandTrackerCreateInfoEXT info {
                XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT,
                use_unobstructed_source ? &source_info : nullptr,
                i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT,
                XR_HAND_JOINT_SET_DEFAULT_EXT,
            };
            XrHandTrackerEXT tracker = XR_NULL_HANDLE;
            const auto result = create(session, &info, &tracker);
            if (XR_FAILED(result)) {
                dbg(std::format("Hand tracker creation failed ({}); hands hidden until toggled or restarted", static_cast<int>(result)));
                destroy_trackers();
                return;
            }
            hand_states[i].tracker = tracker;
        }
        dbg("Hand trackers created");
    }
    if (!this->enabled()) {
        return;
    }

    // Locate the head and head-relative joints at the same time. This applies
    // motion compensation from layers that correct the head pose only.
    XrSpaceLocation reference { XR_TYPE_SPACE_LOCATION };
    reference_result = xrLocateSpace(view_space, reference_space, time, &reference);
    reference_flags = reference.locationFlags;
    constexpr auto valid = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (XR_FAILED(reference_result) || (reference_flags & valid) != valid || !valid_pose(reference.pose)) {
        for (auto& hand : hand_states)
            hand.status = Status::InvalidReference;
        log_status();
        return;
    }
    const auto& rq = reference.pose.orientation;
    const auto reference_rotation = glm::normalize(glm::quat(rq.w, rq.x, rq.y, rq.z));
    const auto& p = reference.pose.position;
    const auto reference_position = g::cfg.threedof ? glm::vec3(0.0f) : glm::vec3(p.x, p.y, p.z);
    const XrHandJointsLocateInfoEXT info { XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, view_space, time };
    for (auto& hand : hand_states) {
        XrHandTrackingDataSourceStateEXT source { XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT };
        XrHandJointLocationsEXT locations {
            XR_TYPE_HAND_JOINT_LOCATIONS_EXT,
            use_unobstructed_source ? &source : nullptr,
            XR_FALSE,
            XR_HAND_JOINT_COUNT_EXT,
            hand.joints.data(),
        };
        const auto result = locate(hand.tracker, &info, &locations);
        hand.locate_result = result;
        if (XR_FAILED(result)) {
            hand.status = Status::LocateFailed;
            if (!hand.locate_error_reported) {
                dbg(std::format("Hand joint location failed ({}); hand hidden", static_cast<int>(result)));
                hand.locate_error_reported = true;
            }
            continue;
        }
        if (!locations.isActive) {
            hand.status = Status::Inactive;
            continue;
        }
        if (use_unobstructed_source) {
            if (!source.isActive) {
                hand.status = Status::Inactive;
                continue;
            }
            if (source.dataSource != XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT) {
                hand.status = Status::ControllerSource;
                continue;
            }
        }

        // Older Meta runtimes can report valid joints without setting the tracked bits.
        const auto invalid = std::ranges::find_if_not(hand.joints, valid_joint);
        hand.active = invalid == hand.joints.end();
        hand.status = hand.active ? Status::Tracked : Status::InvalidJoints;
        if (!hand.active)
            hand.invalid_joint = static_cast<int>(invalid - hand.joints.begin());
        if (hand.active) {
            for (size_t i = 0; i < hand.joints.size(); ++i) {
                auto& pose = hand.joints[i].pose;
                const auto position = reference_position + reference_rotation * glm::vec3(pose.position.x, pose.position.y, pose.position.z);
                const auto& q = pose.orientation;
                const auto orientation = glm::normalize(reference_rotation * glm::normalize(glm::quat(q.w, q.x, q.y, q.z)));
                pose = { { orientation.x, orientation.y, orientation.z, orientation.w }, { position.x, position.y, position.z } };
                if (!valid_pose(pose)) {
                    hand.active = false;
                    hand.status = Status::InvalidJoints;
                    hand.invalid_joint = static_cast<int>(i);
                    break;
                }
            }
        }
    }
    log_status();
}

static const char* hand_status_name(HandTracking::Status status)
{
    using enum HandTracking::Status;
    switch (status) {
        case NotLocated: return "not located";
        case Inactive: return "inactive";
        case LocateFailed: return "locate failed";
        case ControllerSource: return "controller source";
        case InvalidReference: return "invalid head pose";
        case InvalidJoints: return "invalid joints";
        case Tracked: return "tracked";
    }
    return "unknown";
}

std::string HandTracking::status() const
{
    if (!tracking_supported)
        return "Unavailable";
    if (!enabled())
        return creation_attempted ? "Tracker creation failed" : "Hand tracking off";
    return std::format("Left: {}, Right: {}", hand_status_name(hand_states[0].status), hand_status_name(hand_states[1].status));
}

void HandTracking::log_status()
{
    const auto now = std::chrono::steady_clock::now();
    if (now - last_status_log < std::chrono::seconds(5))
        return;
    last_status_log = now;
    dbg(std::format("Hand joints: {}; locate results L={}, R={}; coordinates=VIEW -> LOCAL, headLocateResult={}, headFlags={}",
        status(), static_cast<int>(hand_states[0].locate_result), static_cast<int>(hand_states[1].locate_result),
        static_cast<int>(reference_result), reference_flags));
    for (size_t i = 0; i < hand_states.size(); ++i) {
        const auto& hand = hand_states[i];
        if (hand.invalid_joint >= 0) {
            const auto& joint = hand.joints[hand.invalid_joint];
            const auto& q = joint.pose.orientation;
            dbg(std::format("{} hand invalid joint {}: flags={}, radius={}, orientation norm={}",
                i == 0 ? "Left" : "Right", hand.invalid_joint, joint.locationFlags, joint.radius,
                q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w));
        }
    }
}

static bool should_render_hands()
{
    if (!g::cfg.openxr_hand_tracking) {
        return false;
    }

    return g::force_show_tracked_hands
        || (rbr::get_game_mode() == rbr::GameMode::Driving
            && rbr::is_using_cockpit_camera() && rbr::is_rendering_3d());
}

void HandTracking::update(XrSession session, XrSpace reference_space, XrTime time, XrViewStateFlags view_flags)
{
    locate_joints(session, reference_space, time);
    constexpr auto required = XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    const bool eligible = (view_flags & required) == required && should_render_hands();
    if (eligible) {
        for (size_t i = 0; i < hand_states.size(); ++i) {
            if (hand_states[i].active) {
                append_hand_mesh(hand_states[i].joints, i == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT, hand_mesh);
            }
        }
    }

    const auto now = std::chrono::steady_clock::now();
    if (g::cfg.openxr_hand_tracking && now - last_hand_frame_log >= std::chrono::seconds(5)) {
        last_hand_frame_log = now;
        dbg(std::format("Hand frame: {}; mode={}, cockpit={}, render3d={}, 3dof={}, viewFlags={}, eligible={}, vertices={}, quadViews={}, multiview={}",
            status(), static_cast<int>(rbr::get_game_mode()), rbr::is_using_cockpit_camera(), rbr::is_rendering_3d(), g::cfg.threedof,
            view_flags, eligible, hand_mesh.vertices.size(), g::cfg.quad_view_rendering, dx::multiview_rendering_enabled()));
    }
}

void HandTracking::capture_lighting(IDirect3DDevice9* dev, const M4& game_view)
{
    if (hand_mesh.indices.empty() || hand_lighting || hand_mesh_shaded) {
        return;
    }

    DWORD state;
    if (dev->GetRenderState(D3DRS_ALPHABLENDENABLE, &state) != D3D_OK || state
        || dev->GetRenderState(D3DRS_ZWRITEENABLE, &state) != D3D_OK || !state) {
        return;
    }
    IDirect3DVertexShader9* shader = nullptr;
    if (g::hooks::get_vertex_shader.call(dev, &shader) != D3D_OK || !shader) {
        return;
    }
    shader->Release();

    // RBR's car shaders use these constants for the ambient and directional light.
    glm::vec4 light_ray;
    glm::vec4 diffuse_multiplier;
    glm::vec4 car_lighting;
    glm::vec4 character_lighting;
    if (dev->GetVertexShaderConstantF(41, glm::value_ptr(light_ray), 1) != D3D_OK
        || dev->GetVertexShaderConstantF(68, glm::value_ptr(diffuse_multiplier), 1) != D3D_OK
        || dev->GetVertexShaderConstantF(80, glm::value_ptr(car_lighting), 1) != D3D_OK
        || dev->GetVertexShaderConstantF(93, glm::value_ptr(character_lighting), 1) != D3D_OK) {
        return;
    }

    // Put the sun direction in the same space as the hand normals.
    const auto world_to_tracking = M3(g::flip_z_matrix * rbr::get_horizon_lock_matrix() * game_view);
    const auto direction_to_light = world_to_tracking * -glm::vec3(light_ray);
    const auto direction_length_squared = glm::dot(direction_to_light, direction_to_light);
    const auto ambient = glm::vec3(character_lighting) * car_lighting.x * glm::vec3(diffuse_multiplier);
    const auto diffuse = car_lighting.y * glm::vec3(diffuse_multiplier);
    for (const auto value : { direction_length_squared, ambient.r, ambient.g, ambient.b, diffuse.r, diffuse.g, diffuse.b, car_lighting.w }) {
        if (!std::isfinite(value)) {
            return;
        }
    }

    hand_lighting = HandLighting {
        .direction_to_light = direction_to_light,
        .ambient = ambient,
        .diffuse = direction_length_squared >= 0.000001f ? diffuse : glm::vec3(0.0f),
        .diffuse_floor = car_lighting.w,
    };
}

void HandTracking::log_draw_error(RenderTarget target, const char* operation, HRESULT result)
{
    const auto now = std::chrono::steady_clock::now();
    if (now - last_hand_draw_log[target] >= std::chrono::seconds(5)) {
        last_hand_draw_log[target] = now;
        dbg(std::format("Hand draw failed: {} returned 0x{:08x}; eye={}", operation,
            static_cast<uint32_t>(result), static_cast<int>(target)));
    }
}

static HRESULT set_hand_transform(IDirect3DDevice9* dev, D3DTRANSFORMSTATETYPE state, const M4& matrix)
{
    // The hands are already in OpenXR space, so bypass the game's transform hook.
    const auto value = d3d_from_m4(matrix);
    return g::hooks::set_transform.call(dev, state, &value);
}

void HandTracking::render(IDirect3DDevice9* dev, RenderTarget target, const VRInterface& vr)
{
    if (!should_render_hands() || hand_mesh.indices.empty() || target > FocusRight) {
        return;
    }

    if (!glove_texture) {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_glove_texture_attempt < std::chrono::seconds(5)) {
            return;
        }
        last_glove_texture_attempt = now;

        glove_texture = load_hand_texture(dev, "glove.dds");
        if (!glove_texture) {
            return;
        }
    }

    IDirect3DStateBlock9* saved = nullptr;
    if (const auto result = dev->CreateStateBlock(D3DSBT_ALL, &saved); FAILED(result)) {
        log_draw_error(target, "CreateStateBlock", result);
        return;
    }

    const auto begin_scene = dev->BeginScene();
    // DXVK returns INVALIDCALL if the game already has a scene open.
    if (FAILED(begin_scene) && begin_scene != D3DERR_INVALIDCALL) {
        saved->Release();
        log_draw_error(target, "BeginScene", begin_scene);
        return;
    }

    HRESULT first_failure = D3D_OK;
    const char* failed_operation = "Hand draw setup";
    const auto check = [&](HRESULT result, const char* operation = "Hand draw setup") {
        if (FAILED(result) && SUCCEEDED(first_failure)) {
            first_failure = result;
            failed_operation = operation;
        }
    };

    check(dev->SetVertexShader(nullptr));
    check(dev->SetPixelShader(nullptr));
    check(dev->SetFVF(D3DFVF_XYZ | D3DFVF_DIFFUSE | D3DFVF_TEX1));
    check(set_hand_transform(dev, D3DTS_WORLD, glm::identity<M4>()));
    check(set_hand_transform(dev, D3DTS_VIEW_LEFT, vr.get_pose(target)));
    check(set_hand_transform(dev, D3DTS_PROJECTION_LEFT, vr.get_projection(target)));
    if (dx::multiview_rendering_enabled()) {
        const auto right = render_target_counterpart(target);
        check(set_hand_transform(dev, D3DTS_VIEW_RIGHT, vr.get_pose(right)));
        check(set_hand_transform(dev, D3DTS_PROJECTION_RIGHT, vr.get_projection(right)));
    }

    const auto [width, height] = vr.get_render_resolution(target);
    const D3DVIEWPORT9 viewport { 0, 0, width, height, 0.0f, 1.0f };
    check(dev->SetViewport(&viewport));
    static constexpr std::pair<D3DRENDERSTATETYPE, DWORD> render_states[] {
        { D3DRS_LIGHTING, FALSE },
        { D3DRS_COLORVERTEX, TRUE },
        { D3DRS_FOGENABLE, FALSE },
        { D3DRS_ALPHABLENDENABLE, FALSE },
        { D3DRS_ALPHATESTENABLE, FALSE },
        { D3DRS_STENCILENABLE, FALSE },
        { D3DRS_SCISSORTESTENABLE, FALSE },
        { D3DRS_CLIPPLANEENABLE, 0 },
        { D3DRS_CULLMODE, D3DCULL_NONE },
        { D3DRS_FILLMODE, D3DFILL_SOLID },
        { D3DRS_VERTEXBLEND, D3DVBF_DISABLE },
        { D3DRS_INDEXEDVERTEXBLENDENABLE, FALSE },
        { D3DRS_ZENABLE, D3DZB_TRUE },
        { D3DRS_ZWRITEENABLE, TRUE },
        { D3DRS_ZFUNC, D3DCMP_LESSEQUAL },
        { D3DRS_DEPTHBIAS, 0 },
        { D3DRS_SLOPESCALEDEPTHBIAS, 0 },
        { D3DRS_COLORWRITEENABLE, D3DCOLORWRITEENABLE_RED | D3DCOLORWRITEENABLE_GREEN | D3DCOLORWRITEENABLE_BLUE | D3DCOLORWRITEENABLE_ALPHA },
        { D3DRS_SRGBWRITEENABLE, FALSE },
        { D3DRS_WRAP0, 0 },
    };
    for (const auto& [state, value] : render_states) {
        check(dev->SetRenderState(state, value));
    }
    check(dev->SetTexture(0, glove_texture));
    check(dev->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_MODULATE));
    check(dev->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE));
    check(dev->SetTextureStageState(0, D3DTSS_COLORARG2, D3DTA_DIFFUSE));
    check(dev->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1));
    check(dev->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE));
    check(dev->SetTextureStageState(0, D3DTSS_RESULTARG, D3DTA_CURRENT));
    check(dev->SetTextureStageState(0, D3DTSS_TEXCOORDINDEX, 0));
    check(dev->SetTextureStageState(0, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE));
    check(dev->SetTextureStageState(1, D3DTSS_COLOROP, D3DTOP_DISABLE));
    check(dev->SetTextureStageState(1, D3DTSS_ALPHAOP, D3DTOP_DISABLE));
    check(dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP));
    check(dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP));
    check(dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR));
    check(dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR));
    check(dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_LINEAR));
    check(dev->SetSamplerState(0, D3DSAMP_MIPMAPLODBIAS, 0));
    check(dev->SetSamplerState(0, D3DSAMP_MAXMIPLEVEL, 0));
    check(dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE));

    if (SUCCEEDED(first_failure)) {
        if (!hand_mesh_shaded) {
            shade_hand_mesh(hand_mesh, hand_lighting);
            hand_mesh_shaded = true;
        }
        check(dev->DrawIndexedPrimitiveUP(D3DPT_TRIANGLELIST, 0, static_cast<UINT>(hand_mesh.vertices.size()),
                  static_cast<UINT>(hand_mesh.indices.size() / 3), hand_mesh.indices.data(), D3DFMT_INDEX16,
                  hand_mesh.vertices.data(), sizeof(HandVertex)),
            "DrawIndexedPrimitiveUP");
    }
    if (SUCCEEDED(begin_scene)) {
        check(dev->EndScene(), "EndScene");
    }
    check(saved->Apply(), "RestoreState");
    saved->Release();
    if (FAILED(first_failure)) {
        log_draw_error(target, failed_operation, first_failure);
    }
}
