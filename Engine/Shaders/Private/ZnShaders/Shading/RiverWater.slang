// 川の水面(Docs/Design/River.md §2-4・§7): 海と同じ ShadeOceanWater に、川専用の表面評価を差し込む。
//  - 流れ = 焼いた流れ(LBM-SWE。帯の座標のテクスチャ・帯の向き基準)。焼けていない所は頂点の流向(tangent.xz)× 流速。
//    流向マップ 2 位相で世界 XZ を移流し、手続きさざ波法線(方向つき正弦 + 値ノイズ勾配)を 2 枚評価してブレンド
//    (Vlachos 2010 型。リセットが見えない)。テクスチャ資産に依存しない。
//  - 泡 = 焼いた泡(格子泡: 流速の勾配 + 水面の勾配を移流・拡散)+ 急流。焼けていない所は岸(帯の縁)。
//    移流する値ノイズで千切って coverage へ(海と同じ拡散層合成)。
//  - 遠景はさざ波の強さを距離で落とし、落とした分を傾き分散へ(海の未解像傾き分散と同じ口)。
module "ZnShaders.Shading.RiverWater";
__exported import ZnShaders.Shading.WaterMaterial; // ShadeOceanWater / OceanWaterVsOut / ヘッダ・スロット読み
import ZnShaders.Scene.PerView;                    // gViewParams(カメラ位置 = 遠景のさざ波フェード)
import ZnShaders.Scene.ZenMaterial;                // gLinearClamp(s2。単一宣言)

/** 川 1 本のパラメータ(80B。C++ RiverParamsGpu と 1:1。params バッファの kOceanHeaderBytes + slot × 80)。 */
public struct RiverParams
{
    public float scatterR;
    public float scatterG;
    public float scatterB;
    public float roughness;
    public float absorptionR;     // 1/m
    public float absorptionG;
    public float absorptionB;
    public float flowSpeed;       // m/s(正 = 中心線の向き)
    public float rippleScale;     // さざ波の波長の倍率(1 = 既定 0.6 m 前後)
    public float rippleStrength;  // 法線の傾き(0..1)
    public float foamBankWidth;   // 岸の泡の幅(across の正規化幅。0..1)
    public float foamStrength;    // 泡の coverage 倍率
    public float refractionStrength;
    public float sssStrength;
    public float rapidsSpeed;     // この流速以上で全面に泡(m/s)
    public uint flowSrv;          // 焼いた流れ(RGBA32F。無効 = 0xFFFFFFFF = 解析の流れ)
    public float flowUScale;      // テクスチャ u = across × flowUScale + 0.5
    public float flowVScale;      // テクスチャ v = 中心線の距離 × flowVScale + flowVBias
    public float flowVBias;
    public uint debugView;        // r.River.DebugView
};

public static const uint kRiverParamsBytes = 80;
public static const uint kRiverSlotMagic = 0x52564952u; // 'RIVR'(リトルエンディアン)。海の 'OCEA' と区別する

public RiverParams LoadRiverParams(uint paramsSrv, uint slot)
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)paramsSrv;
    return buffer.Load<RiverParams>(kOceanHeaderBytes + slot * kRiverParamsBytes);
}

// ---- 値ノイズ(世界 XZ 固定。海の OceanValueNoise と同じ形だが、川はモジュール内で完結させる)----
float RiverHash2(float2 cell)
{
    return frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
}

/** 値ノイズ(0..1)と、その勾配(解析でなく双一次補間の微分 = 法線用に十分)。 */
float RiverValueNoise(float2 p, out float2 grad)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float a = RiverHash2(i);
    const float b = RiverHash2(i + float2(1.0, 0.0));
    const float c = RiverHash2(i + float2(0.0, 1.0));
    const float d = RiverHash2(i + float2(1.0, 1.0));
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float2 du = 6.0 * f * (1.0 - f);
    const float v = lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
    const float dx = lerp(b - a, d - c, u.y) * du.x;
    const float dy = lerp(c - a, d - b, u.x) * du.y;
    grad = float2(dx, dy);
    return v;
}

