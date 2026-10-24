// 川の水面(Docs/Design/River.md §2-4・§7・§8): 水(海・川)共有の ShadeWater に、川専用の表面評価を差し込む。
// 表面は GDC 2023 LIGHTSPEED STUDIOS「Photon Water System」(Mao / Wu)の作り方に沿う:
//  - **FBM 波**: 振幅・周波数(波長)・速さ(うねりの動き)のパラメータで「穏やかな淀み」から「急流」までを表す
//    多オクターブのグラディエントノイズ。パラメータはその点の流れ(焼いた流速と泡 = 乱れ)から決まる
//    (講演はマテリアル ID マップで水域ごとに引く。川 1 本の中で変えるため流れで引く)。
//  - **flow map**: 焼いた流れ(LBM-SWE。§7)で世界 XZ を 2 位相で移流し(Vlachos 2010)、波全体を流す。
//  - **法線は変位から**: 高さ場と同じ関数の解析勾配で法線を出す。長い波長のオクターブは頂点も変位させる
//    (RiverFbmDisplacement。講演の「displacement → normal」を画面空間バッファでなく画素ごとの解析で行う)。
//  - **泡テクスチャ**: 流速場を flow map にして泡テクスチャを流し、泡の濃度 φ(焼いた格子泡 + 急流 + 焼けていない
//    所は岸の帯)を透明度にする。
module "ZnShaders.Shading.RiverWater";
__exported import ZnShaders.Shading.WaterMaterial; // ShadeWater / WaterVsOut / 水 VS / ヘッダ・スロット読み
import ZnShaders.Scene.PerView;                    // gViewParams
import ZnShaders.Scene.ZenMaterial;                // gLinearClamp(s2)/ gLinearWrap(s3)。単一宣言
import ZnShaders.Core.Sampling;                    // PcgHash

/** 川 1 本のパラメータ(128B。C++ RiverParamsGpu と 1:1。params バッファの kWaterHeaderBytes + slot × 128)。 */
public struct RiverParams
{
    public float scatterR;
    public float scatterG;
    public float scatterB;
    public float roughness;
    public float absorptionR;     // 1/m
    public float absorptionG;
    public float absorptionB;
    public float flowSpeed;       // m/s(正 = 中心線の向き)。焼いた流れは平均流速 1 に正規化されている
    public float rippleScale;     // FBM 波の波長の倍率(1 = 既定)
    public float rippleStrength;  // FBM 波の振幅の倍率(0.6 = 既定の 1 倍)
    public float foamBankWidth;   // 岸の泡の幅(across の正規化幅。0..1。焼けていない所だけ)
    public float foamStrength;    // 泡の濃度 φ の倍率
    public float refractionStrength;
    public float sssStrength;
    public float rapidsSpeed;     // この流速で急流(FBM が荒れ、泡が乗る。m/s)
    public uint flowSrv;          // 焼いた流れ(RGBA32F。無効 = 0xFFFFFFFF = 解析の流れ)
    public float flowUScale;      // テクスチャ u = across × flowUScale + 0.5
    public float flowVScale;      // テクスチャ v = 中心線の距離 × flowVScale + flowVBias
    public float flowVBias;
    public uint debugView;        // r.River.DebugView
    public uint foamTextureSrv;   // 泡テクスチャ(R8・mip 付き・継ぎ目なし)
    public float foamTileMeters;  // 泡テクスチャ 1 枚が覆う長さ(m)
    public float vertexSpacing;   // 帯の頂点間隔の最大(m)= 頂点を変位させるオクターブの下限
    public uint profileFlags;     // r.River.ProfileDisable(計測用: kRiverProfile*)
    public uint elevationSrv;     // 焼いた水面の盛り上がり η·g/U²(R32F・流れと同じ座標。無効 = 平ら)
    public uint displacementSrv;  // 水面変位バッファ(§11。R16F の高さ m。無効 = 変位パーティクルなし)
    public float displacementOriginX;
    public float displacementOriginZ;
    public float displacementInvSize;
    public uint profileSrv;        // 断面の表(§13。RG32F: R = 水面の下り勾配 / G = 白波(跳水・合流)。無効 = 平ら)
    public float profileInvLength; // 1 / 表の長さ(m)= 中心線の距離 → u
    public float causticsStrength; // 水底のコースティクスの強さ(§13。0 = なし)
};

