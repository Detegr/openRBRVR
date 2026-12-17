#pragma once

#include <d3d9.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <stdexcept>

template <typename T>
class GpuQuery {
public:
    GpuQuery(IDirect3DDevice9* dev, D3DQUERYTYPE type)
    {
        if (dev->CreateQuery(type, &query) != D3D_OK) {
            throw std::runtime_error("Query initialization failed");
        }
    }
    ~GpuQuery()
    {
        query->Release();
    }

    GpuQuery(const GpuQuery&) = delete;
    GpuQuery& operator=(const GpuQuery&) = delete;

    bool issue(DWORD flags) { return query->Issue(flags) == D3D_OK; }
    HRESULT get_data(T* data) { return query->GetData(data, sizeof(*data), D3DGETDATA_FLUSH); }

private:
    IDirect3DQuery9* query = nullptr;
};

class GpuTimer {
public:
    void init(IDirect3DDevice9* dev);
    void release();

    void begin();
    void end();

    float get_elapsed();

private:
    enum class State { Idle, Recording, Pending };

    struct Queries {
        explicit Queries(IDirect3DDevice9* dev);

        GpuQuery<uint64_t> start;
        GpuQuery<uint64_t> end;
        GpuQuery<uint64_t> freq;
        GpuQuery<BOOL> disjoint;
    };

    void discard_queries();

    State state = State::Idle;
    std::chrono::steady_clock::time_point issued_at;
    IDirect3DDevice9* device = nullptr;
    std::optional<Queries> queries;
};
