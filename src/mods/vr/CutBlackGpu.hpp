#pragma once

#include <array>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <thread>

#ifndef CUTBLACK_GPU_PPV
#define CUTBLACK_GPU_PPV(pp) IID_PPV_ARGS(pp)
#endif

namespace cutblack_gpu {

#include "shaders/cutblack_gsel_cs.inc"
#include "shaders/cutblack_gsel_vs.inc"
#include "shaders/cutblack_gsel_ps.inc"

constexpr uint32_t MAGIC_S = 0xAC8CB5E1u;
constexpr uint32_t MAGIC_P = 0xAC8CB9B0u;
constexpr uint32_t GRID_X = 64;
constexpr uint32_t GRID_Y = 24;

struct Rect {
    uint32_t x0{0}, y0{0}, x1{0}, y1{0};
};

struct FrameParams {
    Rect eye[2]{};
    uint32_t thr8{2};
    uint32_t cap{3};
    uint32_t frame{0};
};

struct Record {
    uint32_t frame{0};
    uint32_t src_black{0};
    uint32_t hold{0};
    uint32_t run{0};
    uint32_t src_max8{0};
    uint32_t capped{0};
    uint32_t total_holds{0};
    uint32_t total_black{0};
    uint32_t sub_max8{0};
    uint32_t sub_sum{0};
    uint32_t sub_n{0};
    uint32_t sub_black{0};
    bool valid{false};
};

struct Model {
    uint32_t run{0};

    bool step(bool black, bool allow, uint32_t cap) {
        run = black ? run + 1 : 0;
        return black && allow && cap != 0 && run <= cap;
    }
};

inline DXGI_FORMAT view_format(DXGI_FORMAT f, bool& srgb) {
    srgb = false;
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return DXGI_FORMAT_B8G8R8X8_UNORM;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        srgb = true;
        return f;
    default:
        return f;
    }
}

inline bool viewable(DXGI_FORMAT f) {
    switch (f) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return true;
    default:
        return false;
    }
}