// 計測用の要素別無効化(r.River.ProfileDisable。見た目は壊れる)。
public static const uint kRiverProfileNoFbm = 1u;
public static const uint kRiverProfileNoFoamTexture = 2u;
public static const uint kRiverProfileNoDisplacement = 4u;
public static const uint kRiverProfileNoFlowTexture = 8u;
public static const uint kRiverProfileNoCaustics = 16u;
public static const uint kRiverProfileNoWhiteWater = 32u;

public static const uint kRiverParamsBytes = 128;

/** 帯の頂点のうち岸の濡れ帯(uv.x = ±(2 + t)。River.md §10)か。水の頂点は |uv.x| ≤ 1。 */
public bool IsRiverBank(float2 uv)
{
    return abs(uv.x) >= 1.5;
}
public static const uint kRiverSlotMagic = 0x52564952u; // 'RIVR'(リトルエンディアン)。海の 'OCEA' と区別する

public RiverParams LoadRiverParams(uint paramsSrv, uint slot)
{
    ByteAddressBuffer buffer = (DescriptorHandle<ByteAddressBuffer>)paramsSrv;
    return buffer.Load<RiverParams>(kWaterHeaderBytes + slot * kRiverParamsBytes);
}

// ---- flow map(焼いた流れ)----

/** その点の流れ(焼いた流れ + 焼けていない分は中心線方向の一様流)。 */
public struct RiverFlowSample
{
    public float2 velocity;  // ワールド XZ(m/s)
    public float2 direction; // 単位流向(遅い所は中心線の向き)
    public float speed;      // m/s
    public float2 local;     // 帯の向き基準(along, across。平均流速 = 1)
    public float foam;       // 焼いた泡(乗算済み = 焼けていなければ 0)
    public float coverage;   // 焼きの被覆(0 = 解析の流れ)
    public float elevation;  // 焼いた水面の盛り上がり(m。η·g/U² × 流速² / g。焼けていなければ 0)
};

/**
* uv.x = across(−1..1)、uv.y = 中心線の距離(m)、tangentXZ = 中心線の向き(頂点補間)。頂点段・画素段の両方から呼ぶ。
* テクスチャは被覆 A で乗算済み = 双一次で焼けていない縁と混ざっても「焼けていない分 = 中心線方向に 1」へ戻せる。
*/
public RiverFlowSample SampleRiverFlow(RiverParams rp, float2 uv, float2 tangentXZ)
{
    const float tangentLen = length(tangentXZ);
    const float2 tangent = tangentLen > 1.0e-4 ? tangentXZ / tangentLen : float2(1.0, 0.0);
    const float2 right = float2(tangent.y, -tangent.x); // C++ BuildRibbon の right = (flow.z, −flow.x)

    float4 baked = 0.0;
    float elevationShape = 0.0;
    const float2 flowUv = float2(uv.x * rp.flowUScale + 0.5, uv.y * rp.flowVScale + rp.flowVBias);
    if (rp.flowSrv != 0xFFFFFFFFu && (rp.profileFlags & kRiverProfileNoFlowTexture) == 0)
    {
        Texture2D<float4> flowTexture = (DescriptorHandle<Texture2D<float4>>)rp.flowSrv;
        baked = flowTexture.SampleLevel(gLinearClamp, flowUv, 0.0);
        if (rp.elevationSrv != 0xFFFFFFFFu)
        {
            Texture2D<float> elevationTexture = (DescriptorHandle<Texture2D<float>>)rp.elevationSrv;
            elevationShape = elevationTexture.SampleLevel(gLinearClamp, flowUv, 0.0);
        }
    }
    RiverFlowSample flow;
    flow.coverage = saturate(baked.a);
    flow.local = baked.rg + float2(1.0 - flow.coverage, 0.0);
    flow.foam = saturate(baked.b);
    flow.velocity = (flow.local.x * tangent + flow.local.y * right) * rp.flowSpeed;
    flow.speed = length(flow.velocity);
    flow.direction = flow.speed > 1.0e-3 ? flow.velocity / flow.speed : tangent * (rp.flowSpeed < 0.0 ? -1.0 : 1.0);
    // 形(η·g/U²)× 平均流速² / g = m。急な曲がりの剥離・噴流で暴れないよう ±0.3 m に抑える
    // (実地形の急な S 字・平均 1 m/s で −0.5〜+0.33 m = River.md §8)。
    flow.elevation = clamp(elevationShape * rp.flowSpeed * rp.flowSpeed / 9.81, -0.3, 0.3);
    return flow;
}

