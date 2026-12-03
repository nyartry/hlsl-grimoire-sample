// GPU 火花: 1 スレッドが 1 粒子の寿命・速度・位置を更新し、
// 同じバッファを頂点シェーダーが読み取って四角形として描く。
// CPU へ粒子を読み戻さず、シミュレーションから描画まで GPU 内で完結する。
struct Particle
{
    float4 positionAge; // xy: 画面内の位置、z: 粒子ごとの大きさ、w: 経過秒
    float4 velocityLife; // xy: 速度、z: 色の選択、w: 寿命秒
};

cbuffer Simulation : register(b0)
{
    float4 parameters; // deltaTime, elapsedTime, burst, viewport aspect ratio
    uint activeCount;
    uint3 padding;
};

RWStructuredBuffer<Particle> particlesOut : register(u0);
StructuredBuffer<Particle> particlesIn : register(t0);

static const float PI = 3.14159265359;

// スレッド ID と発生時刻から再現可能な乱数を作る。
uint Hash(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352d;
    x ^= x >> 15;
    x *= 0x846ca68b;
    return x ^ (x >> 16);
}
float Random01(uint seed)
{
    return (Hash(seed) & 0x00ffffff) / 16777216.0;
}

Particle SpawnParticle(uint id)
{
    uint seed = id * 17u + (uint)(parameters.y * 1000.0) * 747796405u;
    float angle = Random01(seed + 1u) * (2.0 * PI);
    float speed = lerp(0.30, 1.75, pow(Random01(seed + 2u), 0.65));
    float2 direction = float2(cos(angle), sin(angle));
    Particle p;
    // 全粒子を完全に同じ場所に置くと白く飽和するため小さく拡散する。
    float radius = sqrt(Random01(seed + 3u)) * 0.045;
    p.positionAge = float4(direction * radius + float2(0.0, -0.12),
                           lerp(0.65, 1.4, Random01(seed + 4u)), 0.0);
    p.velocityLife = float4(direction * speed + float2(0.0, 0.48),
                            Random01(id * 31u + 9u),
                            lerp(0.8, 2.5, Random01(seed + 5u)));
    return p;
}

[numthreads(256, 1, 1)]
void CSMain(uint3 dispatchId : SV_DispatchThreadID)
{
    uint id = dispatchId.x;
    if (id >= activeCount) return;

    // 初回の UAV 内容は未定義。burst 時は必ず読み込みより先に初期化する。
    if (parameters.z > 0.5)
    {
        particlesOut[id] = SpawnParticle(id);
        return;
    }

    Particle p = particlesOut[id];
    float dt = clamp(parameters.x, 0.0, 0.05);
    p.positionAge.w += dt;
    if (p.positionAge.w >= p.velocityLife.w || p.velocityLife.w <= 0.0)
    {
        particlesOut[id] = SpawnParticle(id);
        return;
    }

    // 6 段の流れ場を重ねる。sin(x)sin(y) の流線関数の回転を
    // 解析的に求めるため、渦のある発散しない風になる。周波数は 1.8 倍、
    // 各段の強さは半分にし、時間で流れを動かす。CPU 版も同じ式を使う。
    float2 turbulence = float2(0.0, 0.0);
    float frequency = 2.0;
    float amplitude = 1.0;
    [unroll]
    for (int octave = 0; octave < 6; ++octave)
    {
        float x = p.positionAge.x * frequency + parameters.y * 0.7;
        float y = p.positionAge.y * frequency - parameters.y * 0.5;
        turbulence.x += amplitude * sin(x) * cos(y);
        turbulence.y -= amplitude * cos(x) * sin(y);
        frequency *= 1.8;
        amplitude *= 0.5;
    }
    p.velocityLife.xy += turbulence * (0.55 * dt);

    // 抵抗と重力を積分。床との簡易衝突はゲームの火花を想定している。
    p.velocityLife.xy *= max(0.0, 1.0 - 0.34 * dt);
    p.velocityLife.y -= 0.85 * dt;
    p.positionAge.xy += p.velocityLife.xy * dt;
    if (p.positionAge.y < -0.86 && p.velocityLife.y < 0.0)
    {
        p.positionAge.y = -0.86;
        p.velocityLife.y *= -0.48;
        p.velocityLife.x *= 0.78;
    }
    particlesOut[id] = p;
}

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

