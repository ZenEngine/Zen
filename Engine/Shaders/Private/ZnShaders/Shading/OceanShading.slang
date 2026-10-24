// 海洋シェーディングのモジュール(Docs/Design/Ocean.md §2)。
// OceanResolve(不透明フォールバック = VisBuffer リゾルブ)と OceanForward(半透明 forward)が
// ノードのスロット表と FFT の表面評価(4 カスケード合成法線 + foam + 未解像傾き分散)を共有する。
// params ヘッダ・表面サンプル・実効粗さは水(海・川)共有 = ZnShaders.Shading.WaterShading。
// スロット表のレイアウトは C++ ZnRenderer/OceanFeature.h の OceanSlotGpu と 1:1。
module "ZnShaders.Shading.OceanShading";

// GlobalRootSignature の静的サンプラ(s3 = LinearWrap トリリニア)。モジュール内専用。
import ZnShaders.Scene.ZenMaterial; // gLinearWrap(s3。静的サンプラの単一宣言)
import ZnShaders.Core.Sampling;     // PcgHash(泡ディテールノイズの正典 hash)
import ZnShaders.Shading.OceanFoamModel; // OceanFoamSource(蓄積 CS と同じ発生式)
__exported import ZnShaders.Shading.WaterShading; // 水の共有 params ヘッダ・表面サンプル・実効粗さ

public static const uint kOceanSlotBytes = 16;
public static const uint kOceanSlopeTableMips = 10;
public static const float kOceanFoamResolution = 1024.0; // OceanSimulation::kFoamResolution と一致

// 計測用: 表面評価の要素別無効化(header.debugView >> 16)。見た目は壊れる。
public static const uint kOceanSurfaceProfileNoLace = 1u;           // 泡のレースノイズ 3 オクターブ
public static const uint kOceanSurfaceProfileNoFoam = 2u;           // 泡全体(発生式 + クリップマップ + レース)
public static const uint kOceanSurfaceProfileCascade0Only = 4u;     // カスケード 1..3 の SampleGrad を省く
public static const uint kOceanSurfaceProfileNoSlopeResidual = 8u;  // 未解像傾き分散の表引き

/** header.debugView の表示モード(下位 16bit)。 */
public uint OceanDebugMode(WaterShadingHeader header)
{
    return header.debugView & 0xFFFFu;
}

/** スロット表要素(16B)。 */
public struct OceanSlotInfo
{
    public float originX;
    public float originZ;
    public float size;
    public float _pad;
};

public OceanSlotInfo LoadOceanSlot(uint paramsSrv, uint slot)
{
    ByteAddressBuffer buffer = nonuniform((DescriptorHandle<ByteAddressBuffer>)paramsSrv); // 理由は LoadWaterHeader
    return buffer.Load<OceanSlotInfo>(kWaterHeaderBytes + slot * kOceanSlotBytes);
}

// ---- 泡ディテール用 value noise(ワールド XZ 固定。テクスチャ資産なしで泡の縁を千切る)----
float OceanHash2(float2 cell)
{
    const uint2 u = uint2(int2(cell) + int2(0x4000, 0x4000));
    return float(PcgHash(u.x ^ PcgHash(u.y + 0x9E3779B9u))) * 2.3283064e-10;
}

