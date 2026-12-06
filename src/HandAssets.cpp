#include "HandMesh.hpp"

namespace {
#include "../assets/valve_hands/left.inc"
#include "../assets/valve_hands/right.inc"

    const HandModel models[] {
        { left_vertices, left_indices, left_inverse_bind },
        { right_vertices, right_indices, right_inverse_bind },
    };
}

const HandModel& hand_model(XrHandEXT side)
{
    return models[side == XR_HAND_RIGHT_EXT ? 1 : 0];
}