/**
* さざ波の高さ場の勾配(∂h/∂x, ∂h/∂z)。流向に沿って細長い方向つき正弦 3 オクターブ + 値ノイズの勾配。
* p = 移流済みの世界 XZ(m)。flow = 単位流向。scale = 波長倍率。
*/
float2 RiverRippleGradient(float2 p, float2 flow, float scale)
{
    const float2 across = float2(-flow.y, flow.x);
    float2 g = 0.0;
    // 横波(流れに直交する筋 = 川面の代表的なパターン)。波長 0.6 / 0.35 / 0.2 m。
    const float k0 = 2.0 * 3.14159265 / (0.6 * scale);
    const float k1 = 2.0 * 3.14159265 / (0.35 * scale);
    const float k2 = 2.0 * 3.14159265 / (0.2 * scale);
    const float2 d0 = normalize(flow + 0.35 * across);
    const float2 d1 = normalize(flow - 0.5 * across);
    const float2 d2 = normalize(flow + 0.15 * across);
    g += d0 * (0.020 * k0 * cos(k0 * dot(d0, p)));
    g += d1 * (0.010 * k1 * cos(k1 * dot(d1, p) + 1.7));
    g += d2 * (0.005 * k2 * cos(k2 * dot(d2, p) + 0.4));
    // 値ノイズの勾配(等方の細かい乱れ。波長 ≈ 0.8 m / 0.3 m)。
    float2 gn0, gn1;
    const float unused0 = RiverValueNoise(p * (1.25 / scale), gn0);
    const float unused1 = RiverValueNoise(p * (3.3 / scale) + 17.0, gn1);
    g += gn0 * (0.012 * 1.25 / scale) + gn1 * (0.006 * 3.3 / scale);
    return g;
}

/** 泡の千切りノイズ(移流する 2 オクターブの値ノイズ。0..1)。 */
float RiverFoamNoise(float2 p)
{
    float2 unused;
    const float n0 = RiverValueNoise(p * 0.9, unused);
    const float n1 = RiverValueNoise(p * 2.7 + 5.0, unused);
    return saturate(0.65 * n0 + 0.35 * n1);
}

/** その点の流れ(焼いた流れ + 焼けていない分は中心線方向の一様流)。 */
public struct RiverFlowSample
{
    public float2 velocity;  // ワールド XZ(m/s)
    public float2 direction; // 単位流向(遅い所は中心線の向き)
    public float speed;      // m/s
    public float2 local;     // 帯の向き基準(along, across。平均流速 = 1)
    public float foam;       // 焼いた泡(乗算済み = 焼けていなければ 0)
    public float coverage;   // 焼きの被覆(0 = 解析の流れ)
};

/**
* input.tangentWS.xz = 中心線の向き(頂点補間)、input.uv0.x = across(−1..1)、input.uv0.y = 中心線の距離(m)。
* テクスチャは被覆 A で乗算済み = 双一次で焼けていない縁と混ざっても「焼けていない分 = 中心線方向に 1」へ戻せる。
*/
public RiverFlowSample SampleRiverFlow(RiverParams rp, OceanWaterVsOut input)
{
    float2 tangent = input.tangentWS.xz;
    const float tangentLen = length(tangent);
    tangent = tangentLen > 1.0e-4 ? tangent / tangentLen : float2(1.0, 0.0);
    const float2 right = float2(tangent.y, -tangent.x); // C++ BuildRibbon の right = (flow.z, −flow.x)

    float4 baked = 0.0;
    if (rp.flowSrv != 0xFFFFFFFFu)
    {
        Texture2D<float4> flowTexture = (DescriptorHandle<Texture2D<float4>>)rp.flowSrv;
        const float2 uv = float2(input.uv0.x * rp.flowUScale + 0.5, input.uv0.y * rp.flowVScale + rp.flowVBias);
        baked = flowTexture.SampleLevel(gLinearClamp, uv, 0.0);
    }
    RiverFlowSample flow;
    flow.coverage = saturate(baked.a);
    flow.local = baked.rg + float2(1.0 - flow.coverage, 0.0);
    flow.foam = saturate(baked.b);
    flow.velocity = (flow.local.x * tangent + flow.local.y * right) * rp.flowSpeed;
    flow.speed = length(flow.velocity);
    flow.direction = flow.speed > 1.0e-3 ? flow.velocity / flow.speed : tangent * (rp.flowSpeed < 0.0 ? -1.0 : 1.0);
    return flow;
}

/** 泡の元(0..): 焼いた泡 + 焼けていない所の岸の帯 + 急流。 */
public float RiverFoamSource(RiverParams rp, OceanWaterVsOut input, RiverFlowSample flow)
{
    const float acrossAbs = saturate(abs(input.uv0.x));
    const float bank = smoothstep(1.0 - max(rp.foamBankWidth, 1.0e-3), 1.0, acrossAbs);
    const float rapids = smoothstep(rp.rapidsSpeed, rp.rapidsSpeed * 1.6, flow.speed);
    return rp.foamStrength * (flow.foam * 1.2 + (1.0 - flow.coverage) * bank * 1.2 + rapids * 0.6);
}