/** flow map の 2 位相(周期 cycle 秒。位相差 0.5。各層は自分のリセット時に重み 0 = リセットが見えない)。 */
public struct RiverFlowPhases
{
    public float2 p0;
    public float2 p1;
    public float w0;
    public float w1;
};

public RiverFlowPhases RiverAdvect(float2 positionXZ, float2 velocity, float timeSeconds)
{
    const float cycle = 4.0;
    const float phase0 = frac(timeSeconds / cycle);
    const float phase1 = frac(timeSeconds / cycle + 0.5);
    RiverFlowPhases phases;
    phases.w1 = abs(2.0 * phase0 - 1.0);
    phases.w0 = 1.0 - phases.w1;
    phases.p0 = positionXZ - velocity * (phase0 * cycle);
    phases.p1 = positionXZ - velocity * (phase1 * cycle);
    return phases;
}

// ---- FBM 波 ----

/** 乱れ(0 = 穏やかな淀み / 1 = 急流)。速さ(急流の閾値に対する比)と焼いた泡(= せん断・水面勾配の大きい所)。 */
public float RiverTurbulence(RiverParams rp, RiverFlowSample flow)
{
    // 速さ: 急流の閾値の 0.6 倍から 1.3 倍で 0 → 1(既定 1.5 m/s = 0.9〜1.95 m/s。平均 1 m/s の川は中心だけ少し荒れる)。
    const float rapids = max(rp.rapidsSpeed, 0.1);
    return saturate(max(smoothstep(0.6 * rapids, 1.3 * rapids, flow.speed), flow.foam * 0.8));
}

/** FBM 波のパラメータ(講演の amplitude / frequency / speed。穏やか ↔ 急流を乱れで補間)。 */
public struct RiverFbm
{
    public float amplitude;      // 第 1 オクターブの振幅(m)
    public float baseWavelength; // 第 1 オクターブの波長(m)
    public float gain;           // オクターブごとの振幅の比
    public float ridge;          // 尾根化(急流の尖った波頭)0..1
    public float boil;           // 流れに乗った座標でのうねりの動き(m/s)
    public float stretch;        // 流れ方向への引き伸ばし(> 1 = 流れに沿って長い筋)
    public float2 flowDir;
};

public RiverFbm RiverFbmFromFlow(RiverParams rp, RiverFlowSample flow)
{
    const float t = RiverTurbulence(rp, flow);
    const float strength = max(rp.rippleStrength, 0.0) / 0.6; // 既定 0.6 = 1 倍
    const float scale = max(rp.rippleScale, 0.05);
    RiverFbm fbm;
    // 第 1 オクターブ = 頂点を変位させる長いうねり(淀みのゆるい起伏 ↔ 急流の立ち波)。細かいオクターブは画素の法線だけ。
    fbm.amplitude = lerp(0.015, 0.1, t) * strength;
    fbm.baseWavelength = lerp(4.0, 3.0, t) * scale;
    fbm.gain = lerp(0.5, 0.58, t);
    fbm.ridge = 0.7 * t;
    fbm.boil = lerp(0.12, 0.5, t);
    fbm.stretch = lerp(1.8, 1.2, t);
    fbm.flowDir = flow.direction;
    return fbm;
}

static const uint kRiverFbmOctaves = 7; // 4 m → 6 cm(淀み)/ 3 m → 5 cm(急流)

/**
* 格子点の勾配(ハッシュ 1 回・三角関数なし)。成分ごとに −1..1 の一様乱数 = 長さは揃わないが、ノイズの見た目は
* 単位勾配とほぼ同じで、画素ごとに 7 オクターブ × 2 位相 × 4 隅を引くコストが下がる(River.md §9 の計測)。
*/
float2 RiverGradientDir(int2 cell, uint seed)
{
    const uint h = PcgHash(asuint(cell.x) * 0x8DA6B343u ^ asuint(cell.y) * 0xD8163841u ^ seed * 0x9E3779B9u);
    return float2(float(h & 0xFFFFu), float(h >> 16)) * (2.0 / 65535.0) - 1.0;
}

