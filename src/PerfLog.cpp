#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <new>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include "Dx.hpp"
#include "Globals.hpp"
#include "PerfLog.hpp"
#include "Util.hpp"
#include "Version.hpp"

#ifndef OPENRBRVR_COMMIT
#define OPENRBRVR_COMMIT "unknown"
#endif

namespace perflog {
    using clock = std::chrono::steady_clock;

    // Fixed size histogram for percentiles. Memory use does not depend on run length.
    // Bin width 0.05ms, range 0..102.4ms. Longer values land in the last bin, the exact maximum is tracked separately.
    struct Histogram {
        static constexpr float bin_ms = 0.05f;
        static constexpr size_t bins = 2048;

        std::array<uint32_t, bins> counts {};
        uint64_t n = 0;
        double sum = 0.0;
        float max = 0.0f;

        void add(float ms)
        {
            const auto idx = std::min<size_t>(static_cast<size_t>(std::max(ms, 0.0f) / bin_ms), bins - 1);
            counts[idx]++;
            n++;
            sum += ms;
            max = std::max(max, ms);
        }

        double mean() const { return n ? sum / static_cast<double>(n) : 0.0; }

        double percentile(double q) const
        {
            if (n == 0) {
                return 0.0;
            }
            const auto target = std::max<uint64_t>(static_cast<uint64_t>(std::ceil(q * static_cast<double>(n))), 1);
            uint64_t acc = 0;
            for (size_t i = 0; i < bins; i++) {
                acc += counts[i];
                if (acc >= target) {
                    return std::min<double>((static_cast<double>(i) + 0.5) * bin_ms, max);
                }
            }
            return max;
        }
    };

    // The N slowest frames of the run with their position on the driving clock (seconds spent driving since the run started)
    struct Worst {
        static constexpr size_t count = 10;
        struct Entry {
            float ms = 0.0f;
            float t = 0.0f;
            float m = -1.0f; // distance from the start, -1 if unknown
        };
        std::array<Entry, count> entries {};

        void add(float ms, float t, float m)
        {
            if (ms <= entries.back().ms) {
                return;
            }
            size_t i = count - 1;
            while (i > 0 && entries[i - 1].ms < ms) {
                entries[i] = entries[i - 1];
                i--;
            }
            entries[i] = { ms, t, m };
        }

        std::string str() const
        {
            std::string out;
            for (const auto& e : entries) {
                if (e.ms > 0.0f) {
                    out += std::format("{}{:.1f}s", out.empty() ? "" : ";", e.t);
                    if (e.m >= 0.0f) {
                        out += std::format("@{:.0f}m", e.m);
                    }
                    out += std::format("={:.1f}ms", e.ms);
                }
            }
            return out;
        }
    };

    // GPU time segments of a frame, see GpuMark
    constexpr size_t seg_count = 6;
    constexpr std::array<const char*, seg_count> seg_names = { "view_left", "cubemap", "view_right", "focus_left", "focus_right", "post" };

    static int seg_of(GpuMark m)
    {
        switch (m) {
            case GpuMark::CubeMapBegin:
            case GpuMark::LeftEnd: return 0;
            case GpuMark::CubeMapEnd: return 1;
            case GpuMark::RightEnd: return 2;
            case GpuMark::FocusLeftEnd: return 3;
            case GpuMark::FocusRightEnd: return 4;
            case GpuMark::FrameEnd: return 5;
            default: return -1;
        }
    }

    struct SecondRow {
        uint32_t t;
        uint32_t frames;
        float cpu_mean, cpu_max;
        float gpu_mean, gpu_max;
        uint32_t gpu_samples;
        float draws_mean;
        std::array<float, seg_count> seg_mean;
        rbr::CarProgress progress;
    };

    // Timestamp queries for the GPU segments. A small ring of frames so that reading the results
    // never waits for the GPU: a frame's results are read a few frames later.
    struct GpuProfiler {
        static constexpr size_t ring = 4;
        static constexpr size_t max_marks = 12;
        struct Slot {
            std::array<IDirect3DQuery9*, max_marks> ts {};
            std::array<int8_t, max_marks> seg {};
            IDirect3DQuery9* disjoint = nullptr;
            IDirect3DQuery9* freq = nullptr;
            uint8_t n = 0;
            enum class State { Free, Recording, Pending } state = State::Free;
        };
        IDirect3DDevice9* dev = nullptr;
        std::array<Slot, ring> slots {};
        size_t cur = 0;
        bool ok = false;

