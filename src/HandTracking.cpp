#include "HandTracking.hpp"
#include "Globals.hpp"
#include "Util.hpp"
#include <algorithm>
#include <cmath>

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

void HandTracking::initialize(XrInstance instance, XrSystemId system, bool data_source_extension_enabled)
{
    shutdown();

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
    use_unobstructed_source = data_source_extension_enabled;
    dbg(std::format("Hand tracking supported; unobstructed source selection={}", use_unobstructed_source));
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
    tracking_supported = false;
    creation_attempted = false;
    use_unobstructed_source = false;
    create = nullptr;
    destroy = nullptr;
    locate = nullptr;
}

void HandTracking::update(XrSession session, XrSpace reference_space, XrTime time)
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
