// CPU で更新した粒子を SRV から読み取り、GPU で描画する。
struct Particle
{
    float4 positionAge; // xy: 画面内の位置、z: 粒子ごとの大きさ、w: 経過秒
    float4 velocityLife; // xy: 速度、z: 色の選択、w: 寿命秒
};

cbuffer Simulation : register(b0)
{
    float4 parameters; // deltaTime, elapsedTime, burst, viewport aspect ratio
};

StructuredBuffer<Particle> particlesIn : register(t0);

struct VertexOutput
{
    float4 position : SV_POSITION;
    float2 uv : TEXCOORD0;
    float life : TEXCOORD1;
    float colorSeed : TEXCOORD2;
    float flicker : TEXCOORD3;
};

VertexOutput VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    Particle p = particlesIn[instanceId];
    // インスタンスごとに 4 頂点を展開し、速度方向へ細長く伸ばす。
    float2 corner = float2((vertexId & 1u) ? 1.0 : -1.0,
                           (vertexId & 2u) ? 1.0 : -1.0);
    float2 velocity = p.velocityLife.xy;
    float speed = length(velocity);
    float2 axis = speed > 0.001 ? velocity / speed : float2(0.0, 1.0);
    float2 side = float2(-axis.y, axis.x);
    float width = 0.0028 * p.positionAge.z;
    float lengthScale = (0.012 + min(speed, 2.0) * 0.022) * p.positionAge.z;
    float2 pos = p.positionAge.xy + side * corner.x * width + axis * corner.y * lengthScale;
    VertexOutput o;
    // xy の単位を正方形に保ち、ワイド画面でも円形の爆発にする。
    o.position = float4(pos.x / max(parameters.w, 0.01), pos.y, 0.0, 1.0);
    o.uv = corner;
    o.life = saturate(p.positionAge.w / max(p.velocityLife.w, 0.001));
    o.colorSeed = p.velocityLife.z;
    o.flicker = 0.7 + 0.3 * sin(parameters.y * 16.0 + instanceId * 0.37);
    return o;
}

float4 PSMain(VertexOutput input) : SV_TARGET
{
    // テクスチャ不要の柔らかい火花。加算合成なので RGB に明るさを含める。
    float glow = exp2(-4.0 * dot(input.uv, input.uv));
    float fade = smoothstep(0.0, 0.035, input.life) * (1.0 - smoothstep(0.55, 1.0, input.life));
    float3 hot = float3(1.0, 0.38, 0.055);
    float3 cool = float3(0.10, 0.48, 1.0);
    float3 pink = float3(1.0, 0.10, 0.40);
    float3 color = input.colorSeed < 0.68 ? hot : (input.colorSeed < 0.88 ? cool : pink);
    // 発生直後は白熱し、寿命とともに各色へ変化する。
    color = lerp(float3(1.0, 0.85, 0.58), color, smoothstep(0.0, 0.3, input.life));
    return float4(color * glow * fade * input.flicker * 0.50, 1.0);
}