template <class T> inline void rel(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

class Gsel {
public:
    static constexpr uint32_t RING = 8;
    static constexpr uint32_t WORDS = 16;
    static constexpr uint32_t BUF_BYTES = WORDS * 4;
    static constexpr uint32_t REC_BYTES = BUF_BYTES * 2;
    static constexpr uint32_t MAX_VIEWS = 16;
    static constexpr uint32_t SRC_SLOTS = 4;

    uint64_t dropped{0};
    uint64_t bad_records{0};
    const char* last_error{""};

    ~Gsel() { shutdown(); }

    bool ready() const { return m_ready; }

    bool init(ID3D12Device* dev) {
        shutdown();
        if (dev == nullptr) return fail("no device");
        m_dev = dev;
        m_dev->AddRef();

        {
            D3D12_DESCRIPTOR_RANGE range{};
            range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            range.NumDescriptors = 1;
            range.BaseShaderRegister = 0;

            D3D12_ROOT_PARAMETER cp[3]{};
            cp[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            cp[0].Constants.ShaderRegister = 0;
            cp[0].Constants.Num32BitValues = 16;
            cp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            cp[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            cp[1].DescriptorTable.NumDescriptorRanges = 1;
            cp[1].DescriptorTable.pDescriptorRanges = &range;
            cp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            cp[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
            cp[2].Descriptor.ShaderRegister = 0;
            cp[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_ROOT_SIGNATURE_DESC rd{};
            rd.NumParameters = 3;
            rd.pParameters = cp;
            if (!make_rs(rd, &m_rs_cs)) return fail("compute root signature");

            D3D12_ROOT_PARAMETER gp[2]{};
            gp[0] = cp[0];
            gp[1] = cp[1];
            rd.NumParameters = 2;
            rd.pParameters = gp;
            if (!make_rs(rd, &m_rs_gfx)) return fail("graphics root signature");
        }

        {
            D3D12_COMPUTE_PIPELINE_STATE_DESC pd{};
            pd.pRootSignature = m_rs_cs;
            pd.CS.pShaderBytecode = cutblack_gsel_cs;
            pd.CS.BytecodeLength = sizeof(cutblack_gsel_cs);
            if (FAILED(m_dev->CreateComputePipelineState(&pd, CUTBLACK_GPU_PPV(&m_pso_cs)))) return fail("compute pipeline");
        }

        {
            D3D12_DESCRIPTOR_HEAP_DESC hd{};
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            hd.NumDescriptors = MAX_VIEWS;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
            if (FAILED(m_dev->CreateDescriptorHeap(&hd, CUTBLACK_GPU_PPV(&m_srv_heap)))) return fail("srv heap");
            hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            if (FAILED(m_dev->CreateDescriptorHeap(&hd, CUTBLACK_GPU_PPV(&m_rtv_heap)))) return fail("rtv heap");
            m_srv_inc = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            m_rtv_inc = m_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        }

        if (!make_buffer(BUF_BYTES, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST, &m_state)) return fail("state buffer");
        if (!make_buffer(BUF_BYTES, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST, &m_probe)) return fail("probe buffer");
        if (!make_buffer(BUF_BYTES, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ, &m_zero)) return fail("zero buffer");
        if (!make_buffer(REC_BYTES * RING, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, &m_readback)) return fail("readback buffer");

        {
            void* p = nullptr;
            D3D12_RANGE none{0, 0};
            if (FAILED(m_zero->Map(0, &none, &p)) || p == nullptr) return fail("zero map");
            std::memset(p, 0, BUF_BYTES);
            m_zero->Unmap(0, nullptr);
        }

        if (FAILED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, CUTBLACK_GPU_PPV(&m_fence)))) return fail("fence");
        if (!make_buffer(BUF_BYTES, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST, &m_sync_rb)) return fail("sync readback buffer");
        if (FAILED(m_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, CUTBLACK_GPU_PPV(&m_sync_fence)))) return fail("sync fence");

        m_state_fresh = true;
        m_probe_fresh = true;
        m_ready = true;
        last_error = "";
        return true;
    }

    void shutdown() {
        m_ready = false;
        rel(m_pso_gfx); rel(m_pso_cs); rel(m_rs_gfx); rel(m_rs_cs);
        rel(m_srv_heap); rel(m_rtv_heap);
        rel(m_state); rel(m_probe); rel(m_zero); rel(m_readback); rel(m_fence); rel(m_sync_rb); rel(m_sync_fence);
        m_sync_value = 0;
        rel(m_dev);
        m_views = {};
        m_slots = {};
        m_next = 0;
        m_cur_slot = -1;
        m_fence_value = 0;
        m_gfx_format = DXGI_FORMAT_UNKNOWN;
        m_detect_frame = ~0u;
        m_detect_recorded = false;
        m_state_reset = false;
    }

    void forget_views() { m_views = {}; }

    void request_state_reset() {
        if (!m_state_fresh) m_state_reset = true;
    }

    bool record_detect(ID3D12GraphicsCommandList* cl, ID3D12Resource* src, D3D12_RESOURCE_STATES src_state, const FrameParams& p, bool allow_hold, uint32_t src_slot, bool sync_copy = false) {
        m_detect_recorded = false;
        if (!m_ready || cl == nullptr || src == nullptr || src_slot >= SRC_SLOTS) return false;

        bool srgb = false;
        const int si = (int)src_slot;
        {
            const auto sd = src->GetDesc();
            if (sd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !viewable(sd.Format)) return fail("source format");
            D3D12_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = view_format(sd.Format, srgb);
            vd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            vd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            vd.Texture2D.MipLevels = 1;
            auto h = m_srv_heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += (SIZE_T)si * m_srv_inc;
            m_dev->CreateShaderResourceView(src, &vd, h);
        }

        if (m_state_fresh) {
            cl->CopyBufferRegion(m_state, 0, m_zero, 0, BUF_BYTES);
            transition(cl, m_state, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_state_fresh = false;
        } else if (m_state_reset) {
            transition(cl, m_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COPY_DEST);
            cl->CopyBufferRegion(m_state, 0, m_zero, 0, BUF_BYTES);
            transition(cl, m_state, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_state_reset = false;
        } else {
            transition(cl, m_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        transition(cl, src, src_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        bind_compute(cl, si, m_state);

        set_consts(cl, p, 0, allow_hold, srgb);
        cl->Dispatch(1, 1, 1);
        uav_barrier(cl, m_state);
        set_consts(cl, p, 1, allow_hold, srgb);
        cl->Dispatch(1, 1, 1);

        transition(cl, src, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, src_state);
        if (sync_copy) {
            transition(cl, m_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cl->CopyBufferRegion(m_sync_rb, 0, m_state, 0, BUF_BYTES);
            transition(cl, m_state, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        } else {
            transition(cl, m_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }

        m_detect_frame = p.frame;
        m_detect_recorded = true;
        return true;
    }

    bool record_hold_and_probe(ID3D12GraphicsCommandList* cl, ID3D12Resource* cur, ID3D12Resource* prev, D3D12_RESOURCE_STATES rt_state, const FrameParams& p, bool draw_hold) {
        m_cur_slot = -1;
        if (!m_ready || cl == nullptr || cur == nullptr || !m_detect_recorded || m_detect_frame != p.frame) return false;
        m_detect_recorded = false;

        const auto desc = cur->GetDesc();
        bool cur_srgb = false;
        const auto cur_fmt = view_format(desc.Format, cur_srgb);

        if (draw_hold && prev != nullptr && prev != cur) {
            bool prev_srgb = false;
            const auto pi = view_index(prev, false, prev_srgb);
            const auto ri = view_index(cur, true, prev_srgb);
            if (pi < 0 || ri < 0 || !ensure_gfx(cur_fmt)) return fail("hold views");

            transition(cl, prev, rt_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

            auto rtv = m_rtv_heap->GetCPUDescriptorHandleForHeapStart();
            rtv.ptr += (SIZE_T)ri * m_rtv_inc;
            cl->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            D3D12_VIEWPORT vp{0.0f, 0.0f, (float)desc.Width, (float)desc.Height, 0.0f, 1.0f};
            D3D12_RECT sc{0, 0, (LONG)desc.Width, (LONG)desc.Height};
            cl->RSSetViewports(1, &vp);
            cl->RSSetScissorRects(1, &sc);
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cl->SetGraphicsRootSignature(m_rs_gfx);
            cl->SetPipelineState(m_pso_gfx);
            cl->SetDescriptorHeaps(1, &m_srv_heap);
            uint32_t zeros[16]{};
            cl->SetGraphicsRoot32BitConstants(0, 16, zeros, 0);
            cl->SetGraphicsRootDescriptorTable(1, srv_gpu(pi));
            cl->SetPredication(m_state, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
            cl->DrawInstanced(3, 1, 0, 0);
            cl->SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);

            transition(cl, prev, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, rt_state);
        }

        const auto ci = view_index(cur, false, cur_srgb);
        if (ci < 0) return fail("probe view");

        if (m_probe_fresh) {
            cl->CopyBufferRegion(m_probe, 0, m_zero, 0, BUF_BYTES);
            transition(cl, m_probe, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_probe_fresh = false;
        }

        transition(cl, cur, rt_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        bind_compute(cl, ci, m_probe);
        set_consts(cl, p, 2, false, cur_srgb);
        cl->Dispatch(1, 1, 1);
        transition(cl, cur, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, rt_state);

        int slot = -1;
        poll_completed();
        if (!m_slots[m_next % RING].pending) {
            slot = (int)(m_next % RING);
        } else {
            ++dropped;
        }

        transition(cl, m_probe, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        if (slot >= 0) {
            transition(cl, m_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cl->CopyBufferRegion(m_readback, (UINT64)slot * REC_BYTES, m_state, 0, BUF_BYTES);
            cl->CopyBufferRegion(m_readback, (UINT64)slot * REC_BYTES + BUF_BYTES, m_probe, 0, BUF_BYTES);
            transition(cl, m_state, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
        transition(cl, m_probe, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
        cl->CopyBufferRegion(m_probe, 0, m_zero, 0, BUF_BYTES);
        transition(cl, m_probe, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        m_cur_slot = slot;
        m_cur_frame = p.frame;
        return true;
    }

    int sync_hold(ID3D12CommandQueue* queue, uint32_t timeout_us, uint32_t frame, uint64_t* waited_us = nullptr) {
        if (!m_ready || queue == nullptr) return -1;
        const auto t0 = std::chrono::steady_clock::now();
        const auto elapsed = [&] { return (uint64_t)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count(); };
        ++m_sync_value;
        if (FAILED(queue->Signal(m_sync_fence, m_sync_value))) return -1;
        while (m_sync_fence->GetCompletedValue() < m_sync_value) {
            if (elapsed() >= timeout_us) {
                if (waited_us != nullptr) *waited_us = elapsed();
                return -1;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        if (waited_us != nullptr) *waited_us = elapsed();
        uint32_t w[WORDS]{};
        void* p = nullptr;
        D3D12_RANGE range{0, BUF_BYTES};
        if (FAILED(m_sync_rb->Map(0, &range, &p)) || p == nullptr) return -1;
        std::memcpy(w, p, BUF_BYTES);
        D3D12_RANGE none{0, 0};
        m_sync_rb->Unmap(0, &none);
        if (w[12] != MAGIC_S || w[4] != frame) return -1;
        return w[6] != 0 ? 1 : 0;
    }

    void mark_submitted(ID3D12CommandQueue* queue) {
        if (!m_ready || queue == nullptr || m_cur_slot < 0) return;
        auto& s = m_slots[(size_t)m_cur_slot];
        ++m_fence_value;
        if (FAILED(queue->Signal(m_fence, m_fence_value))) {
            last_error = "signal";
            m_cur_slot = -1;
            return;
        }
        s.pending = true;
        s.done = false;
        s.fence = m_fence_value;
        s.frame = m_cur_frame;
        ++m_next;
        m_cur_slot = -1;
    }

    template <class F> void drain(F&& f) {
        if (!m_ready) return;
        poll_completed();
        for (uint32_t k = 0; k < RING; ++k) {
            auto& s = m_slots[(m_next + k) % RING];
            if (!s.pending || !s.done) continue;
            const uint32_t idx = (m_next + k) % RING;
            uint32_t w[WORDS * 2]{};
            void* p = nullptr;
            D3D12_RANGE range{(SIZE_T)idx * REC_BYTES, (SIZE_T)(idx + 1) * REC_BYTES};
            if (SUCCEEDED(m_readback->Map(0, &range, &p)) && p != nullptr) {
                std::memcpy(w, (const uint8_t*)p + (size_t)idx * REC_BYTES, REC_BYTES);
                D3D12_RANGE none{0, 0};
                m_readback->Unmap(0, &none);
            }
            Record r{};
            r.frame = w[4];
            r.src_black = w[5];
            r.hold = w[6];
            r.run = w[3];
            r.src_max8 = w[7];
            r.total_holds = w[8];
            r.total_black = w[9];
            r.capped = w[10];
            const uint32_t* q = w + WORDS;
            r.sub_max8 = q[1];
            r.sub_sum = q[2];
            r.sub_n = q[3];
            r.sub_black = q[1] <= 2 ? 1u : 0u;
            r.valid = w[12] == MAGIC_S && q[4] == MAGIC_P && w[4] == s.frame && q[0] == s.frame;
            if (!r.valid) {
                ++bad_records;
                r.frame = s.frame;
            }
            s.pending = false;
            s.done = false;
            f(r);
        }
    }

    uint32_t pending() const {
        uint32_t n = 0;
        for (const auto& s : m_slots) n += s.pending ? 1 : 0;
        return n;
    }

private:
    struct Slot {
        bool pending{false};
        bool done{false};
        uint64_t fence{0};
        uint32_t frame{0};
    };
    struct View {
        ID3D12Resource* res{nullptr};
        bool rtv{false};
        bool srgb{false};
    };

    ID3D12Device* m_dev{nullptr};
    ID3D12RootSignature* m_rs_cs{nullptr};
    ID3D12RootSignature* m_rs_gfx{nullptr};
    ID3D12PipelineState* m_pso_cs{nullptr};
    ID3D12PipelineState* m_pso_gfx{nullptr};
    ID3D12DescriptorHeap* m_srv_heap{nullptr};
    ID3D12DescriptorHeap* m_rtv_heap{nullptr};
    ID3D12Resource* m_state{nullptr};
    ID3D12Resource* m_probe{nullptr};
    ID3D12Resource* m_zero{nullptr};
    ID3D12Resource* m_readback{nullptr};
    ID3D12Fence* m_fence{nullptr};
    ID3D12Resource* m_sync_rb{nullptr};
    ID3D12Fence* m_sync_fence{nullptr};
    uint64_t m_sync_value{0};
    uint64_t m_fence_value{0};
    uint32_t m_srv_inc{0}, m_rtv_inc{0};
    DXGI_FORMAT m_gfx_format{DXGI_FORMAT_UNKNOWN};
    std::array<View, MAX_VIEWS> m_views{};
    std::array<Slot, RING> m_slots{};
    uint64_t m_next{0};
    int m_cur_slot{-1};
    uint32_t m_cur_frame{0};
    uint32_t m_detect_frame{~0u};
    bool m_detect_recorded{false};
    bool m_state_fresh{true};
    bool m_state_reset{false};
    bool m_probe_fresh{true};
    bool m_ready{false};

    bool fail(const char* what) {
        last_error = what;
        return false;
    }

    void poll_completed() {
        const auto done = m_fence != nullptr ? m_fence->GetCompletedValue() : 0;
        for (auto& s : m_slots) {
            if (s.pending && !s.done && done >= s.fence && done != ~0ull) s.done = true;
        }
    }

    bool make_rs(const D3D12_ROOT_SIGNATURE_DESC& rd, ID3D12RootSignature** out) {
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        const auto hr = D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &err);
        rel(err);
        if (FAILED(hr) || blob == nullptr) {
            rel(blob);
            return false;
        }
        const auto hr2 = m_dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), CUTBLACK_GPU_PPV(out));
        rel(blob);
        return SUCCEEDED(hr2);
    }

    bool make_buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, ID3D12Resource** out) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = heap;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = size;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.Format = DXGI_FORMAT_UNKNOWN;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = flags;
        return SUCCEEDED(m_dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, state, nullptr, CUTBLACK_GPU_PPV(out)));
    }

    bool ensure_gfx(DXGI_FORMAT fmt) {
        if (m_pso_gfx != nullptr && m_gfx_format == fmt) return true;
        if (m_pso_gfx != nullptr) return false;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pd{};
        pd.pRootSignature = m_rs_gfx;
        pd.VS.pShaderBytecode = cutblack_gsel_vs;
        pd.VS.BytecodeLength = sizeof(cutblack_gsel_vs);
        pd.PS.pShaderBytecode = cutblack_gsel_ps;
        pd.PS.BytecodeLength = sizeof(cutblack_gsel_ps);
        pd.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        pd.SampleMask = ~0u;
        pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pd.RasterizerState.DepthClipEnable = TRUE;
        pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pd.NumRenderTargets = 1;
        pd.RTVFormats[0] = fmt;
        pd.SampleDesc.Count = 1;
        if (FAILED(m_dev->CreateGraphicsPipelineState(&pd, CUTBLACK_GPU_PPV(&m_pso_gfx)))) return false;
        m_gfx_format = fmt;
        return true;
    }

    D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu(int index) {
        auto h = m_srv_heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += (UINT64)index * m_srv_inc;
        return h;
    }

    int view_index(ID3D12Resource* res, bool rtv, bool& srgb) {
        int free_slot = -1;
        for (int i = (int)SRC_SLOTS; i < (int)MAX_VIEWS; ++i) {
            if (m_views[(size_t)i].res == res && m_views[(size_t)i].rtv == rtv) {
                srgb = m_views[(size_t)i].srgb;
                return i;
            }
            if (m_views[(size_t)i].res == nullptr && free_slot < 0) free_slot = i;
        }
        if (free_slot < 0) return -1;

        const auto desc = res->GetDesc();
        if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !viewable(desc.Format)) return -1;
        const auto fmt = view_format(desc.Format, srgb);

        if (rtv) {
            D3D12_RENDER_TARGET_VIEW_DESC vd{};
            vd.Format = fmt;
            vd.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            auto h = m_rtv_heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += (SIZE_T)free_slot * m_rtv_inc;
            m_dev->CreateRenderTargetView(res, &vd, h);
        } else {
            D3D12_SHADER_RESOURCE_VIEW_DESC vd{};
            vd.Format = fmt;
            vd.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            vd.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            vd.Texture2D.MipLevels = 1;
            auto h = m_srv_heap->GetCPUDescriptorHandleForHeapStart();
            h.ptr += (SIZE_T)free_slot * m_srv_inc;
            m_dev->CreateShaderResourceView(res, &vd, h);
        }

        m_views[(size_t)free_slot] = View{res, rtv, srgb};
        return free_slot;
    }

    void bind_compute(ID3D12GraphicsCommandList* cl, int srv, ID3D12Resource* uav) {
        cl->SetDescriptorHeaps(1, &m_srv_heap);
        cl->SetComputeRootSignature(m_rs_cs);
        cl->SetPipelineState(m_pso_cs);
        cl->SetComputeRootDescriptorTable(1, srv_gpu(srv));
        cl->SetComputeRootUnorderedAccessView(2, uav->GetGPUVirtualAddress());
    }

    void set_consts(ID3D12GraphicsCommandList* cl, const FrameParams& p, uint32_t phase, bool allow, bool srgb) {
        const uint32_t c[16]{
            p.eye[0].x0, p.eye[0].y0, p.eye[0].x1, p.eye[0].y1,
            p.eye[1].x0, p.eye[1].y0, p.eye[1].x1, p.eye[1].y1,
            phase, p.thr8, p.cap, allow ? 1u : 0u,
            p.frame, srgb ? 1u : 0u, 0u, 0u};
        cl->SetComputeRoot32BitConstants(0, 16, c, 0);
    }

    static void transition(ID3D12GraphicsCommandList* cl, ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) {
        if (a == b) return;
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        x.Transition.pResource = r;
        x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        x.Transition.StateBefore = a;
        x.Transition.StateAfter = b;
        cl->ResourceBarrier(1, &x);
    }

    static void uav_barrier(ID3D12GraphicsCommandList* cl, ID3D12Resource* r) {
        D3D12_RESOURCE_BARRIER x{};
        x.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        x.UAV.pResource = r;
        cl->ResourceBarrier(1, &x);
    }
};

inline void eye_rects(uint32_t full_w, uint32_t full_h, const float vb[2][4], Rect out[2]) {
    const int half = (int)(full_w / 2);
    for (int i = 0; i < 2; ++i) {
        const int lo = i == 0 ? 0 : half;
        const int hi = i == 0 ? half : (int)full_w;
        int x0 = lo + (int)(vb[i][0] * (float)half);
        int x1 = lo + (int)(vb[i][1] * (float)half);
        int y0 = (int)(vb[i][2] * (float)full_h);
        int y1 = (int)(vb[i][3] * (float)full_h);
        if (x1 <= x0 || y1 <= y0) {
            x0 = lo; x1 = hi; y0 = 0; y1 = (int)full_h;
        }
        auto cl = [](int v, int a, int b) { return v < a ? a : (v > b ? b : v); };
        x0 = cl(x0, lo, hi); x1 = cl(x1, lo, hi);
        y0 = cl(y0, 0, (int)full_h); y1 = cl(y1, 0, (int)full_h);
        if (x1 <= x0) { x0 = lo; x1 = hi; }
        if (y1 <= y0) { y0 = 0; y1 = (int)full_h; }
        out[i] = Rect{(uint32_t)x0, (uint32_t)y0, (uint32_t)x1, (uint32_t)y1};
    }
}

}