        bool init(IDirect3DDevice9* d)
        {
            dev = d;
            ok = d != nullptr;
            for (auto& s : slots) {
                s = Slot {};
                for (auto& q : s.ts) {
                    ok = ok && d->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &q) == D3D_OK;
                }
                ok = ok && d->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &s.disjoint) == D3D_OK;
                ok = ok && d->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &s.freq) == D3D_OK;
            }
            if (!ok) {
                release();
            }
            return ok;
        }

        void release()
        {
            for (auto& s : slots) {
                for (auto& q : s.ts) {
                    if (q) {
                        q->Release();
                        q = nullptr;
                    }
                }
                if (s.disjoint) {
                    s.disjoint->Release();
                }
                if (s.freq) {
                    s.freq->Release();
                }
                s = Slot {};
            }
            ok = false;
            dev = nullptr;
        }
    };

    struct Run {
        bool active = false;
        std::time_t start_time = 0;
        clock::time_point start;
        clock::time_point last_update;
        double paused_s = 0.0;

        // Snapshot of the render settings at the start of the run
        uint32_t stage_id = 0;
        uint32_t car_id = 0;
        std::string context;
        uint32_t res[4][2] = {};
        float supersampling = 1.0f;
        int msaa = 0;
        int peripheral_msaa = 0;
        bool quad_view = false;
        bool multiview = false;
        std::string runtime;
        std::string runtime_info;
        bool detail = false;

        uint64_t frames = 0;
        uint64_t over_budget = 0;
        uint64_t over_70 = 0;
        uint64_t budget_frames = 0; // frames for which a frame budget was known
        double budget_sum = 0.0;
        double hmd_period_sum = 0.0;
        uint64_t hmd_period_frames = 0;
        uint64_t late_frames = 0;
        uint64_t skipped_frames = 0;
        float last_gpu_ms = 0.0f;
        Histogram cpu, gpu, frame, interval, wait, present;
        Worst worst_frame, worst_interval;
        rbr::CarProgress progress {};
        bool has_progress = false;
        rbr::Conditions conditions {};
        bool has_conditions = false;
        float start_pos_m = -1.0f;
        bool finished = false;
        float finished_at_s = 0.0f;
        float finish_time_s = 0.0f;
        float finish_pos_m = 0.0f;

        bool prev_valid = false;
        clock::time_point prev_frame_start;

        // GPU segments and draw calls
        std::array<Histogram, seg_count> seg;
        std::array<uint64_t, seg_count> seg_frames {};
        Histogram seg_total;
        uint64_t seg_dropped = 0;
        uint64_t seg_invalid = 0;
        uint64_t draw_frames = 0;
        uint64_t draws_sum = 0, draws_max = 0;
        uint64_t prims_sum = 0, prims_max = 0;

        // Settings at the start of the run (snapshot hashes and extracted values)
        std::vector<std::pair<std::string, std::string>> settings;

        // nvidia-smi sampler
        HANDLE sampler_process = nullptr;
        std::string sampler_file;

        // Per-second aggregation, only used with perfLogDetail
        std::vector<SecondRow> rows;
        uint32_t sec_frames = 0, sec_gpu_samples = 0;
        double sec_cpu_sum = 0, sec_gpu_sum = 0;
        float sec_cpu_max = 0, sec_gpu_max = 0;
        uint64_t sec_draws = 0;
        std::array<double, seg_count> sec_seg_sum {};
        std::array<uint32_t, seg_count> sec_seg_n {};
        uint32_t next_second = 1;
    };

    static Run run;
    static GpuProfiler profiler;

    // Run is large (histograms), reset it in place instead of through a temporary on the stack
    static void reset_run()
    {
        run.~Run();
        new (&run) Run();
    }
    constexpr size_t max_detail_rows = 4 * 3600;
    constexpr uint64_t min_frames = 30;

    static std::filesystem::path perf_dir()
    {
        return std::filesystem::path("Plugins") / "openRBRVR" / "perf";
    }

    static std::string iso_utc(std::time_t t)
    {
        std::tm tm {};
        gmtime_s(&tm, &t);
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
        return buf;
    }

    static float drive_clock(clock::time_point now)
    {
        return static_cast<float>(std::chrono::duration<double>(now - run.start).count() - run.paused_s);
    }

    static std::string stamp_utc(std::time_t t)
    {
        std::tm tm {};
        gmtime_s(&tm, &t);
        char buf[32];
        std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
        return buf;
    }

    static std::string fnv1a64(const std::string& data)
    {
        uint64_t h = 1469598103934665603ull;
        for (unsigned char c : data) {
            h ^= c;
            h *= 1099511628211ull;
        }
        return std::format("{:016x}", h);
    }

    static std::string read_file(const std::filesystem::path& p)
    {
        std::ifstream f(p, std::ios::binary);
        if (!f.good()) {
            return {};
        }
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }

    // Lowercase "section.key" = value pairs of the given ini sections
    static std::vector<std::pair<std::string, std::string>> ini_sections(const std::string& text, std::initializer_list<std::string_view> sections)
    {
        std::vector<std::pair<std::string, std::string>> out;
        std::string section;
        size_t pos = 0;
        while (pos < text.size()) {
            auto end = text.find('\n', pos);
            if (end == std::string::npos) {
                end = text.size();
            }
            std::string line = text.substr(pos, end - pos);
            pos = end + 1;
            std::erase(line, '\r');
            for (auto& c : line) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            if (line.empty() || line[0] == ';' || line[0] == '#') {
                continue;
            }
            if (line[0] == '[') {
                section = line.substr(1, line.find(']') - 1);
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos || std::ranges::find(sections, std::string_view(section)) == sections.end()) {
                continue;
            }
            out.emplace_back(section + "." + line.substr(0, eq), line.substr(eq + 1));
        }
        return out;
    }

    // Config files whose content is kept for each run. Each distinct version is stored once as
    // perf/snapshots/<name>-<hash>.txt and the run record gets the hash, so settings changes
    // between runs can be found later. Do not add files with credentials (RallySimFans.ini).
    static constexpr std::array<std::pair<const char*, const char*>, 3> snapshot_files = { {
        { "rbrhud", "Plugins\\RBRHUD\\rbrhud.ini" },
        { "rbr", "RichardBurnsRally.ini" },
        { "openrbrvr", "Plugins\\openRBRVR.toml" },
    } };

    static void snapshot_settings()
    {
        std::error_code ec;
        const auto dir = perf_dir() / "snapshots";
        std::filesystem::create_directories(dir, ec);
        std::string rbrhud;
        for (const auto& [name, path] : snapshot_files) {
            const auto text = read_file(path);
            const auto hash = text.empty() ? std::string() : fnv1a64(text);
            if (!hash.empty()) {
                const auto out = dir / std::format("{}-{}.txt", name, hash);
                if (!std::filesystem::exists(out, ec)) {
                    std::ofstream(out, std::ios::binary) << text;
                }
            }
            run.settings.emplace_back(std::format("snapshot_{}", name), hash);
            if (std::string_view(name) == "rbrhud") {
                rbrhud = text;
            }
        }

        // RBRHUD PostFX and rendering options: the main ones as columns, all keys of both sections in one text field
        const auto kv = ini_sections(rbrhud, { "postfx", "rendering" });
        const auto get = [&](std::string_view key) {
            auto it = std::ranges::find_if(kv, [&](const auto& p) { return p.first == key; });
            return it != kv.end() ? it->second : std::string();
        };
        for (const std::string_view key : { "postfx.preset", "postfx.aatype", "postfx.aaquality", "postfx.sharpening", "postfx.motionblur", "postfx.depthoffield", "postfx.bloom", "rendering.stagenormalmaps" }) {
            std::string col = "rbrhud_" + std::string(key);
            std::ranges::replace(col, '.', '_');
            run.settings.emplace_back(col, get(key));
        }
        std::string all;
        for (const auto& [k, v] : kv) {
            all += (all.empty() ? "" : ";") + k + "=" + v;
        }
        run.settings.emplace_back("rbrhud_settings", all);
    }

    // Optional GPU state sampler: nvidia-smi writes clocks, load, temperature, power and the clock
    // limit reasons every 500ms to its own CSV for the duration of the run. A job object makes sure
    // it ends with the game, even if the game crashes.
    static HANDLE sampler_job = nullptr;

    static void start_sampler()
    {
        char windir[MAX_PATH];
        if (!GetSystemWindowsDirectoryA(windir, MAX_PATH)) {
            return;
        }
        // RBR is a 32-bit process: System32 is redirected, Sysnative is the real one
        std::error_code ec;
        std::filesystem::path exe = std::filesystem::path(windir) / "Sysnative" / "nvidia-smi.exe";
        if (!std::filesystem::exists(exe, ec)) {
            exe = std::filesystem::path(windir) / "System32" / "nvidia-smi.exe";
            if (!std::filesystem::exists(exe, ec)) {
                return;
            }
        }
        if (!sampler_job) {
            sampler_job = CreateJobObjectA(nullptr, nullptr);
            if (sampler_job) {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
                info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                SetInformationJobObject(sampler_job, JobObjectExtendedLimitInformation, &info, sizeof(info));
            }
        }
        std::filesystem::create_directories(perf_dir(), ec);
        const auto name = std::format("stage{}-{}-gpu.csv", run.stage_id, stamp_utc(run.start_time));
        const auto out = std::filesystem::absolute(perf_dir() / name, ec);
        std::string cmd = std::format(
            "\"{}\" --query-gpu=timestamp,clocks.gr,clocks.mem,utilization.gpu,utilization.memory,temperature.gpu,power.draw,power.limit,memory.used,pstate,clocks_event_reasons.active --format=csv,nounits -lms 500 -f \"{}\"",
            exe.string(), out.string());
        STARTUPINFOA si {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi {};
        if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
            if (sampler_job) {
                AssignProcessToJobObject(sampler_job, pi.hProcess);
            }
            ResumeThread(pi.hThread);
            CloseHandle(pi.hThread);
            run.sampler_process = pi.hProcess;
            run.sampler_file = name;
        } else {
            dbg("perflog: failed to start nvidia-smi");
        }
    }

    static void stop_sampler()
    {
        if (run.sampler_process) {
            TerminateProcess(run.sampler_process, 0);
            WaitForSingleObject(run.sampler_process, 500);
            CloseHandle(run.sampler_process);
            run.sampler_process = nullptr;
        }
    }

    // Summary of the run's nvidia-smi CSV
    static void sampler_fields(std::vector<std::pair<std::string, std::string>>& f)
    {
        struct Stat {
            double sum = 0, min = 1e300, max = -1e300;
            uint64_t n = 0;
            void add(double v)
            {
                sum += v;
                min = std::min(min, v);
                max = std::max(max, v);
                n++;
            }
        };
        Stat clock_gr, util, temp, power;
        double power_limit = 0, mem_max = 0;
        uint64_t samples = 0, limited = 0, reasons_or = 0;
        if (!run.sampler_file.empty()) {
            std::ifstream in(perf_dir() / run.sampler_file);
            std::string line;
            std::getline(in, line); // header
            while (std::getline(in, line)) {
                std::vector<std::string> c;
                size_t pos = 0;
                while (pos <= line.size()) {
                    auto end = line.find(',', pos);
                    if (end == std::string::npos) {
                        end = line.size();
                    }
                    auto v = line.substr(pos, end - pos);
                    std::erase_if(v, [](char ch) { return ch == ' ' || ch == '\r'; });
                    c.push_back(v);
                    pos = end + 1;
                }
                if (c.size() < 11) {
                    continue;
                }
                try {
                    const auto reasons = std::stoull(c[10], nullptr, 16);
                    clock_gr.add(std::stod(c[1]));
                    util.add(std::stod(c[3]));
                    temp.add(std::stod(c[5]));
                    power.add(std::stod(c[6]));
                    power_limit = std::stod(c[7]);
                    mem_max = std::max(mem_max, std::stod(c[8]));
                    reasons_or |= reasons;
                    // 0x1 is "GPU idle", everything else limits the clocks
                    limited += (reasons & ~1ull) != 0;
                    samples++;
                } catch (...) {
                }
            }
        }
        const auto mean = [](const Stat& s) { return s.n ? std::format("{:.1f}", s.sum / static_cast<double>(s.n)) : std::string(); };
        const auto mx = [](const Stat& s) { return s.n ? std::format("{:.1f}", s.max) : std::string(); };
        f.emplace_back("smi_samples", std::to_string(samples));
        f.emplace_back("gpu_clock_mean_mhz", mean(clock_gr));
        f.emplace_back("gpu_clock_min_mhz", clock_gr.n ? std::format("{:.0f}", clock_gr.min) : "");
        f.emplace_back("gpu_util_mean_pct", mean(util));
        f.emplace_back("gpu_util_max_pct", mx(util));
        f.emplace_back("gpu_temp_max_c", mx(temp));
        f.emplace_back("gpu_power_mean_w", mean(power));
        f.emplace_back("gpu_power_max_w", mx(power));
        f.emplace_back("gpu_power_limit_w", samples ? std::format("{:.0f}", power_limit) : "");
        f.emplace_back("gpu_mem_used_max_mib", samples ? std::format("{:.0f}", mem_max) : "");
        f.emplace_back("gpu_clock_limited_pct", samples ? std::format("{:.1f}", 100.0 * static_cast<double>(limited) / static_cast<double>(samples)) : "");
        f.emplace_back("gpu_clock_limit_reasons", samples ? std::format("0x{:x}", reasons_or) : "");
        f.emplace_back("gpu_file", run.sampler_file);
    }

    // Read the timestamp results of finished frames. Never waits for the GPU.
    static void collect_gpu_segments()
    {
        for (size_t k = 0; k < GpuProfiler::ring; k++) {
            auto& s = profiler.slots[(profiler.cur + 1 + k) % GpuProfiler::ring];
            if (s.state != GpuProfiler::Slot::State::Pending) {
                continue;
            }
            BOOL disjoint = TRUE;
            uint64_t freq = 0;
            if (s.disjoint->GetData(&disjoint, sizeof(disjoint), 0) != S_OK || s.freq->GetData(&freq, sizeof(freq), 0) != S_OK) {
                continue;
            }
            std::array<uint64_t, GpuProfiler::max_marks> ts {};
            bool ready = true;
            for (size_t i = 0; i < s.n && ready; i++) {
                ready = s.ts[i]->GetData(&ts[i], sizeof(uint64_t), 0) == S_OK;
            }
            if (!ready) {
                continue;
            }
            s.state = GpuProfiler::Slot::State::Free;
            bool written = true;
            for (size_t i = 0; i < s.n; i++) {
                written = written && ts[i] != 0;
            }
            // Unwritten timestamps (0) or a frame longer than a second: the result is not usable
            if (disjoint || freq == 0 || s.n < 2 || !written || ts[s.n - 1] < ts[0] || ts[s.n - 1] - ts[0] > freq) {
                run.seg_invalid++;
                continue;
            }
            std::array<double, seg_count> ms {};
            std::array<bool, seg_count> seen {};
            for (size_t i = 1; i < s.n; i++) {
                if (ts[i] < ts[i - 1] || s.seg[i] < 0) {
                    continue;
                }
                ms[s.seg[i]] += 1000.0 * static_cast<double>(ts[i] - ts[i - 1]) / static_cast<double>(freq);
                seen[s.seg[i]] = true;
            }
            for (size_t i = 0; i < seg_count; i++) {
                if (seen[i]) {
                    run.seg[i].add(static_cast<float>(ms[i]));
                    run.seg_frames[i]++;
                    run.sec_seg_sum[i] += ms[i];
                    run.sec_seg_n[i]++;
                }
            }
            run.seg_total.add(static_cast<float>(1000.0 * static_cast<double>(ts[s.n - 1] - ts[0]) / static_cast<double>(freq)));
        }
    }

    bool is_recording();

    void gpu_mark(GpuMark mark)
    {
        if (!profiler.ok || !run.active || profiler.dev != g::d3d_dev) {
            return;
        }
        if (mark == GpuMark::FrameBegin) {
            if (!is_recording()) {
                return;
            }
            collect_gpu_segments();
            profiler.cur = (profiler.cur + 1) % GpuProfiler::ring;
            auto& s = profiler.slots[profiler.cur];
            if (s.state != GpuProfiler::Slot::State::Free) {
                // The results of this slot never arrived, or its frame never ended
                run.seg_dropped++;
            }
            s.n = 0;
            s.state = GpuProfiler::Slot::State::Free;
            if (s.disjoint->Issue(D3DISSUE_BEGIN) == D3D_OK && s.ts[0]->Issue(D3DISSUE_END) == D3D_OK) {
                s.seg[0] = -1;
                s.n = 1;
                s.state = GpuProfiler::Slot::State::Recording;
            }
            return;
        }
        auto& s = profiler.slots[profiler.cur];
        if (s.state != GpuProfiler::Slot::State::Recording || s.n >= GpuProfiler::max_marks) {
            return;
        }
        if (s.ts[s.n]->Issue(D3DISSUE_END) != D3D_OK) {
            s.state = GpuProfiler::Slot::State::Free;
            return;
        }
        s.seg[s.n++] = static_cast<int8_t>(seg_of(mark));
        if (mark == GpuMark::FrameEnd) {
            if (s.freq->Issue(D3DISSUE_END) == D3D_OK && s.disjoint->Issue(D3DISSUE_END) == D3D_OK) {
                s.state = GpuProfiler::Slot::State::Pending;
            } else {
                s.state = GpuProfiler::Slot::State::Free;
            }
        }
    }

    static void start_run(uint32_t stage_id, uint32_t car_id)
    {
        if (!g::vr) {
            return;
        }
        reset_run();
        run.active = true;
        run.start_time = std::time(nullptr);
        run.start = run.last_update = clock::now();
        run.stage_id = stage_id;
        run.car_id = car_id;
        run.detail = g::cfg.perf_log_detail;
        run.has_conditions = rbr::get_conditions(run.conditions);
        if (run.detail) {
            run.rows.reserve(max_detail_rows); // no reallocations while driving
        }

        const auto ctx = g::vr->get_current_render_context();
        run.context = g::vr->get_current_render_context_name();
        run.quad_view = g::vr->is_using_quad_view_rendering();
        run.multiview = dx::multiview_rendering_enabled();
        run.runtime = g::vr->get_runtime_type() == OPENVR ? "openvr" : "openxr";
        run.runtime_info = g::vr->get_runtime_info();
        run.msaa = static_cast<int>(ctx->msaa);
        run.peripheral_msaa = run.quad_view ? static_cast<int>(g::cfg.peripheral_msaa) : 0;
        const auto cfg_ctx = g::cfg.gfx.find(run.context);
        run.supersampling = cfg_ctx != g::cfg.gfx.end() ? cfg_ctx->second.supersampling : g::cfg.supersampling;
        for (auto tgt : { LeftEye, RightEye, FocusLeft, FocusRight }) {
            const auto [w, h] = g::vr->get_render_resolution(tgt);
            run.res[tgt][0] = w;
            run.res[tgt][1] = h;
        }

        snapshot_settings();
        if (g::cfg.perf_log_gpu_segments && (!profiler.ok || profiler.dev != g::d3d_dev)) {
            profiler.release();
            profiler.init(g::d3d_dev);
        }
        draw_calls = 0;
        draw_primitives = 0;
        if (g::cfg.perf_log_gpu_sampler) {
            start_sampler();
        }
    }

    bool is_recording()
    {
        return run.active && rbr::get_game_mode() == rbr::GameMode::Driving;
    }

    void update(rbr::GameMode mode, uint32_t stage_id, uint32_t car_id)
    {
        if (!g::cfg.perf_log) {
            if (run.active) {
                end_run("disabled");
            }
            return;
        }

        if (run.active) {
            const auto now = clock::now();
            if (mode != rbr::GameMode::Driving) {
                const auto dt = std::chrono::duration<double>(now - run.last_update).count();
                run.paused_s += dt;
                run.prev_valid = false;
            }
            run.last_update = now;

            // Pause, replay, blackout and the start countdown are part of the run, everything else ends it
            const char* reason = nullptr;
            if (stage_id != run.stage_id) {
                reason = "stage_change";
            } else if (mode == rbr::GameMode::End) {
                reason = "finish";
            } else if (mode == rbr::GameMode::PreStage) {
                reason = "restart";
            } else if (mode == rbr::GameMode::MainMenu) {
                reason = "menu";
            } else if (mode == rbr::GameMode::Loading) {
                reason = "loading";
            } else if (mode == rbr::GameMode::Exiting || mode == rbr::GameMode::Quit) {
                reason = "quit";
            }
            if (reason) {
                end_run(reason);
            }
        }

        if (!run.active && mode == rbr::GameMode::Driving) {
            start_run(stage_id, car_id);
        }
    }

    static void flush_second()
    {
        if (run.sec_frames == 0) {
            return;
        }
        if (run.rows.size() < max_detail_rows) {
            run.rows.push_back(SecondRow {
                .t = run.next_second,
                .frames = run.sec_frames,
                .cpu_mean = static_cast<float>(run.sec_cpu_sum / run.sec_frames),
                .cpu_max = run.sec_cpu_max,
                .gpu_mean = run.sec_gpu_samples ? static_cast<float>(run.sec_gpu_sum / run.sec_gpu_samples) : 0.0f,
                .gpu_max = run.sec_gpu_max,
                .gpu_samples = run.sec_gpu_samples,
                .draws_mean = static_cast<float>(run.sec_draws) / static_cast<float>(run.sec_frames),
                .seg_mean = [] {
                    std::array<float, seg_count> m {};
                    for (size_t i = 0; i < seg_count; i++) {
                        m[i] = run.sec_seg_n[i] ? static_cast<float>(run.sec_seg_sum[i] / run.sec_seg_n[i]) : 0.0f;
                    }
                    return m;
                }(),
                .progress = run.progress,
            });
        }
        run.sec_draws = 0;
        run.sec_seg_sum = {};
        run.sec_seg_n = {};
        run.sec_frames = run.sec_gpu_samples = 0;
        run.sec_cpu_sum = run.sec_gpu_sum = 0;
        run.sec_cpu_max = run.sec_gpu_max = 0;
    }

    void on_stage_finished(float finish_time_s)
    {
        if (!run.active || run.finished) {
            return;
        }
        run.finished = true;
        run.finished_at_s = drive_clock(clock::now());
        run.finish_time_s = finish_time_s;
        if (run.has_progress) {
            run.finish_pos_m = run.progress.dist_from_start_m;
        }
        flush_second();
    }

    void on_frame(const FrameSample& s)
    {
        auto& r = run;
        if (r.finished) {
            return;
        }
        const bool has_gpu = s.gpu_ms > 0.0f;
        const float interval_ms = r.prev_valid ? std::chrono::duration<float, std::milli>(s.frame_start - r.prev_frame_start).count() : 0.0f;
        r.prev_valid = true;
        r.prev_frame_start = s.frame_start;

        if (r.detail) {
            const auto elapsed = static_cast<uint32_t>(std::chrono::duration<double>(s.frame_end - r.start).count());
            if (elapsed >= r.next_second) {
                flush_second();
                r.next_second = elapsed + 1;
            }
            r.sec_frames++;
            r.sec_cpu_sum += s.cpu_ms;
            r.sec_cpu_max = std::max(r.sec_cpu_max, s.cpu_ms);
            if (has_gpu) {
                r.sec_gpu_samples++;
                r.sec_gpu_sum += s.gpu_ms;
                r.sec_gpu_max = std::max(r.sec_gpu_max, s.gpu_ms);
            }
        }

        const uint64_t draws = draw_calls;
        const uint64_t prims = draw_primitives;
        draw_calls = 0;
        draw_primitives = 0;
        r.draw_frames++;
        r.draws_sum += draws;
        r.draws_max = std::max(r.draws_max, draws);
        r.prims_sum += prims;
        r.prims_max = std::max(r.prims_max, prims);
        r.sec_draws += draws;

        r.frames++;
        r.cpu.add(s.cpu_ms);
        if (has_gpu) {
            r.gpu.add(s.gpu_ms);
            // The GPU time is not available for every frame with OpenXR, carry the last value over like the debug overlay does
            r.last_gpu_ms = s.gpu_ms;
        }
        if (interval_ms > 0.0f) {
            r.interval.add(interval_ms);
        }
        if (s.wait_ms > 0.0f) {
            r.wait.add(s.wait_ms);
        }
        if (s.present_ms > 0.0f) {
            r.present.add(s.present_ms);
        }

        // Same definition of frame time as the "FPS only" debug overlay
        const auto frame_ms = std::max(s.cpu_ms, r.last_gpu_ms);
        r.frame.add(frame_ms);
        const auto t = drive_clock(s.frame_end);
        r.has_progress = rbr::get_car_progress(r.progress) || r.has_progress;
        if (r.has_progress && r.start_pos_m < 0.0f) {
            r.start_pos_m = r.progress.dist_from_start_m;
        }
        const float m = r.has_progress ? r.progress.dist_from_start_m : -1.0f;
        r.worst_frame.add(frame_ms, t, m);
        r.worst_interval.add(interval_ms, t, m);

        // Frame budget: HMD display period if the runtime tells it, otherwise the highest FPS seen (like the overlay)
        const float period = g::vr->get_display_period_ms();
        float budget = period;
        if (period > 0.0f) {
            r.hmd_period_sum += period;
            r.hmd_period_frames++;
        } else if (g::target_fps > 0) {
            budget = 1000.0f / static_cast<float>(g::target_fps);
        }
        if (budget > 0.0f) {
            r.budget_frames++;
            r.budget_sum += budget;
            r.over_budget += frame_ms > budget;
            r.over_70 += frame_ms > budget * 0.7f;
        }

        r.late_frames += s.late || (period > 0.0f && s.display_delta_ms > period * 1.5f);
        r.skipped_frames += s.skipped;
    }

    using Fields = std::vector<std::pair<std::string, std::string>>;

    static void stat_fields(Fields& f, const std::string& name, const Histogram& h)
    {
        f.emplace_back(name + "_mean_ms", std::format("{:.2f}", h.mean()));
        f.emplace_back(name + "_p50_ms", std::format("{:.2f}", h.percentile(0.50)));
        f.emplace_back(name + "_p90_ms", std::format("{:.2f}", h.percentile(0.90)));
        f.emplace_back(name + "_p99_ms", std::format("{:.2f}", h.percentile(0.99)));
        f.emplace_back(name + "_max_ms", std::format("{:.2f}", h.max));
    }

    // Make a string safe to put into an unquoted CSV field and a JSON string
    static std::string clean(std::string s)
    {
        std::erase(s, '\0');
        for (auto& c : s) {
            if (c == ',' || c == '\n' || c == '\r') {
                c = ';';
            } else if (c == '"' || c == '\\') {
                c = '\'';
            }
        }
        return s;
    }

    // Everything else is written as a JSON number, or null if empty
    static bool is_text_field(const std::string& key)
    {
        constexpr std::array text = {
            "timestamp", "end_timestamp", "end_local_date", "end_local_time", "version", "commit", "dxvk", "xr_runtime", "gpu",
            "stage_name", "end_reason", "render_context", "res_left", "res_right", "res_focus_left", "res_focus_right",
            "qvf_user_settings", "runtime", "budget_source", "worst_frames", "worst_intervals", "detail_file",
            "gpu_clock_limit_reasons", "gpu_file", "rbrhud_settings", "track_setting"
        };
        return std::ranges::find(text, key) != text.end() || key.starts_with("snapshot_")
            || (key.starts_with("rbrhud_postfx_") || key.starts_with("rbrhud_rendering_"));
    }

    // Stage name, length and surface from Maps\Tracks.ini
    static void stage_info(Fields& f, uint32_t stage_id)
    {
        std::string name, length, surface;
        try {
            ini::IniFile tracks("Maps\\Tracks.ini");
            const auto section = std::format("Map{:02}", stage_id);
            if (tracks.find(section) != tracks.end()) {
                const auto get = [&](const char* key) {
                    auto it = tracks[section].find(key);
                    return it != tracks[section].end() ? it->second.as<std::string>() : std::string();
                };
                const auto unquote = [](std::string s) {
                    std::erase(s, '"');
                    return s;
                };
                name = unquote(get("StageName"));
                length = get("Length");
                surface = get("Surface");
            }
        } catch (...) {
            dbg("Failed to read stage info from Tracks.ini");
        }
        f.emplace_back("stage_name", clean(name));
        f.emplace_back("stage_length_km", clean(length));
        f.emplace_back("stage_surface", clean(surface));
    }

    // User overrides of the Quad-Views-Foveated layer, flattened to one line with the section name as a prefix
    // (`SteamVR.peripheral_multiplier=0.85`). Empty if there are none.
    static std::string qvf_user_settings()
    {
        char* appdata = nullptr;
        size_t len = 0;
        std::string out;
        if (_dupenv_s(&appdata, &len, "LOCALAPPDATA") == 0 && appdata) {
            std::ifstream f(std::filesystem::path(appdata) / "Quad-Views-Foveated" / "settings.cfg");
            std::string line, section;
            while (std::getline(f, line)) {
                if (line.empty() || line[0] == '#' || line[0] == ';') {
                    continue;
                }
                if (line[0] == '[') {
                    section = line.substr(1, line.find(']') - 1) + ".";
                } else {
                    out += (out.empty() ? "" : ";") + section + line;
                }
            }
            free(appdata);
        }
        return clean(out);
    }

    static void gpu_info(Fields& f)
    {
        std::string name;
        IDirect3D9* d3d = nullptr;
        if (g::d3d_dev && g::d3d_dev->GetDirect3D(&d3d) == D3D_OK && d3d) {
            D3DADAPTER_IDENTIFIER9 id {};
            if (d3d->GetAdapterIdentifier(D3DADAPTER_DEFAULT, 0, &id) == D3D_OK) {
                name = id.Description;
            }
            d3d->Release();
        }
        f.emplace_back("gpu", clean(name));
    }

    static void append_records(const Fields& f)
    {
        const auto dir = perf_dir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        const auto csv_path = dir / "runs.csv";
        std::string header;
        for (size_t i = 0; i < f.size(); i++) {
            header += (i ? "," : "") + f[i].first;
        }
        if (std::filesystem::exists(csv_path, ec)) {
            std::string first;
            std::getline(std::ifstream(csv_path) >> std::ws, first);
            std::erase(first, '\r');
            if (!first.empty() && first != header) {
                // The columns changed (new plugin version): start a new file, keep the old one
                std::filesystem::rename(csv_path, dir / std::format("runs-{}.csv", stamp_utc(std::time(nullptr))), ec);
            }
        }
        const auto write_header = !std::filesystem::exists(csv_path, ec) || std::filesystem::file_size(csv_path, ec) == 0;
        if (std::ofstream csv(csv_path, std::ios::app); csv.good()) {
            if (write_header) {
                for (size_t i = 0; i < f.size(); i++) {
                    csv << (i ? "," : "") << f[i].first;
                }
                csv << '\n';
            }
            for (size_t i = 0; i < f.size(); i++) {
                csv << (i ? "," : "") << f[i].second;
            }
            csv << '\n';
        } else {
            dbg("Failed to write perf/runs.csv");
        }

        if (std::ofstream json(dir / "runs.jsonl", std::ios::app); json.good()) {
            json << '{';
            for (size_t i = 0; i < f.size(); i++) {
                json << (i ? "," : "") << '"' << f[i].first << "\":";
                if (is_text_field(f[i].first)) {
                    json << '"' << f[i].second << '"';
                } else {
                    json << (f[i].second.empty() ? "null" : f[i].second);
                }
            }
            json << "}\n";
        } else {
            dbg("Failed to write perf/runs.jsonl");
        }
    }

    // Driven length of the stage: from the start position to the finish line if the run was finished,
    // otherwise the rounded length from Tracks.ini
    static float stage_length_m()
    {
        if (run.finished && run.has_progress && run.start_pos_m >= 0.0f && run.finish_pos_m > run.start_pos_m) {
            return run.finish_pos_m - run.start_pos_m;
        }
        try {
            ini::IniFile tracks("Maps\\Tracks.ini");
            const auto section = std::format("Map{:02}", run.stage_id);
            if (tracks.find(section) != tracks.end()) {
                auto it = tracks[section].find("Length");
                if (it != tracks[section].end()) {
                    return 1000.0f * static_cast<float>(std::atof(it->second.as<std::string>().c_str()));
                }
            }
        } catch (...) {
        }
        return 0.0f;
    }

    static std::string write_detail_file()
    {
        const float stage_len_m = run.start_pos_m >= 0.0f ? stage_length_m() : 0.0f;
        std::tm tm {};
        gmtime_s(&tm, &run.start_time);
        char stamp[32];
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
        const auto name = std::format("stage{}-{}.csv", run.stage_id, stamp);

        std::error_code ec;
        std::filesystem::create_directories(perf_dir(), ec);
        if (std::ofstream f(perf_dir() / name); f.good()) {
            f << "t_s,frames,cpu_mean_ms,cpu_max_ms,gpu_mean_ms,gpu_max_ms,gpu_samples,draws_mean";
            for (const auto name : seg_names) {
                f << ",gpu_" << name << "_ms";
            }
            f << ",speed_kmh,dist_from_start_m,dist_to_finish_m,progress_pct,race_time_s";
            f << '\n';
            for (const auto& row : run.rows) {
                f << std::format("{},{},{:.2f},{:.2f},{:.2f},{:.2f},{},{:.0f}", row.t, row.frames, row.cpu_mean, row.cpu_max, row.gpu_mean, row.gpu_max, row.gpu_samples, row.draws_mean);
                for (const auto v : row.seg_mean) {
                    f << std::format(",{:.2f}", v);
                }
                const auto& pr = row.progress;
                const float pct = stage_len_m > 0.0f ? 100.0f * (pr.dist_from_start_m - run.start_pos_m) / stage_len_m : 0.0f;
                f << std::format(",{:.1f},{:.1f},{:.1f},{:.1f},{:.2f}", pr.speed_kmh, pr.dist_from_start_m, pr.dist_to_finish_m, std::clamp(pct, 0.0f, 100.0f), pr.race_time_s);
                f << '\n';
            }
            return name;
        }
        dbg("Failed to write perf detail file");
        return "";
    }

    void end_run(const char* reason)
    {
        if (!run.active) {
            return;
        }
        run.active = false;
        stop_sampler();
        if (std::string_view(reason) != "quit") {
            // On quit the device may already be gone, the process ends anyway
            profiler.release();
        }
        if (run.frames < min_frames) {
            if (!run.sampler_file.empty()) {
                std::error_code ec;
                std::filesystem::remove(perf_dir() / run.sampler_file, ec);
            }
            reset_run();
            return;
        }

        std::string detail_file;
        if (run.detail) {
            flush_second();
            detail_file = write_detail_file();
        }

        const auto now = clock::now();
        const auto duration_s = std::chrono::duration<double>(now - run.start).count();
        const auto budget_ms = run.budget_frames ? run.budget_sum / static_cast<double>(run.budget_frames) : 0.0;
        const auto period_ms = run.hmd_period_frames ? run.hmd_period_sum / static_cast<double>(run.hmd_period_frames) : 0.0;
        const auto pct = [&](uint64_t n) { return run.frames ? 100.0 * static_cast<double>(n) / static_cast<double>(run.frames) : 0.0; };

        Fields f;
        // Keys for joining with other data sources: UTC start, local end time in the same format as the
        // NGPCarMenu RaceStat database (RaceDate, RaceDateTime), stage id and car slot
        const auto end_time = std::time(nullptr);
        std::tm end_local {};
        localtime_s(&end_local, &end_time);
        char end_date[16], end_clock[16];
        std::strftime(end_date, sizeof(end_date), "%Y%m%d", &end_local);
        std::strftime(end_clock, sizeof(end_clock), "%H%M%S", &end_local);

        f.emplace_back("timestamp", iso_utc(run.start_time));
        f.emplace_back("end_timestamp", iso_utc(end_time));
        f.emplace_back("end_local_date", end_date);
        f.emplace_back("end_local_time", end_clock);
        f.emplace_back("version", VERSION_STR);
        f.emplace_back("commit", OPENRBRVR_COMMIT);
        f.emplace_back("dxvk", clean(g::dxvk_version));
        f.emplace_back("xr_runtime", clean(run.runtime_info));
        gpu_info(f);
        f.emplace_back("stage_id", std::to_string(run.stage_id));
        stage_info(f, run.stage_id);
        f.emplace_back("car_id", std::to_string(run.car_id));
        f.emplace_back("end_reason", reason);
        f.emplace_back("duration_s", std::format("{:.1f}", duration_s));
        f.emplace_back("paused_s", std::format("{:.1f}", run.paused_s));
        f.emplace_back("driving_s", std::format("{:.1f}", drive_clock(now)));
        // Car position when the run ended, to check the car info offsets against the stage length
        const auto& pr = run.progress;
        const auto num = [&](float v, const char* fmt) { return run.has_progress ? std::vformat(fmt, std::make_format_args(v)) : std::string(); };
        f.emplace_back("start_dist_m", num(run.start_pos_m, "{:.1f}"));
        f.emplace_back("end_dist_m", num(pr.dist_from_start_m, "{:.1f}"));
        f.emplace_back("end_race_time_s", num(pr.race_time_s, "{:.2f}"));
        // Finish line crossed (HandleResults); the statistics stop there
        f.emplace_back("finished", run.finished ? "1" : "0");
        f.emplace_back("finished_at_s", run.finished ? std::format("{:.1f}", run.finished_at_s) : "");
        f.emplace_back("finish_time_s", run.finished ? std::format("{:.2f}", run.finish_time_s) : "");
        f.emplace_back("finish_dist_m", run.finished && run.has_progress ? std::format("{:.1f}", run.finish_pos_m) : "");
        // Stage conditions from the RSF plugin, read when the run started (again now if that failed)
        if (!run.has_conditions) {
            run.has_conditions = rbr::get_conditions(run.conditions);
        }
        const auto cnum = [&](int v) { return run.has_conditions && v >= 0 ? std::to_string(v) : std::string(); };
        f.emplace_back("time_of_day", cnum(run.conditions.time_of_day));
        f.emplace_back("sky_type", cnum(run.conditions.sky_type));
        f.emplace_back("sky_cloud_type", cnum(run.conditions.sky_cloud_type));
        f.emplace_back("track_setting", run.has_conditions ? clean(run.conditions.track_setting) : "");
        f.emplace_back("frames", std::to_string(run.frames));
        f.emplace_back("render_context", run.context);
        f.emplace_back("res_left", std::format("{}x{}", run.res[LeftEye][0], run.res[LeftEye][1]));
        f.emplace_back("res_right", std::format("{}x{}", run.res[RightEye][0], run.res[RightEye][1]));
        f.emplace_back("res_focus_left", run.quad_view ? std::format("{}x{}", run.res[FocusLeft][0], run.res[FocusLeft][1]) : "");
        f.emplace_back("res_focus_right", run.quad_view ? std::format("{}x{}", run.res[FocusRight][0], run.res[FocusRight][1]) : "");
        f.emplace_back("supersampling", std::format("{:.2f}", run.supersampling));
        f.emplace_back("msaa", std::to_string(run.msaa));
        f.emplace_back("peripheral_msaa", std::to_string(run.peripheral_msaa));
        f.emplace_back("quad_view", run.quad_view ? "1" : "0");
        f.emplace_back("qvf_user_settings", run.quad_view ? qvf_user_settings() : "");
        f.emplace_back("multiview", run.multiview ? "1" : "0");
        f.emplace_back("runtime", run.runtime);
        f.emplace_back("hmd_refresh_hz", period_ms > 0.0 ? std::format("{:.1f}", 1000.0 / period_ms) : "0");
        f.emplace_back("budget_ms", std::format("{:.2f}", budget_ms));
        f.emplace_back("budget_source", run.hmd_period_frames == run.budget_frames && run.budget_frames ? "hmd" : "observed_fps");
        stat_fields(f, "cpu", run.cpu);
        stat_fields(f, "gpu", run.gpu);
        f.emplace_back("gpu_samples", std::to_string(run.gpu.n));
        stat_fields(f, "frame", run.frame);
        stat_fields(f, "interval", run.interval);
        stat_fields(f, "wait", run.wait);
        stat_fields(f, "present", run.present);
        f.emplace_back("over_budget_frames", std::to_string(run.over_budget));
        f.emplace_back("over_budget_pct", std::format("{:.2f}", pct(run.over_budget)));
        f.emplace_back("over_70pct_frames", std::to_string(run.over_70));
        f.emplace_back("over_70pct_pct", std::format("{:.2f}", pct(run.over_70)));
        f.emplace_back("late_frames", std::to_string(run.late_frames));
        f.emplace_back("late_pct", std::format("{:.2f}", pct(run.late_frames)));
        f.emplace_back("skipped_frames", std::to_string(run.skipped_frames));
        for (size_t i = 0; i < seg_count; i++) {
            stat_fields(f, std::string("gpu_") + seg_names[i], run.seg[i]);
            f.emplace_back(std::string("gpu_") + seg_names[i] + "_frames", std::to_string(run.seg_frames[i]));
        }
        stat_fields(f, "gpu_seg_total", run.seg_total);
        f.emplace_back("gpu_seg_frames", std::to_string(run.seg_total.n));
        f.emplace_back("gpu_seg_dropped", std::to_string(run.seg_dropped));
        f.emplace_back("gpu_seg_invalid", std::to_string(run.seg_invalid));
        f.emplace_back("draws_mean", run.draw_frames ? std::format("{:.0f}", static_cast<double>(run.draws_sum) / run.draw_frames) : "");
        f.emplace_back("draws_max", std::to_string(run.draws_max));
        f.emplace_back("prims_mean_k", run.draw_frames ? std::format("{:.1f}", static_cast<double>(run.prims_sum) / run.draw_frames / 1000.0) : "");
        f.emplace_back("prims_max_k", std::format("{:.1f}", static_cast<double>(run.prims_max) / 1000.0));
        sampler_fields(f);
        for (const auto& [k, v] : run.settings) {
            f.emplace_back(k, clean(v));
        }
        f.emplace_back("worst_frames", run.worst_frame.str());
        f.emplace_back("worst_intervals", run.worst_interval.str());
        f.emplace_back("detail_file", detail_file);

        append_records(f);
        reset_run();
    }
}