/** グラディエントノイズ(値 ≈ −0.7..0.7)と解析微分(5 次補間)。返り値 = (値, ∂/∂x, ∂/∂y)。 */
float3 RiverGradientNoise(float2 p, uint seed)
{
    const float2 i = floor(p);
    const float2 f = p - i;
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    const float2 du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    const int2 c = int2(i);
    const float2 ga = RiverGradientDir(c, seed);
    const float2 gb = RiverGradientDir(c + int2(1, 0), seed);
    const float2 gc = RiverGradientDir(c + int2(0, 1), seed);
    const float2 gd = RiverGradientDir(c + int2(1, 1), seed);
    const float va = dot(ga, f);
    const float vb = dot(gb, f - float2(1.0, 0.0));
    const float vc = dot(gc, f - float2(0.0, 1.0));
    const float vd = dot(gd, f - float2(1.0, 1.0));
    const float k = va - vb - vc + vd;
    const float value = va + u.x * (vb - va) + u.y * (vc - va) + u.x * u.y * k;
    const float2 d = ga + u.x * (gb - ga) + u.y * (gc - ga) + u.x * u.y * (ga - gb - gc + gd)
        + du * (u.yx * k + float2(vb, vc) - va);
    return float3(value, d);
}

/** FBM 波の評価結果: 高さ(m)・勾配(∂h/∂x, ∂h/∂z)・画素で解像できず落としたオクターブの傾き分散。 */
public struct RiverFbmSample
{
    public float height;
    public float2 gradient;
    public float lostSlopeVariance;
};

/**
* FBM 波(移流済みの世界 XZ = p で評価)。
* minWavelength: この波長より短いオクターブを落とす(1 倍で 0・2 倍で 1 のフェード。画素 = 足跡の 2 倍 / 頂点 = 頂点間隔の 3 倍)。
* 落とした分の傾き分散を返す(画素段は粗さへ畳む = 海の未解像傾き分散と同じ口)。
*/
public RiverFbmSample EvaluateRiverFbm(RiverFbm fbm, float2 p, float timeSeconds, float minWavelength)
{
    const float2 f = fbm.flowDir;
    const float2 a = float2(-f.y, f.x);
    // 流れの枠: q.x = 流れ方向(引き伸ばし)・q.y = 横。
    const float2 q = float2(dot(p, f) / fbm.stretch, dot(p, a));
    RiverFbmSample s;
    s.height = 0.0;
    s.gradient = 0.0;
    s.lostSlopeVariance = 0.0;
    float amplitude = fbm.amplitude;
    float wavelength = fbm.baseWavelength;
    [unroll]
    for (uint octave = 0; octave < kRiverFbmOctaves; ++octave)
    {
        const float k = 1.0 / wavelength;
        const float keep = saturate(wavelength / max(minWavelength, 1.0e-4) - 1.0);
        // ノイズの勾配の RMS ≈ 0.7 / 単位 = 傾きの分散 ≈ (振幅 · k · 0.7)² を 2 軸ぶん。
        const float slope = amplitude * k * 0.7;
        s.lostSlopeVariance += (1.0 - keep * keep) * slope * slope * 2.0;
        if (keep <= 0.0)
        {
            // 解像できない(画素の足跡 / 頂点間隔より短い)= ノイズを引かない(傾き分散だけ積んで次へ)。
            amplitude *= fbm.gain;
            wavelength *= 0.5;
            continue;
        }
        // オクターブごとに回して格子の向きを散らし、別々の向きにゆっくり動かす(講演の speed = うねりの動き)。
        const float angle = float(octave) * 0.9;
        const float ca = cos(angle);
        const float sa = sin(angle);
        const float2 rq = float2(ca * q.x - sa * q.y, sa * q.x + ca * q.y);
        const float driftAngle = float(octave) * 2.1 + 0.4;
        const float2 drift = float2(cos(driftAngle), sin(driftAngle)) * (fbm.boil * timeSeconds * k * (1.0 + 0.25 * float(octave)));
        const float3 n = RiverGradientNoise(rq * k + drift + float2(17.3, 9.1) * float(octave), octave + 1u);
        // 尾根化(急流の尖った波頭): v → lerp(v, 0.35 − |v|, ridge)。
        const float sgn = n.x >= 0.0 ? 1.0 : -1.0;
        const float value = lerp(n.x, 0.35 - abs(n.x), fbm.ridge);
        const float2 dValue = lerp(n.yz, -sgn * n.yz, fbm.ridge);
        // 勾配をワールドへ: ∂(rq·k)/∂q = k · rot → q 空間の勾配 = k · rotᵀ · dValue → ∂q/∂p = [f / stretch ; a]。
        const float2 gq = float2(ca * dValue.x + sa * dValue.y, -sa * dValue.x + ca * dValue.y) * k;
        const float2 gradient = gq.x * (f / fbm.stretch) + gq.y * a;
        s.height += amplitude * keep * value;
        s.gradient += amplitude * keep * gradient;
        amplitude *= fbm.gain;
        wavelength *= 0.5;
    }
    return s;
}

