#include "GpuTimer.hpp"
#include "Globals.hpp"

GpuTimer::Queries::Queries(IDirect3DDevice9* dev)
    : start(dev, D3DQUERYTYPE_TIMESTAMP)
    , end(dev, D3DQUERYTYPE_TIMESTAMP)
    , freq(dev, D3DQUERYTYPE_TIMESTAMPFREQ)
    , disjoint(dev, D3DQUERYTYPE_TIMESTAMPDISJOINT)
{
}

void GpuTimer::init(IDirect3DDevice9* dev)
{
    release();
    queries.emplace(dev);
    device = dev;
}

void GpuTimer::release()
{
    discard_queries();
    device = nullptr;
}

void GpuTimer::discard_queries()
{
    queries.reset();
    state = State::Idle;
}

void GpuTimer::begin()
{
    if (!(g::cfg.debug || g::cfg.perf_log) || !device || state == State::Pending) {
        return;
    }

    if (!queries) {
        try {
            queries.emplace(device);
        } catch (const std::runtime_error&) {
            // Retry on a subsequent frame if the device is still unavailable
            return;
        }
    }

    // Start a fresh measurement even if the previous frame didn't finish its measurement
    issued_at = std::chrono::steady_clock::now();
    if (queries->disjoint.issue(D3DISSUE_BEGIN) && queries->start.issue(D3DISSUE_END)) {
        state = State::Recording;
    } else {
        discard_queries();
    }
}

void GpuTimer::end()
{
    if (state != State::Recording) {
        return;
    }

    const bool end_issued = queries->end.issue(D3DISSUE_END);
    const bool freq_issued = queries->freq.issue(D3DISSUE_END);
    const bool disjoint_issued = queries->disjoint.issue(D3DISSUE_END);
    if (end_issued && freq_issued && disjoint_issued) {
        state = State::Pending;
    } else {
        discard_queries();
    }
}

float GpuTimer::get_elapsed()
{
    if (state != State::Pending) {
        return 0.0f;
    }

    BOOL disjoint;
    const auto disjoint_hr = queries->disjoint.get_data(&disjoint);
    if (disjoint_hr != S_OK) {
        if (disjoint_hr != S_FALSE) {
            discard_queries();
        }
        return 0.0f;
    }

    uint64_t start, end, freq;
    const auto start_hr = queries->start.get_data(&start);
    const auto end_hr = queries->end.get_data(&end);
    const auto freq_hr = queries->freq.get_data(&freq);
    for (const auto hr : { start_hr, end_hr, freq_hr }) {
        if (hr != S_OK && hr != S_FALSE) {
            discard_queries();
            return 0.0f;
        }
    }

    if (start_hr == S_FALSE || end_hr == S_FALSE || freq_hr == S_FALSE) {
        return 0.0f;
    }

    state = State::Idle;
    // A timestamp of 0 was never written (seen with DXVK when several timestamp queries are in flight),
    // and no frame takes a second on the GPU
    if (disjoint || freq == 0 || start == 0 || end <= start || end - start > freq) {
        return 0.0f;
    }

    // Both GPU timestamps must fall between issuing the start and reading back the end.
    const double elapsed = double(end - start) / double(freq);
    const auto readback_window = std::chrono::duration<double>(std::chrono::steady_clock::now() - issued_at);
    return elapsed <= readback_window.count() ? float(elapsed) : 0.0f;
}
