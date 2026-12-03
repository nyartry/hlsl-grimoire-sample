#include "stdafx.h"
#include "system/system.h"
#include <chrono>
#include "PerformanceMetrics.h"

namespace
{
    constexpr UINT MaxParticleCount = 524288;
    constexpr UINT DrawParticleCount = 32768;
    constexpr UINT ThreadsPerGroup = 256;

    // particles.fx の Particle と同じレイアウト（float4 が 2 個）にする。
    struct Particle
    {
        float positionAge[4];
        float velocityLife[4];
    };
    static_assert(sizeof(Particle) == 32, "Particle layout must match HLSL");

    struct Parameters
    {
        float deltaTime;
        float elapsedTime;
        float burst;
        float aspect;
        UINT activeCount;
        UINT padding[3];
    };
    static_assert(sizeof(Parameters) == 32, "Parameters must match HLSL cbuffer packing");

    // 全フレームで 1 個の DEFAULT ヒープ上のバッファを共有する。
    // エンジンの RWStructuredBuffer はフレームごとに別の領域を持つため、
    // 前フレームの粒子状態を引き継ぐシミュレーションには使わない。
    class ParticleBuffer : public IUnorderAccessResrouce
    {
    public:
        bool Init()
        {
            auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            auto desc = CD3DX12_RESOURCE_DESC::Buffer(sizeof(Particle) * MaxParticleCount);
            desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            HRESULT hr = g_graphicsEngine->GetD3DDevice()->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&m_buffer));
            if (FAILED(hr)) return false;