/** 2 位相の FBM(flow map で流す)。 */
public RiverFbmSample EvaluateRiverFbmAdvected(RiverFbm fbm, RiverFlowPhases phases, float timeSeconds, float minWavelength)
{
    const RiverFbmSample s0 = EvaluateRiverFbm(fbm, phases.p0, timeSeconds, minWavelength);
    const RiverFbmSample s1 = EvaluateRiverFbm(fbm, phases.p1, timeSeconds, minWavelength);
    RiverFbmSample s;
    s.height = s0.height * phases.w0 + s1.height * phases.w1;
    s.gradient = s0.gradient * phases.w0 + s1.gradient * phases.w1;
    s.lostSlopeVariance = s0.lostSlopeVariance * phases.w0 + s1.lostSlopeVariance * phases.w1;
    return s;
}

/**
* 頂点の変位(長い波長のオクターブだけ。画素段の法線は全オクターブの勾配 = 変位した形と一致する)。
* 水 VS(WaterVertexStage)へ差し込む(magic が川のときだけ = RiverForward の VS が確かめる)。
*/
public struct RiverFbmDisplacement : IWaterVertexDisplacement
{
    public RiverParams rp;
    public float timeSeconds;

    public float3 Displace(float3 positionWS, float2 uv, float3 tangentWS)
    {
        if ((rp.profileFlags & kRiverProfileNoDisplacement) != 0 || IsRiverBank(uv))
        {
            return 0.0; // 岸の濡れ帯は地形に沿ったまま
        }
        const RiverFlowSample flow = SampleRiverFlow(rp, uv, tangentWS.xz);
        const RiverFbm fbm = RiverFbmFromFlow(rp, flow);
        const RiverFlowPhases phases = RiverAdvect(positionWS.xz, flow.velocity, timeSeconds);
        // 頂点間隔の 3 倍より長い波長(1 波長に 3 頂点以上)を変位させる(フェードは 3〜6 倍)。
        const RiverFbmSample s = EvaluateRiverFbmAdvected(fbm, phases, timeSeconds, 3.0 * max(rp.vertexSpacing, 0.05));
        // + 焼いた水面の盛り上がり(曲がりの片勾配・障害物の前の盛り上がりと後ろの落ち込み。講演の焼いた Height map)
        // + 変位パーティクル(波紋・航跡。§11)。
        return float3(0.0, s.height + flow.elevation + SampleRiverDisplacement(rp, positionWS.xz, false).height, 0.0);
    }
};

// ---- 泡 ----

/**
* 泡の濃度 φ(0..): 焼いた格子泡 × 流れのエネルギー + 焼けていない所の岸の帯 + 急流。
* 焼きは流速を平均で正規化している(泡の出る**場所**)= 量は実際の速さで決める: (速さ / 急流の閾値)²
* (講演の巻き込みのしきい値は m/s の速度差 = 速い川ほど泡が多い)。
*/
public float RiverFoamSource(RiverParams rp, float2 uv, RiverFlowSample flow)
{
    const float acrossAbs = saturate(abs(uv.x));
    const float bank = smoothstep(1.0 - max(rp.foamBankWidth, 1.0e-3), 1.0, acrossAbs);
    const float rapidsSpeed = max(rp.rapidsSpeed, 0.1);
    const float energy = saturate((flow.speed / rapidsSpeed) * (flow.speed / rapidsSpeed));
    const float rapids = smoothstep(rapidsSpeed, rapidsSpeed * 1.6, flow.speed);
    return rp.foamStrength * (flow.foam * 1.2 * energy + (1.0 - flow.coverage) * bank * 1.2 + rapids * 0.6);
}