/** r.River.DebugView(1 流れ: R = along / G = 0.5 + across / B = 逆流、2 泡の元、3 焼きの被覆)。 */
public float3 RiverDebugColor(RiverParams rp, OceanWaterVsOut input, RiverFlowSample flow)
{
    if (rp.debugView == 1)
    {
        return float3(saturate(flow.local.x * 0.5), saturate(0.5 + flow.local.y), saturate(-flow.local.x));
    }
    if (rp.debugView == 2)
    {
        return saturate(RiverFoamSource(rp, input, flow)).xxx;
    }
    return float3(flow.coverage, flow.coverage, 1.0 - flow.coverage) * 0.8;
}

/**
* 川の表面評価 → 海と同じ OceanSurfaceSample。flow = SampleRiverFlow。
* outFlowDir = 正規化した流向(異方性 GGX の接線へ)。
*/
public OceanSurfaceSample EvaluateRiverSurface(RiverParams rp, OceanWaterVsOut input, RiverFlowSample flowSample, float timeSeconds,
    out float2 outFlowDir)
{
    const float2 flow = flowSample.direction;
    outFlowDir = flow;

    // ---- 流向マップ 2 位相(周期 cycle 秒。位相差 0.5。各層は自分のリセット時に重み 0)----
    const float cycle = 4.0;
    const float phase0 = frac(timeSeconds / cycle);
    const float phase1 = frac(timeSeconds / cycle + 0.5);
    const float w1 = abs(2.0 * phase0 - 1.0);
    const float w0 = 1.0 - w1;
    const float2 p = input.positionWS.xz;
    const float2 p0 = p - flowSample.velocity * (phase0 * cycle);
    const float2 p1 = p - flowSample.velocity * (phase1 * cycle);

    // ---- 遠景でさざ波を落とす(手続き法線は mip を持たない = エイリアスの代わりに傾き分散へ回す)----
    const float dist = length(gViewParams.cameraWorldPos - input.positionWS);
    const float fade = saturate(1.0 - dist / 200.0);
    const float strength = saturate(rp.rippleStrength) * fade;
    const float scale = max(rp.rippleScale, 0.05);
    const float2 g = (RiverRippleGradient(p0, flow, scale) * w0 + RiverRippleGradient(p1, flow, scale) * w1) * strength;
    const float3 N = normalize(float3(-g.x, 1.0, -g.y));

    // ---- 泡: 焼いた泡(焼けていない所は岸の帯)+ 急流。移流する値ノイズで千切る ----
    const float noise = RiverFoamNoise(p0 * 0.8) * w0 + RiverFoamNoise(p1 * 0.8) * w1;
    const float foamRaw = saturate(RiverFoamSource(rp, input, flowSample));
    // しきい値溶解: 泡が濃いほどノイズの低い所まで残る(縁がレース状に千切れる)。
    const float coverage = saturate((foamRaw - (1.0 - noise) * 0.9) * 2.5) * fade;

    OceanSurfaceSample s;
    s.normalWS = N;
    s.coverage = coverage;
    s.rawFoam = foamRaw;
    s.bubble = 0.0;
    s.submerged = coverage * 0.5;
    // 落としたさざ波の傾き分散(強さの残り)+ 基礎の粗さ。海の未解像傾き分散と同じ口(α² へ足される)。
    const float lost = saturate(rp.rippleStrength) * (1.0 - fade);
    s.slopeVariance = 0.0015 + 0.02 * lost * lost;
    s.slopeVarianceAniso = float2(s.slopeVariance, s.slopeVariance);
    s.displacementSum = 0.0;
    return s;
}

/** 川の物性 → 海の WaterShadingInputs(マテリアル差し込みは River.md §6)。 */
public WaterShadingInputs RiverShadingInputs(RiverParams rp, float3 normalWS)
{
    WaterShadingInputs w;
    w.scatterColor = float3(rp.scatterR, rp.scatterG, rp.scatterB);
    w.roughness = rp.roughness;
    w.normalWS = normalWS;
    w.emissive = 0.0;
    w.absorption = float3(rp.absorptionR, rp.absorptionG, rp.absorptionB);
    w.refractionStrength = rp.refractionStrength;
    w.sssStrength = rp.sssStrength;
    w.foamColor = float3(0.86, 0.9, 0.92);
    w.foamRoughness = 0.6;
    w.foamMask = 1.0;
    w.specularScale = 1.0;
    w.scatterIntensity = 1.0;
    return w;
}