            // 初回の更新前に全粒子をゼロ初期化し、未定義の値を読まないようにする。
            auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            desc.Flags = D3D12_RESOURCE_FLAG_NONE;
            hr = g_graphicsEngine->GetD3DDevice()->CreateCommittedResource(
                &uploadHeap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&m_upload));
            if (FAILED(hr)) return false;
            void* data = nullptr;
            CD3DX12_RANGE noRead(0, 0);
            hr = m_upload->Map(0, &noRead, &data);
            if (FAILED(hr)) return false;
            memset(data, 0, sizeof(Particle) * MaxParticleCount);
            m_upload->Unmap(0, nullptr);
            return true;
        }

        void InitializeOnGPU(RenderContext& context)
        {
            context.CopyResource(m_buffer.Get(), m_upload.Get());
            context.TransitionResourceState(m_buffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        ID3D12Resource* Get() const { return m_buffer.Get(); }

        void RegistShaderResourceView(D3D12_CPU_DESCRIPTOR_HANDLE handle, int) override
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc = {};
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Buffer.NumElements = MaxParticleCount;
            desc.Buffer.StructureByteStride = sizeof(Particle);
            g_graphicsEngine->GetD3DDevice()->CreateShaderResourceView(m_buffer.Get(), &desc, handle);
        }

        void RegistUnorderAccessView(D3D12_CPU_DESCRIPTOR_HANDLE handle, int) override
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc = {};
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.NumElements = MaxParticleCount;
            desc.Buffer.StructureByteStride = sizeof(Particle);
            g_graphicsEngine->GetD3DDevice()->CreateUnorderedAccessView(m_buffer.Get(), nullptr, &desc, handle);
        }

    private:
        ComPtr<ID3D12Resource> m_buffer;
        ComPtr<ID3D12Resource> m_upload;
    };
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
    InitGame(hInstance, hPrevInstance, lpCmdLine, nCmdShow, TEXT("GPU Particles - Space: Burst / Esc: Exit"));

    ParticleBuffer particles;
    if (!particles.Init()) {
        MessageBox(g_hWnd, L"Failed to create the particle buffers.", L"Error", MB_OK | MB_ICONERROR);
        DestroyWindow(g_hWnd);
        return 1;
    }

    Shader cs, vs, ps;
    cs.LoadCS("Assets/shader/particles.fx", "CSMain");
    vs.LoadVS("Assets/shader/particles.fx", "VSMain");
    ps.LoadPS("Assets/shader/particles.fx", "PSMain");

    // ルートシグネチャ 1.0 では、ディスクリプタの参照先を更新できる。
    // 共通エンジンのシグネチャは DATA_STATIC を指定するため、
    // 毎フレーム Compute で更新する粒子バッファには使わない。
    CD3DX12_DESCRIPTOR_RANGE ranges[3];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
    ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    CD3DX12_ROOT_PARAMETER rootParameters[3];
    for (int i = 0; i < 3; ++i) rootParameters[i].InitAsDescriptorTable(1, &ranges[i]);
    CD3DX12_ROOT_SIGNATURE_DESC rootDesc;
    rootDesc.Init(3, rootParameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
    ComPtr<ID3DBlob> serialized, errors;
    HRESULT hr = D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1,
        &serialized, &errors);
    ComPtr<ID3D12RootSignature> rootSignature;
    if (SUCCEEDED(hr)) {
        hr = g_graphicsEngine->GetD3DDevice()->CreateRootSignature(0, serialized->GetBufferPointer(),
            serialized->GetBufferSize(), IID_PPV_ARGS(&rootSignature));
    }
    if (FAILED(hr)) {
        MessageBox(g_hWnd, L"Failed to create the particle root signature.", L"Error", MB_OK | MB_ICONERROR);
        DestroyWindow(g_hWnd);
        return 1;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC computeDesc = {};
    computeDesc.pRootSignature = rootSignature.Get();
    computeDesc.CS = CD3DX12_SHADER_BYTECODE(cs.GetCompiledBlob());
    PipelineState computePipeline;
    computePipeline.Init(computeDesc);

    D3D12_GRAPHICS_PIPELINE_STATE_DESC graphicsDesc = {};
    graphicsDesc.pRootSignature = rootSignature.Get();
    graphicsDesc.VS = CD3DX12_SHADER_BYTECODE(vs.GetCompiledBlob());
    graphicsDesc.PS = CD3DX12_SHADER_BYTECODE(ps.GetCompiledBlob());
    graphicsDesc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    graphicsDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    graphicsDesc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    auto& blend = graphicsDesc.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D12_BLEND_ONE;
    blend.DestBlend = D3D12_BLEND_ONE;
    blend.BlendOp = D3D12_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlendAlpha = D3D12_BLEND_ONE;
    blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    graphicsDesc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    graphicsDesc.DepthStencilState.DepthEnable = FALSE;
    graphicsDesc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    graphicsDesc.DepthStencilState.StencilEnable = FALSE;
    graphicsDesc.SampleMask = UINT_MAX;
    graphicsDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    graphicsDesc.NumRenderTargets = 1;
    graphicsDesc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    graphicsDesc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    graphicsDesc.SampleDesc.Count = 1;
    PipelineState graphicsPipeline;
    graphicsPipeline.Init(graphicsDesc);

    UINT activeCount = MaxParticleCount;
    Parameters params = { 0.0f, 0.0f, 1.0f, float(FRAME_BUFFER_W) / float(FRAME_BUFFER_H), activeCount, {} };
    ConstantBuffer constants;
    constants.Init(sizeof(params), &params);
    DescriptorHeap descriptors;
    descriptors.RegistConstantBuffer(0, constants);
    descriptors.RegistShaderResource(0, particles);
    descriptors.RegistUnorderAccessResource(0, particles);
    descriptors.Commit();

    uint16_t quadIndices[] = { 0, 1, 2, 3 };
    IndexBuffer quad;
    quad.Init(sizeof(quadIndices), sizeof(quadIndices[0]));
    quad.Copy(quadIndices);

    PerformanceMetrics metrics;
    metrics.Init(g_graphicsEngine->GetD3DDevice(), g_graphicsEngine->GetCommandQueue(), true);
    auto* commandList = g_graphicsEngine->GetCommandList();
    auto& context = g_graphicsEngine->GetRenderContext();
    auto previous = std::chrono::steady_clock::now();
    float elapsed = 0.0f;
    bool firstFrame = true;
    bool previousSpace = false;
    while (DispatchWindowMessage())
    {
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
            DestroyWindow(g_hWnd);
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        float delta = std::chrono::duration<float>(now - previous).count();
        previous = now;
        // ウィンドウ移動や一時停止の後に時間刻みが大きくなりすぎないよう制限する。
        delta = (std::min)(delta, 1.0f / 30.0f);
        elapsed += delta;
        const bool space = (GetAsyncKeyState(VK_SPACE) & 0x8000) != 0;
        // 1/2/3 で更新粒子数を変更。変更時は全対象を再生成する。
        UINT requestedCount = activeCount;
        if (GetAsyncKeyState('1') & 0x8000) requestedCount = 32768;
        if (GetAsyncKeyState('2') & 0x8000) requestedCount = 131072;
        if (GetAsyncKeyState('3') & 0x8000) requestedCount = MaxParticleCount;
        const bool countChanged = requestedCount != activeCount;
        activeCount = requestedCount;
        params = { delta, elapsed, (firstFrame || countChanged || (space && !previousSpace)) ? 1.0f : 0.0f,
            float(FRAME_BUFFER_W) / float(FRAME_BUFFER_H), activeCount, {} };
        previousSpace = space;

        g_engine->BeginFrame();
        const float background[] = { 0.003f, 0.006f, 0.02f, 1.0f };
        context.ClearRenderTargetView(g_graphicsEngine->GetCurrentFrameBuffuerRTV(), background);
        constants.CopyToVRAM(&params);
        if (firstFrame) {
            particles.InitializeOnGPU(context);
        } else {
            // 描画での読み取りから Compute での書き込みへ遷移する。
            context.TransitionResourceState(particles.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        context.SetComputeRootSignature(rootSignature.Get());
        context.SetPipelineState(computePipeline);
        context.SetComputeDescriptorHeap(descriptors);
        metrics.BeginCompute(commandList);
        context.Dispatch((activeCount + ThreadsPerGroup - 1) / ThreadsPerGroup, 1, 1);
        metrics.EndCompute(commandList);

        // Compute の書き込みを完了させ、頂点シェーダーが読み取れる状態にする。
        context.TransitionResourceState(particles.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        context.SetRootSignature(rootSignature.Get());
        context.SetPipelineState(graphicsPipeline);
        context.SetDescriptorHeap(descriptors);
        context.SetIndexBuffer(quad);
        context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        metrics.BeginDraw(commandList);
        context.DrawIndexedInstanced(4, (std::min)(activeCount, DrawParticleCount));
        metrics.EndDraw(commandList);
        metrics.Resolve(commandList);
        g_engine->EndFrame();
        metrics.EndFrame(g_hWnd, -1.0, -1.0, activeCount, (std::min)(activeCount, DrawParticleCount));
        firstFrame = false;
    }
    return 0;
}