/** 泡テクスチャを flow map の 2 位相で流して引く(0..1)。テクスチャが無ければ 0.5(一様)。 */
float RiverFoamTexture(RiverParams rp, RiverFlowPhases phases)
{
    if (rp.foamTextureSrv == 0xFFFFFFFFu || (rp.profileFlags & kRiverProfileNoFoamTexture) != 0)
    {
        return 0.5;
    }
    Texture2D<float> foamTexture = (DescriptorHandle<Texture2D<float>>)rp.foamTextureSrv;
    const float invTile = 1.0 / max(rp.foamTileMeters, 0.1);
    // 2 位相で模様の向きをずらす(同じ模様が重なって見えない)。
    const float t0 = foamTexture.Sample(gLinearWrap, phases.p0 * invTile);
    const float t1 = foamTexture.Sample(gLinearWrap, float2(phases.p1.y, -phases.p1.x) * invTile + 0.37);
    return t0 * phases.w0 + t1 * phases.w1;
}

// ---- 水面変位パーティクル(River.md §11)----

/** 水面変位バッファの 1 点(§11)。 */
public struct RiverDisplacementSample
{
    public float height;    // m
    public float2 gradient; // ∂h/∂x, ∂h/∂z
    public float foam;      // 泡の濃度 φ への加算(負 = 消す)
};

/**
* 水面変位バッファ(変位パーティクルが描いた波紋・航跡。R = 高さ m / G = 泡)の高さ・勾配・泡。窓の外 / 無効は 0。
* 窓の縁 10% で 0 へ落とす(窓の境目で段差が見えない)。勾配は 1 テクセル差分(9 cm)。wantGradient = false で 1 回だけ読む。
*/
public RiverDisplacementSample SampleRiverDisplacement(RiverParams rp, float2 positionXZ, bool wantGradient)
{
    RiverDisplacementSample o;
    o.height = 0.0;
    o.gradient = 0.0;
    o.foam = 0.0;
    if (rp.displacementSrv == 0xFFFFFFFFu)
    {
        return o;
    }
    const float2 uv = (positionXZ - float2(rp.displacementOriginX, rp.displacementOriginZ)) * rp.displacementInvSize;
    const float2 edge = min(uv, 1.0 - uv);
    const float fade = saturate(min(edge.x, edge.y) * 10.0);
    if (fade <= 0.0)
    {
        return o;
    }
    Texture2D<float2> displacement = (DescriptorHandle<Texture2D<float2>>)rp.displacementSrv;
    const float2 center = displacement.SampleLevel(gLinearClamp, uv, 0.0);
    o.height = center.x * fade;
    o.foam = center.y * fade;
    if (wantGradient)
    {
        uint width;
        uint height;
        displacement.GetDimensions(width, height);
        const float texelUv = 1.0 / float(max(width, 1u));
        const float texelMeters = texelUv / max(rp.displacementInvSize, 1.0e-6);
        const float hx = displacement.SampleLevel(gLinearClamp, uv + float2(texelUv, 0.0), 0.0).x;
        const float hz = displacement.SampleLevel(gLinearClamp, uv + float2(0.0, texelUv), 0.0).x;
        o.gradient = float2(hx - center.x, hz - center.x) / texelMeters * fade;
    }
    return o;
}

// ---- 岸(River.md §10)----

