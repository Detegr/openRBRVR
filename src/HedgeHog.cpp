#include "HedgeHog.hpp"
#include "Globals.hpp"
#include "RBR.hpp"

#include <algorithm>
#include <cmath>
#include <gtc/matrix_access.hpp>
#include <gtc/matrix_inverse.hpp>
#include <optional>

namespace hedgehog {
    static constexpr uint32_t MAIN_VIEW_SLOT = 0;

    static bool culling_enabled = true;

    void __stdcall hedgehog_cull(VisibilityManager* visibility_manager, uint32_t slot)
    {
        if (slot == MAIN_VIEW_SLOT && !culling_enabled) {
            return;
        }
        g::hooks::hedgehog_cull.call(visibility_manager, slot);
    }

    void enable_hedgehog_cull(bool enabled)
    {
        culling_enabled = enabled;
    }

    static CHH_CameraFreeFly* get_cull_camera(CHH_World* world)
    {
        if (!world->culling_enabled || !world->visibility_manager)
            return nullptr;

        // Cull with the camera that is in use
        const auto camera_count = static_cast<uint32_t>(world->cameras_end - world->cameras_begin);
        if (world->active_camera >= camera_count)
            return nullptr;

        return world->cameras_begin[world->active_camera];
    }

    PlaneSet make_view_planes(const M4& projection, const M4& view)
    {
        const auto w = glm::row(projection, 3);
        const auto x = glm::row(projection, 0);
        const auto y = glm::row(projection, 1);
        const auto z = glm::row(projection, 2);
        const auto w_minus_z = w - z;
        const auto reverse_z = z.w > 0.0f;

        // Find the clip planes before applying head movement so rounding doesn't shift the far plane.
        PlaneSet planes { {
            w + x, w - x, w - y, w + y,
            reverse_z ? z : w_minus_z,
            reverse_z ? w_minus_z : z,
        } };
        const auto to_game_view = glm::transpose(view);
        for (auto& plane : planes.planes) {
            const auto normal_length = glm::length(glm::vec3(plane));
            if (normal_length > 0.0f) {
                plane /= normal_length;
            }
            plane = to_game_view * plane;
        }
        return planes;
    }

    static const PlaneSet& make_world_planes(CHH_CameraFreeFly* cam, const PlaneSet& view_planes)
    {
        cam->view_planes.set = view_planes;
        cam->vtbl->to_world_space(cam);
        return cam->world_planes.set;
    }

    static BoxTestResult box_test(const BoundingBox* box, const PlaneSet* set)
    {
        // Same as HedgeHog's box test at 0x100331c0

        const auto center = glm::make_vec3(box->center);
        const auto half_size = glm::make_vec3(box->half_size);
        const auto min = center - half_size;
        const auto max = center + half_size;

        auto result = BoxTestResult::Inside;
        for (const auto& plane : set->planes) {
            const auto normal = glm::vec3(plane);
            const auto negative = glm::lessThan(normal, glm::vec3(0.0f));

            // The box corners furthest along and against the plane normal
            const auto furthest = glm::mix(max, min, negative);
            const auto nearest = glm::mix(min, max, negative);

            if (glm::dot(normal, furthest) + plane.w < 0.0f) {
                return BoxTestResult::Outside;
            }
            if (glm::dot(normal, nearest) + plane.w <= 0.0f) {
                result = BoxTestResult::PartlyInside;
            }
        }

        return result;
    }

    struct DrawDistance {
        glm::vec3 origin;
        float radius;

        bool excludes(const BoundingBox* box) const
        {
            const auto offset = glm::abs(glm::make_vec3(box->center) - origin);
            const auto nearest = glm::max(offset - glm::make_vec3(box->half_size), glm::vec3(0.0f));
            return glm::dot(nearest, nearest) > (radius * radius);
        }
    };

