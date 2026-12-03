#pragma once

#include <chrono>
#include <cstdio>

// EndFrame はエンジンの EndFrame（GPU 完了待ちを含む）の後に呼ぶ。
// このサンプルは毎フレーム GPU 完了を待つため、同じ query/readback を再利用できる。
class PerformanceMetrics
{
public:
    using Clock = std::chrono::steady_clock;

    void Init(ID3D12Device* device, ID3D12CommandQueue* queue, bool hasCompute)
    {
        m_hasCompute = hasCompute;
        m_previous = Clock::now();
        if (!device || !queue || FAILED(queue->GetTimestampFrequency(&m_frequency)) || !m_frequency)
            return;
        D3D12_QUERY_HEAP_DESC queryDesc = {};
        queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        queryDesc.Count = 4;
        if (FAILED(device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_queries)))) return;
        auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
        auto desc = CD3DX12_RESOURCE_DESC::Buffer(4 * sizeof(UINT64));
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_readback)))) {
            m_queries.Reset();
        }
    }

    void BeginCompute(ID3D12GraphicsCommandList* list) { Stamp(list, 0); }
    void EndCompute(ID3D12GraphicsCommandList* list) { Stamp(list, 1); }
    void BeginDraw(ID3D12GraphicsCommandList* list) { Stamp(list, 2); }
    void EndDraw(ID3D12GraphicsCommandList* list) { Stamp(list, 3); }
    void Resolve(ID3D12GraphicsCommandList* list)
    {
        if (!m_queries || !m_readback || !list) return;
        const UINT start = m_hasCompute ? 0 : 2;
        list->ResolveQueryData(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, start,
            4 - start, m_readback.Get(), start * sizeof(UINT64));
        m_resolved = true;
    }

    // cpuUpdateMs / cpuUploadMs: それぞれ CPU の粒子更新と転送の経過時間。
    // 未使用時は既定値 -1 を渡し、表示しない。
    void EndFrame(HWND window, double cpuUpdateMs = -1.0, double cpuUploadMs = -1.0, unsigned simCount = 0, unsigned drawCount = 0)
    {
        const auto now = Clock::now();
        const double frameSeconds = std::chrono::duration<double>(now - m_previous).count();
        m_previous = now;
        m_seconds += frameSeconds;
        ++m_frames;
        if (cpuUpdateMs >= 0) { m_cpuUpdate += cpuUpdateMs; ++m_cpuCount; }
        if (cpuUploadMs >= 0) { m_cpuUpload += cpuUploadMs; ++m_uploadCount; }
        if (m_resolved) {
            UINT64* ticks = nullptr;
            D3D12_RANGE readRange = { 0, 4 * sizeof(UINT64) };
            if (SUCCEEDED(m_readback->Map(0, &readRange, reinterpret_cast<void**>(&ticks)))) {
                const double toMs = 1000.0 / static_cast<double>(m_frequency);
                if (m_hasCompute && ticks[1] >= ticks[0]) {
                    m_compute += static_cast<double>(ticks[1] - ticks[0]) * toMs;
                    ++m_computeCount;
                }
                if (ticks[3] >= ticks[2]) {
                    m_draw += static_cast<double>(ticks[3] - ticks[2]) * toMs;
                    ++m_drawCount;
                }
                D3D12_RANGE noWrite = { 0, 0 };
                m_readback->Unmap(0, &noWrite);
            }
            m_resolved = false;
        }
        if (m_seconds < 0.5) return;
        wchar_t title[512];
        wchar_t compute[64] = L"n/a", draw[64] = L"n/a", cpu[64] = L"n/a", upload[64] = L"n/a";
        if (m_computeCount) swprintf_s(compute, L"%.3f ms", m_compute / m_computeCount);
        if (m_drawCount) swprintf_s(draw, L"%.3f ms", m_draw / m_drawCount);
        if (m_cpuCount) swprintf_s(cpu, L"%.3f ms", m_cpuUpdate / m_cpuCount);
        if (m_uploadCount) swprintf_s(upload, L"%.3f ms", m_cpuUpload / m_uploadCount);
        if (m_hasCompute) {
            swprintf_s(title, L"GPU | Sim %u / Draw %u | %.1f FPS %.2f ms/frame | GPU update %s / draw %s | 1-3: count, Space: burst",
                simCount, drawCount, m_frames / m_seconds, 1000.0 * m_seconds / m_frames, compute, draw);
        } else {
            swprintf_s(title, L"CPU | Sim %u / Draw %u | %.1f FPS %.2f ms/frame | CPU update %s / upload %s | GPU draw %s | 1-3: count, Space: burst",
                simCount, drawCount, m_frames / m_seconds, 1000.0 * m_seconds / m_frames, cpu, upload, draw);
        }
        SetWindowTextW(window, title);
        m_seconds = m_cpuUpdate = m_cpuUpload = m_compute = m_draw = 0;
        m_frames = m_cpuCount = m_uploadCount = m_computeCount = m_drawCount = 0;
    }

private:
    void Stamp(ID3D12GraphicsCommandList* list, UINT index)
    {
        if (m_queries && m_readback && list) list->EndQuery(m_queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, index);
    }
    ComPtr<ID3D12QueryHeap> m_queries;
    ComPtr<ID3D12Resource> m_readback;
    UINT64 m_frequency = 0;
    bool m_hasCompute = false, m_resolved = false;
    Clock::time_point m_previous;
    double m_seconds = 0, m_cpuUpdate = 0, m_cpuUpload = 0, m_compute = 0, m_draw = 0;
    unsigned m_frames = 0, m_cpuCount = 0, m_uploadCount = 0, m_computeCount = 0, m_drawCount = 0;
};