/**
* 岸の濡れ帯の色: 水パス前の不透明シーン(地形)の色を濡れで暗くする(拡散は albedo に比例 = 照明済みの色を同じ比で
* 暗くするのは拡散についてほぼ厳密)。濡れ = 頂点の値(水面からの高さ × 水際からの距離。CPU)を世界 XZ のノイズで崩す
* (水際に平行な直線にならない)。
*/
public float3 RiverBankColor(RiverParams rp, WaterShadingHeader header, WaterVsOut input)
{
    const float3 scene = WaterSceneColorAtPixel(header, input);
    const float n = RiverGradientNoise(input.positionWS.xz * 0.8, 91u).x + 0.5 * RiverGradientNoise(input.positionWS.xz * 2.3, 92u).x;
    const float wet = saturate(saturate(input.uv0.y) * 1.35 + n * 0.45 - 0.2);
    // 濡れたつや(§13): 面の上の薄い水膜の鏡面(空・太陽)。法線 = 岸の帯の面(画素の位置の微分。裏向きは返す)。
    // 水膜は平らな水たまりほど滑らか = 水際に近い(濡れが濃い)ほど粗さを下げる。
    float3 N = normalize(cross(ddy(input.positionWS), ddx(input.positionWS)));
    N = N.y < 0.0 ? -N : N;
    const float roughness = lerp(0.45, 0.12, wet) + 0.06 * n;
    return scene * lerp(1.0, 0.45, wet) + WaterWetFilmSpecular(header, input, N, saturate(roughness)) * wet;
}

// ---- 断面の表: 滝・段差・跳水・合流(River.md §13)----

/** 断面の表の 1 点。 */
public struct RiverProfileSample
{
    public float slope; // 水面の下り勾配(流れの向きに下る = 正)
    public float white; // 白波(段差の下の跳水・合流の混ざり。0..1)
};

public RiverProfileSample SampleRiverProfile(RiverParams rp, float distance)
{
    RiverProfileSample o;
    o.slope = 0.0;
    o.white = 0.0;
    if (rp.profileSrv == 0xFFFFFFFFu || (rp.profileFlags & kRiverProfileNoWhiteWater) != 0)
    {
        return o;
    }
    Texture2D<float2> profile = (DescriptorHandle<Texture2D<float2>>)rp.profileSrv;
    const float2 v = profile.SampleLevel(gLinearClamp, float2(distance * rp.profileInvLength, 0.5), 0.0);
    o.slope = v.x;
    o.white = v.y;
    return o;
}

/** 落水の強さ(勾配 0.2 で始まり 0.6 で滝)。 */
public float RiverFallAmount(RiverProfileSample profile)
{
    return smoothstep(0.2, 0.6, profile.slope);
}

/** 水際の泡の濃度(水厚が薄い所 = 岸に打ち寄せる線)。 */
public float RiverShoreFoam(WaterShadingHeader header, WaterVsOut input)
{
    const float thickness = WaterThicknessAtPixel(header, input);
    return 1.0 - smoothstep(0.03, 0.3, thickness);
}

// ---- デバッグ表示 ----

/** r.River.DebugView(1 流れ: R = along / G = 0.5 + across / B = 逆流、2 泡の濃度 φ、3 焼きの被覆、4 乱れ = FBM の穏やか↔急流、
* 5 水面の盛り上がり: 赤 = 上(0.1 m で飽和)/ 青 = 下)。 */
public float3 RiverDebugColor(RiverParams rp, float2 uv, float2 positionXZ, RiverFlowSample flow)
{
    if (rp.debugView == 7)
    {
        // 断面の表(§13): 赤 = 落水(勾配)、緑 = 白波(跳水・合流)。
        const RiverProfileSample profile = SampleRiverProfile(rp, uv.y);
        return float3(RiverFallAmount(profile), profile.white, 0.15);
    }
    if (rp.debugView == 6)
    {
        // 変位パーティクル(§11)の高さ: 赤 = 上・青 = 下(±5 cm で飽和)、緑 = 泡(足す)。窓の外 / 無効は暗い灰。
        const RiverDisplacementSample d = SampleRiverDisplacement(rp, positionXZ, false);
        return rp.displacementSrv == 0xFFFFFFFFu ? 0.1
            : float3(saturate(d.height * 20.0), 0.15 + 0.85 * saturate(d.foam), saturate(-d.height * 20.0));
    }
    if (rp.debugView == 1)
    {
        return float3(saturate(flow.local.x * 0.5), saturate(0.5 + flow.local.y), saturate(-flow.local.x));
    }
    if (rp.debugView == 2)
    {
        return saturate(RiverFoamSource(rp, uv, flow)).xxx;
    }
    if (rp.debugView == 5)
    {
        return float3(saturate(flow.elevation * 10.0), 0.15, saturate(-flow.elevation * 10.0));
    }
    if (rp.debugView == 4)
    {
        const float t = RiverTurbulence(rp, flow);
        return float3(t, 0.2 * (1.0 - t), 1.0 - t);
    }
    return float3(flow.coverage, flow.coverage, 1.0 - flow.coverage) * 0.8;
}

