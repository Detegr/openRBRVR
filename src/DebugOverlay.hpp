#pragma once

#include "VR.hpp"

namespace debug_overlay {
    void sample(float cpu_ms, const FrameTimingInfo& timing);
    void draw();
    void shutdown();
}