    static BoxTestResult box_test_multiple(const BoundingBox* box, std::span<const PlaneSet> sets, const std::optional<DrawDistance>& draw_distance)
    {
        if (draw_distance && draw_distance->excludes(box)) {
            return BoxTestResult::Outside;
        }

        if (sets.empty()) {
            return BoxTestResult::Inside;
        }

        auto best = BoxTestResult::Outside;
        for (const auto& set : sets) {
            best = std::min(best, box_test(box, &set));
            if (best == BoxTestResult::Inside)
                break;
        }

        return best;
    }

    static void cull_objects(void* p, std::span<const PlaneSet> view_planes, std::optional<std::span<const int32_t>> objects)
    {
        auto* world = static_cast<CHH_World*>(p);
        auto cam = get_cull_camera(world);
        if (!cam) {
            return;
        }

        constexpr size_t max_views = 2;
        PlaneSet sets[max_views];
        const auto count = std::min(view_planes.size(), max_views);
        for (size_t i = 0; i < count; ++i) {
            sets[i] = make_world_planes(cam, view_planes[i]);
        }
        const auto planes = std::span<const PlaneSet>(sets, count);

        auto vis = world->visibility_manager->data;
        if (count == 1 && !objects) {
            // This pointer is set by HedgeHog when running normal culling.
            // Do it here as well because it might be meaningful.
            vis->main_view_planes = cam->world_planes;
        }

        std::optional<DrawDistance> draw_distance;
        if (!planes.empty() && std::isfinite(cam->far_z) && cam->far_z > 0.0f) {
            // The game camera is shared by both eyes and excludes headset movement.
            const auto camera_to_world = glm::affineInverse(glm::make_mat4(cam->view));
            draw_distance = DrawDistance { glm::vec3(camera_to_world[3]), cam->far_z };
        }

        if (!vis->objects_begin) {
            vis->visible_object_count = 0;
            vis->visible_subitem_count = 0;
            return;
        }

        const auto object_count = static_cast<int32_t>(vis->objects_end - vis->objects_begin);

        if (objects) {
            // Only the given objects are tested, so hide the ones the previous cull left visible
            for (const auto i : std::span(vis->visible_object_indices, vis->visible_object_count)) {
                vis->objects_begin[i]->object->visible = 0;
            }
        }

        vis->visible_object_count = 0;
        vis->visible_subitem_count = 0;

        const auto test_object = [&](int32_t i) {
            Object* obj = vis->objects_begin[i]->object;

            const auto hit = box_test_multiple(&obj->box, planes, draw_distance);
            obj->visible = (hit != BoxTestResult::Outside);
            vis->box_test_results[i] = hit;
            if (hit == BoxTestResult::Outside)
                return;

            vis->visible_object_indices[vis->visible_object_count] = i;
            vis->visible_object_count++;

            for (SubItem* sub : std::span(obj->sub_items_begin, obj->sub_items_end)) {
                const auto hit = box_test_multiple(&sub->box, planes, draw_distance);
                vis->subitem_box_test_results[sub->id].box_test_result = hit;

                if (hit == BoxTestResult::Outside)
                    continue;

                vis->visible_subitem_ids[vis->visible_subitem_count] = sub->id;
                vis->visible_subitem_count++;
            }
        };

        if (objects) {
            for (const auto i : *objects) {
                // `i` should always be within these limits,
                // but better be safe than sorry
                if (i >= 0 && i < object_count) {
                    test_object(i);
                }
            }
        } else {
            for (int32_t i = 0; i < object_count; ++i) {
                test_object(i);
            }
        }
    }

    void cull(void* world, std::span<const PlaneSet> view_planes, std::optional<std::span<const int32_t>> objects)
    {
        cull_objects(world, view_planes, objects);
    }

    void show_all(void* world)
    {
        cull_objects(world, { }, std::nullopt);
    }

    std::span<const int32_t> visible_objects(void* p)
    {
        auto* world = static_cast<CHH_World*>(p);
        if (!get_cull_camera(world)) {
            return { };
        }
        auto vis = world->visibility_manager->data;
        return std::span<const int32_t>(vis->visible_object_indices, vis->visible_object_count);
    }
}