float OceanValueNoise(float2 p)
{
    const float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    const float a = OceanHash2(i);
    const float b = OceanHash2(i + float2(1.0, 0.0));
    const float c = OceanHash2(i + float2(0.0, 1.0));
    const float d = OceanHash2(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

// 傾き分散表の線形補間引き(mip は小数。表の外は最終値)。返り値 = (along, across)。
// 表は **params バッファから必要な 4 語だけ直接 Load** する(C++ WaterShadingHeaderGpu の static_assert と同じオフセット)。
// ヘッダ構造体(544B)の配列メンバを動的 index で引くと、呼び出しごとに float4×10 ×2 の配列が画素ごとに実体化され、
// 水面 1 画素の大半を占めていた(2026-09-16 実測: 1080p 全面水面で Water パス 6.76ms → 1.21ms)。
static const uint kOceanHeaderSlopeAlongOffset = 224;
static const uint kOceanHeaderSlopeAcrossOffset = 384;

float2 OceanSlopeResidual(ByteAddressBuffer params, uint cascade, float mip)
{
    const float m = clamp(mip, 0.0, float(kOceanSlopeTableMips - 1));
    const uint m0 = uint(floor(m));
    const uint m1 = min(m0 + 1u, kOceanSlopeTableMips - 1);
    const float t = m - float(m0);
    const uint i0 = cascade * kOceanSlopeTableMips + m0;
    const uint i1 = cascade * kOceanSlopeTableMips + m1;
    const float2 r0 = float2(asfloat(params.Load(kOceanHeaderSlopeAlongOffset + i0 * 4)),
        asfloat(params.Load(kOceanHeaderSlopeAcrossOffset + i0 * 4)));
    const float2 r1 = float2(asfloat(params.Load(kOceanHeaderSlopeAlongOffset + i1 * 4)),
        asfloat(params.Load(kOceanHeaderSlopeAcrossOffset + i1 * 4)));
    return lerp(r0, r1, t);
}

// スクリーン微分(m)→ カスケード c で読まれる mip(SampleGrad と同じ log2(テクセル/ピクセル))。
float OceanCascadeMip(float2 ddxM, float2 ddyM, float invPatch, float texelsPerPatch)
{
    const float footprint = max(length(ddxM), length(ddyM)) * invPatch * texelsPerPatch;
    return log2(max(footprint, 1e-4));
}

/**
* 未変位ワールド XZ で 4 カスケードの derivs/displacement を SampleGrad 合成し、法線と foam を返す。
* ddxM/ddyM = 未変位ワールド XZ のスクリーン微分(m 単位)。texelsPerPatch = N(シミュレーション解像度)。
*/
public WaterSurfaceSample SampleOceanSurface(WaterShadingHeader header, uint paramsSrv, float2 undisplaced, float2 ddxM, float2 ddyM,
    float texelsPerPatch)
{
    Texture2D<float4> derivs0 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.derivsSrv0);
    Texture2D<float4> derivs1 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.derivsSrv1);
    Texture2D<float4> derivs2 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.derivsSrv2);
    Texture2D<float4> derivs3 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.derivsSrv3);
    Texture2D<float4> disp0 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.displacementSrv0);
    Texture2D<float4> disp1 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.displacementSrv1);
    Texture2D<float4> disp2 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.displacementSrv2);
    Texture2D<float4> disp3 = nonuniform((DescriptorHandle<Texture2D<float4>>)header.displacementSrv3);

    const float2 uv0 = undisplaced * header.invPatch0;
    const float2 uv1 = undisplaced * header.invPatch1;
    const float2 uv2 = undisplaced * header.invPatch2;
    const float2 uv3 = undisplaced * header.invPatch3;
    const uint surfaceProfile = header.debugView >> 16;
    const float4 dv0 = derivs0.SampleGrad(gLinearWrap, uv0, ddxM * header.invPatch0, ddyM * header.invPatch0);
    const float4 dp0 = disp0.SampleGrad(gLinearWrap, uv0, ddxM * header.invPatch0, ddyM * header.invPatch0);
    float4 dv1 = 0.0;
    float4 dv2 = 0.0;
    float4 dv3 = 0.0;
    float4 dp1 = 0.0;
    float4 dp2 = 0.0;
    float4 dp3 = 0.0;
    if ((surfaceProfile & kOceanSurfaceProfileCascade0Only) == 0)
    {
        dv1 = derivs1.SampleGrad(gLinearWrap, uv1, ddxM * header.invPatch1, ddyM * header.invPatch1);
        dv2 = derivs2.SampleGrad(gLinearWrap, uv2, ddxM * header.invPatch2, ddyM * header.invPatch2);
        dv3 = derivs3.SampleGrad(gLinearWrap, uv3, ddxM * header.invPatch3, ddyM * header.invPatch3);
        dp1 = disp1.SampleGrad(gLinearWrap, uv1, ddxM * header.invPatch1, ddyM * header.invPatch1);
        dp2 = disp2.SampleGrad(gLinearWrap, uv2, ddxM * header.invPatch2, ddyM * header.invPatch2);
        dp3 = disp3.SampleGrad(gLinearWrap, uv3, ddxM * header.invPatch3, ddyM * header.invPatch3);
    }

    // 解析法線(dv = (hx, hz, dxx, dzz)、dp.w = dxz。合成場の接ベクトル外積)。
    const float4 dv = dv0 + dv1 + dv2 + dv3;
    const float dxz = dp0.w + dp1.w + dp2.w + dp3.w;
    const float3 tx = float3(1.0 + dv.z, dv.x, dxz);
    const float3 tz = float3(dxz, dv.y, 1.0 + dv.w);

    WaterSurfaceSample s;
    s.normalWS = normalize(cross(tz, tx));

    // ---- 未解像傾き分散(遠景で mip 平均が法線を平坦化したぶん = マイクロファセット roughness へ)----
    s.slopeVarianceAniso = 0.0;
    if ((surfaceProfile & kOceanSurfaceProfileNoSlopeResidual) == 0)
    {
        ByteAddressBuffer params = nonuniform((DescriptorHandle<ByteAddressBuffer>)paramsSrv);
        s.slopeVarianceAniso = OceanSlopeResidual(params, 0, OceanCascadeMip(ddxM, ddyM, header.invPatch0, texelsPerPatch))
            + OceanSlopeResidual(params, 1, OceanCascadeMip(ddxM, ddyM, header.invPatch1, texelsPerPatch))
            + OceanSlopeResidual(params, 2, OceanCascadeMip(ddxM, ddyM, header.invPatch2, texelsPerPatch))
            + OceanSlopeResidual(params, 3, OceanCascadeMip(ddxM, ddyM, header.invPatch3, header.simResolution3));
    }
    s.slopeVariance = s.slopeVarianceAniso.x + s.slopeVarianceAniso.y;

    // ---- foam: ワールド固定クリップマップ(移流付き蓄積)。窓外/履歴なしは合成 Jacobian の瞬時値 ----
    s.displacementSum = dp0.xyz + dp1.xyz + dp2.xyz + dp3.xyz;
    if ((surfaceProfile & kOceanSurfaceProfileNoFoam) != 0)
    {
        s.rawFoam = 0.0;
        s.bubble = 0.0;
        s.coverage = 0.0;
        s.submerged = 0.0;
        return s;
    }
    const float jacobian = (1.0 + dv.z) * (1.0 + dv.w) - dxz * dxz;
    const float height = dp0.y + dp1.y + dp2.y; // 波頭判定は風波のみ(sim と同じ。うねりは砕けない)
    // 発生式は蓄積 CS(OceanFoam.slang)と共有 = 生成側を絞れば瞬時値も同じだけ絞れる。
    float instant = OceanFoamSource(jacobian, height, header.foamThreshold, header.foamSoftness,
        header.foamSharpen, header.foamCrestBias, header.foamInvHeightBound);
    // 蓄積の平衡値(gain 1.2/s ÷ 減衰 0.6·ln2 ≈ ×2.9)に合わせて瞬時値をスケール(窓の内外で明るさが揃う)。
    instant = saturate(instant * 2.9);

    float cov = instant;
    if (header.foamValid != 0)
    {
        Texture2D<float> foamTex = nonuniform((DescriptorHandle<Texture2D<float>>)header.foamSrv);
        const float2 rel = undisplaced - float2(header.foamOriginX, header.foamOriginZ);
        const float texel = header.foamCoverage / kOceanFoamResolution;
        // 窓の縁 25% で蓄積 → 瞬時値へフェード(トロイダル境界の反対側テクセルを bilinear で混ぜない +
        // 質感が変わるリングを 1 段の帯に薄める)。窓内では瞬時値も max で残す = 遷移で消えるのは
        // 「蓄積の持続成分」だけになり、境界が線として見えない。
        const float border = max(header.foamCoverage * 0.25, 2.0 * texel);
        const float2 inside = saturate(min(rel, header.foamCoverage - rel) / border);
        const float windowWeight = inside.x * inside.y;
        if (windowWeight > 0.0)
        {
            const float accumulated = foamTex.SampleGrad(gLinearWrap, undisplaced * header.foamInvCoverage,
                ddxM * header.foamInvCoverage, ddyM * header.foamInvCoverage);
            cov = lerp(instant, max(accumulated, instant), windowWeight);
        }
    }
    s.rawFoam = cov;
    // 微細カスケードの圧縮パターン(水と一緒に動く泡のディテール)。
    s.bubble = saturate(0.5 - 2.0 * (dv2.z + dv2.w));

    // ---- 白波の見え方(2026-09-06): 「密な芯」+「風向に伸びる筋状のレース」の 2 層に分解する ----
    // 蓄積値 cov は「泡の密度/年齢」: 砕けた直後 ≈ 1(密な芯)→ 減衰して薄くなる。実海面では密な泡は数秒で
    // 消え、その後は細い筋(レース)が風下に流れて長く残る。cov をしきい値で「溶かす」= レースノイズの低い
    // セルだけが低い cov でも残る → 塊が縁から千切れて筋になり、最後は点々になって消える。
    // レースノイズは風向枝で 3 倍に引き伸ばす(泡の筋は風下に伸びる。Langmuir 循環の縞と同じ向き)。
    const float footprint = max(length(ddxM), length(ddyM));
    const float2 wind = float2(header.windDirX, header.windDirZ);
    const float2 windFrame = float2(dot(undisplaced, wind), undisplaced.x * wind.y - undisplaced.y * wind.x); // (along, across)
    const float2 streak = windFrame * float2(0.33, 1.0);
    // 3 オクターブ(0.7m / 0.22m / 0.08m)。細い筋 = 尾根型 1−|2n−1|(しきい値で線になる)。オクターブごとに
    // 足跡がテクセル周期の半分を超えたら平均値 0.5 へフェード(手続きノイズは mip を持たない)。
    float lace = 0.5;
    if ((surfaceProfile & kOceanSurfaceProfileNoLace) == 0)
    {
        const float f0 = saturate(1.0 - footprint * 2.0 * 1.4);
        const float f1 = saturate(1.0 - footprint * 2.0 * 4.5);
        const float f2 = saturate(1.0 - footprint * 2.0 * 13.0);
        const float n0 = 1.0 - abs(2.0 * OceanValueNoise(streak * 1.4) - 1.0);
        const float n1 = 1.0 - abs(2.0 * OceanValueNoise(streak * 4.5 + 11.7) - 1.0);
        const float n2 = OceanValueNoise(streak * 13.0 + 37.1);
        lace = lerp(0.5, n0, f0) * 0.45 + lerp(0.5, n1, f1) * 0.35 + lerp(0.5, n2, f2) * 0.2;
    }
    const float covS = saturate(cov);
    const float dense = smoothstep(0.85, 1.0, covS);                       // 砕けた直後の芯(蓄積が飽和した所だけ)
    const float laceThreshold = lerp(0.08, 0.95, pow(lace, 1.3));          // ノイズの低いセルほど低 cov でも残る
    const float filaments = smoothstep(laceThreshold - 0.05, laceThreshold + 0.05, covS) * (0.45 + 0.55 * s.bubble);
    s.coverage = max(dense, filaments * 0.9);
    // 水面直下の気泡層: 泡跡・レースの周囲で水を白く濁らせる(白泡が消えた後もぼんやり残る)。
    s.submerged = saturate(covS * 2.0) * (1.0 - s.coverage) * (0.3 + 0.7 * lace);
    return s;
}
