#include "stdafx.h"
#include "system/system.h"
#include "PerformanceMetrics.h"
#include <chrono>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
    constexpr UINT MaxParticleCount = 524288;
    constexpr UINT DrawParticleCount = 32768;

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

    // uint の演算は HLSL と同じ 32 bit の剰余演算になる。
    uint32_t Hash(uint32_t x)
    {
        x ^= x >> 16;
        x *= 0x7feb352du;
        x ^= x >> 15;
        x *= 0x846ca68bu;
        return x ^ (x >> 16);
    }

    float Random01(uint32_t seed)
    {
        return float(Hash(seed) & 0x00ffffffu) / 16777216.0f;
    }

    Particle SpawnParticle(uint32_t id, float elapsed)
    {
        constexpr float Pi = 3.14159265359f;
        const uint32_t seed = id * 17u + uint32_t(elapsed * 1000.0f) * 747796405u;
        const float angle = Random01(seed + 1u) * (2.0f * Pi);
        const float speed = 0.30f + (1.75f - 0.30f) * std::pow(Random01(seed + 2u), 0.65f);
        const float dx = std::cos(angle), dy = std::sin(angle);
        const float radius = std::sqrt(Random01(seed + 3u)) * 0.045f;
        Particle p = {};
        p.positionAge[0] = dx * radius;
        p.positionAge[1] = dy * radius - 0.12f;
        p.positionAge[2] = 0.65f + (1.4f - 0.65f) * Random01(seed + 4u);
        p.positionAge[3] = 0.0f;
        p.velocityLife[0] = dx * speed;
        p.velocityLife[1] = dy * speed + 0.48f;
        p.velocityLife[2] = Random01(id * 31u + 9u);
        p.velocityLife[3] = 0.8f + (2.5f - 0.8f) * Random01(seed + 5u);
        return p;
    }

    // Sample_15_04 の CSMain と同じ更新。指定した数の粒子を CPU で順に処理する。
    void UpdateParticles(std::vector<Particle>& particles, const Parameters& params)
    {
        const float dt = (std::max)(0.0f, (std::min)(params.deltaTime, 0.05f));
        for (uint32_t id = 0; id < params.activeCount; ++id) {
            Particle& p = particles[id];
            if (params.burst > 0.5f) {
                p = SpawnParticle(id, params.elapsedTime);
                continue;
            }
            p.positionAge[3] += dt;
            if (p.positionAge[3] >= p.velocityLife[3] || p.velocityLife[3] <= 0.0f) {
                p = SpawnParticle(id, params.elapsedTime);
                continue;
            }
            // GPU 版と同じ 6 段の発散しない渦の流れ場を評価する。
            // 周波数を 1.8 倍、振幅を半分にして重ね、時間で移動させる。
            float turbulenceX = 0.0f, turbulenceY = 0.0f;
            float frequency = 2.0f, amplitude = 1.0f;
            for (int octave = 0; octave < 6; ++octave) {
                const float x = p.positionAge[0] * frequency + params.elapsedTime * 0.7f;
                const float y = p.positionAge[1] * frequency - params.elapsedTime * 0.5f;
                turbulenceX += amplitude * std::sin(x) * std::cos(y);
                turbulenceY -= amplitude * std::cos(x) * std::sin(y);
                frequency *= 1.8f;
                amplitude *= 0.5f;
            }
            p.velocityLife[0] += turbulenceX * (0.55f * dt);
            p.velocityLife[1] += turbulenceY * (0.55f * dt);

            const float drag = (std::max)(0.0f, 1.0f - 0.34f * dt);
            p.velocityLife[0] *= drag;
            p.velocityLife[1] *= drag;
            p.velocityLife[1] -= 0.85f * dt;
            p.positionAge[0] += p.velocityLife[0] * dt;
            p.positionAge[1] += p.velocityLife[1] * dt;
            if (p.positionAge[1] < -0.86f && p.velocityLife[1] < 0.0f) {
                p.positionAge[1] = -0.86f;
                p.velocityLife[1] *= -0.48f;
                p.velocityLife[0] *= 0.78f;
            }
        }
    }

}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPWSTR lpCmdLine, int nCmdShow)
{
    InitGame(hInstance, hPrevInstance, lpCmdLine, nCmdShow, TEXT("CPU Particles - Space: Burst / Esc: Exit"));

    // 全粒子を CPU 上で更新し、画面に描く先頭 32,768 粒子だけを転送する。
    std::vector<Particle> particleStates(MaxParticleCount);
    StructuredBuffer particles;
    particles.Init(sizeof(Particle), DrawParticleCount, nullptr);

    Shader vs, ps;
    vs.LoadVS("Assets/shader/particles.fx", "VSMain");
    ps.LoadPS("Assets/shader/particles.fx", "PSMain");

    // 画面描画に必要な CBV と SRV のみを登録する。
    CD3DX12_DESCRIPTOR_RANGE ranges[2];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
    CD3DX12_ROOT_PARAMETER rootParameters[2];
    for (int i = 0; i < 2; ++i) rootParameters[i].InitAsDescriptorTable(1, &ranges[i]);
    CD3DX12_ROOT_SIGNATURE_DESC rootDesc;
    rootDesc.Init(2, rootParameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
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
    descriptors.Commit();

    uint16_t quadIndices[] = { 0, 1, 2, 3 };
    IndexBuffer quad;
    quad.Init(sizeof(quadIndices), sizeof(quadIndices[0]));
    quad.Copy(quadIndices);

    PerformanceMetrics metrics;
    metrics.Init(g_graphicsEngine->GetD3DDevice(), g_graphicsEngine->GetCommandQueue(), false);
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
        // 更新とアップロードを分け、CPU 計算と転送それぞれの費用を比較できる。
        const auto updateStart = PerformanceMetrics::Clock::now();
        UpdateParticles(particleStates, params);
        const auto uploadStart = PerformanceMetrics::Clock::now();
        particles.Update(particleStates.data());
        const auto uploadEnd = PerformanceMetrics::Clock::now();
        const double updateMs = std::chrono::duration<double, std::milli>(uploadStart - updateStart).count();
        const double uploadMs = std::chrono::duration<double, std::milli>(uploadEnd - uploadStart).count();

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
        metrics.EndFrame(g_hWnd, updateMs, uploadMs, activeCount, (std::min)(activeCount, DrawParticleCount));
        firstFrame = false;
    }
    return 0;
}