// ---- 表面評価 ----

/**
* 川の表面評価 → 水の WaterSurfaceSample。flow = SampleRiverFlow。
* outFlowDir = 正規化した流向(異方性 GGX の接線へ)。
*/
public WaterSurfaceSample EvaluateRiverSurface(RiverParams rp, WaterShadingHeader header, WaterVsOut input, RiverFlowSample flowIn,
    float timeSeconds, out float2 outFlowDir)
{
    // 滝・段差(§13): 急な所は落水 = 速く流れ(泡の模様が伸びる)、乱れ(FBM)と泡を上げる。段差の下(跳水)と合流も白波。
    const RiverProfileSample profile = SampleRiverProfile(rp, input.uv0.y);
    const float fall = RiverFallAmount(profile);
    RiverFlowSample flow = flowIn;
    flow.velocity *= 1.0 + 2.5 * fall;
    flow.speed *= 1.0 + 2.5 * fall;
    flow.foam = max(flow.foam, max(fall, profile.white));
    outFlowDir = flow.direction;
    const RiverFbm fbm = RiverFbmFromFlow(rp, flow);
    const RiverFlowPhases phases = RiverAdvect(input.positionWS.xz, flow.velocity, timeSeconds);

    // 画素の足跡(m)の 2 倍より短い波長は落として粗さへ(手続きの法線は mip を持たない = エイリアスの代わり)。
    const float footprint = max(length(ddx(input.positionWS.xz)), length(ddy(input.positionWS.xz)));
    RiverFbmSample wave;
    wave.height = 0.0;
    wave.gradient = 0.0;
    wave.lostSlopeVariance = 0.0;
    if ((rp.profileFlags & kRiverProfileNoFbm) == 0)
    {
        wave = EvaluateRiverFbmAdvected(fbm, phases, timeSeconds, 2.0 * footprint);
    }
    // 変位パーティクル(§11)の勾配も足す = 波紋・航跡が法線に出る(頂点の変位と同じ高さ場)。
    const RiverDisplacementSample particle = SampleRiverDisplacement(rp, input.positionWS.xz, true);
    const float2 gradient = wave.gradient + particle.gradient;
    // 面(帯の頂点法線 = 流れの向きの水面の勾配で傾いた面)の高さ場の勾配に波の勾配を足す(滝・段差でも面に沿った法線)。
    const float3 baseN = normalize(input.normalWS);
    const float baseY = max(baseN.y, 0.1);
    const float3 N = normalize(float3(baseN.x / baseY - gradient.x, 1.0, baseN.z / baseY - gradient.y));

    // 泡: φ を透明度に、泡テクスチャで千切る(φ が濃いほどテクスチャの薄い所まで残る)。
    // + 水際の泡の線(水厚 0.3 m 未満。§10)+ 変位パーティクルの泡(航跡・波紋の白。負 = 泡を押しのける。§11)。
    const float phi = saturate(RiverFoamSource(rp, input.uv0, flow) + 0.7 * rp.foamStrength * RiverShoreFoam(header, input)
        + particle.foam + 0.9 * fall + profile.white);
    const float pattern = RiverFoamTexture(rp, phases);
    const float coverage = saturate((phi - (1.0 - pattern) * 0.9) * 2.5);

    WaterSurfaceSample s;
    s.normalWS = N;
    s.coverage = coverage;
    s.rawFoam = phi;
    s.bubble = 0.0;
    s.submerged = coverage * 0.5 + phi * 0.15;
    // 落としたオクターブの傾き分散 + 基礎の粗さ(海の未解像傾き分散と同じ口 = α² へ足される)。
    s.slopeVariance = 0.0015 + wave.lostSlopeVariance;
    s.slopeVarianceAniso = float2(s.slopeVariance, s.slopeVariance);
    s.displacementSum = float3(0.0, wave.height, 0.0);
    return s;
}

/** 川の物性 → 水の WaterShadingInputs(マテリアル差し込みは River.md §6)。 */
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
