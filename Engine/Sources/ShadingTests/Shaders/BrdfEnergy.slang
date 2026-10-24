// BRDF のエネルギー検証(ホワイトファーネス)用コンピュート。
//
// 目的は「出荷している BRDF そのもの」を数値で積分すること。したがって式を書き写さず、
// ZnShaders.Shading.Brdf / ZnShaders.Core.Sampling を import して実体を呼ぶ。
// ここに書いてよいのは積分の足場(求積点・重み・リダクション)だけ。
//
// 1 スレッドグループ = 1 セル(roughness × NoV)。結果は RWByteAddressBuffer へ float で 1 セル 1 個。
// 求積は乱数を使わない層化格子なので、同じ入力なら常にビット一致の結果が出る(テスト向き)。

import ZnShaders.Core.Math;      // PI / TWO_PI
import ZnShaders.Core.Sampling;  // SampleGgxNdfHalfVector(GGX NDF 重点サンプリングの正典)
import ZnShaders.Shading.Brdf;   // 被検証対象: SpecularD / SpecularV / Diffuse / ComputeIblEnergySplit
import ZnShaders.Shading.EnvBrdf; // IntegrateEnvBrdf(出荷 LUT と同一の積分)

// モード。C++ 側 BrdfEnergyMode と一致させること。
static const uint kModeNdfNormalization = 0; // ∫ D(h)·cosθh dωh。正しく正規化された NDF なら 1。
static const uint kModeSpecularEnergy   = 1; // ∫ D·V·NoL dωl(F = 1)。単散乱のみなら 1 未満。
static const uint kModeDiffuseEnergy    = 2; // ∫ Fd·NoL dωl。ランバートなら 1(求積の自己検査)。
// 多重散乱補償を掛けた鏡面エネルギー。F = Schlick(f0) を含む本来の積分に
// SpecularEnergyCompensation を乗じる。f0 = 1 なら 1.0 へ戻るのが補償の定義そのもの。
static const uint kModeCompensatedEnergy = 3;
// IBL のエネルギー分割(Fdez-Agüera)のホワイトファーネス。放射輝度 = 放射照度 = 1、アルベド = 1 の
// 環境に置いた面の反射エネルギー FssEss + FmsEms + kD。分割が閉じていれば 1 を超えない。
// LUT は出荷の IntegrateEnvBrdf をその場で積むので、LUT 生成と分割の両方をまとめて検証できる。
static const uint kModeIblEnergySplit = 4;
// 同分割の拡散側だけを取り出したもの(kD)。鏡面が持ち去った残りが拡散へ渡る割合。
// grazing で Fresnel が 1 へ近づけば 0 に落ちるのが正しい挙動で、従来はここが 1 のままだった。
static const uint kModeIblDiffuseWeight = 5;
// 浅い視線では NDF 求積の分散が増えるため VNDF を使い、出荷 D も省略せず評価する。
static const uint kModeGrazingEnergy = 6;
static const uint kModeBoundary = 7;

cbuffer Push : register(b0)
{
    uint uavIndex;      // 出力 RWByteAddressBuffer(float × cellCountX × cellCountY)
    uint mode;          // kMode*
    uint thetaSteps;    // 求積格子の第 1 次元(仰角 / cosθ)
    uint phiSteps;      // 求積格子の第 2 次元(方位角)
    uint cellCountX;    // roughness の段数
    uint cellCountY;    // NoV の段数
    float roughnessMin;
    float roughnessMax;
    float novMin;
    float novMax;
    float f0;           // kModeCompensatedEnergy のみ使用(Schlick の垂直入射反射率)
};

static const uint kGroupSize = 256;
groupshared float gPartial[kGroupSize];
groupshared float gPartial2[kGroupSize]; // mode 3: Fresnel 込みのエネルギー

// 参照 GGX(Trowbridge-Reitz)。**被検証対象ではなく求積の重み**として使う解析形。
// mode 0 はこの pdf で重点サンプリングし、出荷 D との比を積分する。
// 出荷 D が正しく正規化されていれば全サンプルで比が 1 になり、総和も厳密に 1 になる。
float ReferenceGgxD(float alpha, float NoH)
{
    const float a2 = alpha * alpha;
    const float d = NoH * NoH * (a2 - 1.0) + 1.0;
    return a2 / max(PI * d * d, 1.0e-30);
}

// 参照 GGX の逆 CDF(D·cosθ に比例する分布)。u ∈ [0,1) → cosθh。
float ReferenceGgxInverseCdf(float alpha, float u)
{
    const float a2 = alpha * alpha;
    return sqrt(saturate((1.0 - u) / max(1.0 + (a2 - 1.0) * u, 1.0e-30)));
}

// 1 求積点の寄与。sampleIndex は [0, thetaSteps*phiSteps) の線形添字。
float EvaluateSample(uint sampleIndex, float roughness, float alpha, float NoV)
{
    const uint i = sampleIndex / phiSteps; // 仰角側
    const uint j = sampleIndex % phiSteps; // 方位角側
    const float u1 = (float(i) + 0.5) / float(thetaSteps);
    const float u2 = (float(j) + 0.5) / float(phiSteps);
    const float invSampleCount = 1.0 / (float(thetaSteps) * float(phiSteps));

    if (mode == kModeGrazingEnergy)
    {
        const float3 v = float3(sqrt(saturate(1.0 - NoV * NoV)), 0.0, NoV);
        const float3 h = SampleGgxVndf(v, alpha, float2(u1, u2));
        const float VoH = dot(v, h);
        const float3 l = 2.0 * VoH * h - v;
        if (VoH <= 0.0 || l.z <= 0.0) return 0.0;
        // VNDF の反射方向 pdf = D_ref(H) * G1(V) / (4 NoV)。
        // 小さい alpha での桁落ちを避ける形で参照 D を計算する。
        const float d = (1.0 - h.z * h.z) + (alpha * h.z) * (alpha * h.z);
        const float referenceD = alpha * alpha / (PI * d * d);
        const float pdf = referenceD * SmithG1(alpha, NoV) / (4.0 * NoV);
        return invSampleCount * SpecularD(alpha, h.z) * SpecularV(alpha, NoV, l.z) * l.z / pdf;
    }

    if (mode == kModeNdfNormalization)
    {
        // 重点サンプリング: pdf(ωh) = D_ref(NoH)·NoH。方位角は D が等方なので寄与に効かない。
        const float NoH = ReferenceGgxInverseCdf(alpha, u1);
        const float pdf = ReferenceGgxD(alpha, NoH) * NoH;
        return invSampleCount * SpecularD(alpha, NoH) * NoH / max(pdf, 1.0e-30);
    }

    if (mode == kModeSpecularEnergy)
    {
        // ハーフベクトルを NDF 重点サンプリングし、l = reflect(-v, h) へ写す。
        // dωl = 4·VoH·dωh、pdf(ωh) = D·NoH なので推定量は 4·V·NoL·VoH / NoH(D は約分される)。
        // D の正規化は mode 0 が別に見ているので、ここは可視項 V の損失だけを測ることになる。
        const float3 v = float3(sqrt(saturate(1.0 - NoV * NoV)), 0.0, NoV);
        const float3 h = SampleGgxNdfHalfVector(float2(u2, u1), roughness);
        const float VoH = dot(v, h);
        if (VoH <= 0.0)
        {
            return 0.0;
        }
        const float3 l = 2.0 * VoH * h - v;
        const float NoL = l.z;
        if (NoL <= 0.0)
        {
            return 0.0;
        }
        const float NoH = max(h.z, 1.0e-6);
        return invSampleCount * 4.0 * SpecularV(alpha, NoV, NoL) * NoL * VoH / NoH;
    }

    // kModeDiffuseEnergy: 半球一様の求積。dω = sinθ·dθ·dφ。
    const float dTheta = (PI * 0.5) / float(thetaSteps);
    const float dPhi = TWO_PI / float(phiSteps);
    const float theta = (float(i) + 0.5) * dTheta;
    const float cosTheta = cos(theta);
    const float sinTheta = sin(theta);
    return Diffuse() * cosTheta * sinTheta * dTheta * dPhi;
}

// mode 3 用: 同じ NDF 重点サンプリングで「F = 1 の方向アルベド E」と
// 「Schlick の F を掛けた実際のエネルギー E_F」を同時に積む。
// x = E、y = E_F。補償乗数は E から作るので 1 回の走査で両方要る。
float2 EvaluateSampleWithFresnel(uint sampleIndex, float roughness, float alpha, float NoV)
{
    const uint i = sampleIndex / phiSteps;
    const uint j = sampleIndex % phiSteps;
    const float u1 = (float(i) + 0.5) / float(thetaSteps);
    const float u2 = (float(j) + 0.5) / float(phiSteps);
    const float invSampleCount = 1.0 / (float(thetaSteps) * float(phiSteps));

    const float3 v = float3(sqrt(saturate(1.0 - NoV * NoV)), 0.0, NoV);
    const float3 h = SampleGgxNdfHalfVector(float2(u2, u1), roughness);
    const float VoH = dot(v, h);
    if (VoH <= 0.0)
    {
        return float2(0.0, 0.0);
    }
    const float3 l = 2.0 * VoH * h - v;
    const float NoL = l.z;
    if (NoL <= 0.0)
    {
        return float2(0.0, 0.0);
    }
    const float NoH = max(h.z, 1.0e-6);
    const float common = invSampleCount * 4.0 * SpecularV(alpha, NoV, NoL) * NoL * VoH / NoH;
    const float fresnel = SpecularF(float3(f0, f0, f0), VoH).x;
    return float2(common, common * fresnel);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void CsBrdfEnergy(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    const uint cellX = groupId.x;
    const uint cellY = groupId.y;
    const float roughness = lerp(roughnessMin, roughnessMax, (float(cellX) + 0.5) / float(cellCountX));
    const float alpha = roughness * roughness; // 出荷側(DeferredLighting.slang)と同じ規約
    const float NoV = lerp(novMin, novMax, (float(cellY) + 0.5) / float(cellCountY));

    if (mode == kModeBoundary)
    {
        if (threadIndex == 0)
        {
            const float d = SpecularD(alpha, 1.0);
            const float visibility = SpecularV(alpha, NoV, NoV);
            const float result = cellX == 0 ? d : (cellX == 1 ? visibility : d * visibility * NoV);
            RWByteAddressBuffer output = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
            output.Store(4 * (cellY * cellCountX + cellX), asuint(result));
        }
        return;
    }

    if (mode == kModeIblEnergySplit || mode == kModeIblDiffuseWeight)
    {
        // 求積不要(分割は閉形式)。1 スレッドだけが評価して書き出す。
        if (threadIndex == 0)
        {
            const float2 envBrdf = IntegrateEnvBrdf(NoV, roughness, thetaSteps);
            const IblEnergySplit split = ComputeIblEnergySplit(float3(f0, f0, f0), roughness, NoV, envBrdf);
            // 白いアルベドの拡散 = kD そのもの。合計が入射エネルギー 1 を超えなければ分割は閉じている。
            const float total = mode == kModeIblDiffuseWeight
                ? split.diffuseWeight.x
                : split.singleScatterSpecular.x + split.multiScatterSpecular.x + split.diffuseWeight.x;
            DescriptorHandle<RWByteAddressBuffer> splitHandle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
            RWByteAddressBuffer splitOutput = splitHandle;
            splitOutput.Store(4 * (cellY * cellCountX + cellX), asuint(total));
        }
        return;
    }

    const uint sampleCount = thetaSteps * phiSteps;
    float sum = 0.0;
    float sum2 = 0.0;
    for (uint s = threadIndex; s < sampleCount; s += kGroupSize)
    {
        if (mode == kModeCompensatedEnergy)
        {
            const float2 pair = EvaluateSampleWithFresnel(s, roughness, alpha, NoV);
            sum += pair.x;
            sum2 += pair.y;
        }
        else
        {
            sum += EvaluateSample(s, roughness, alpha, NoV);
        }
    }

    gPartial[threadIndex] = sum;
    gPartial2[threadIndex] = sum2;
    GroupMemoryBarrierWithGroupSync();
    for (uint stride = kGroupSize / 2; stride > 0; stride >>= 1)
    {
        if (threadIndex < stride)
        {
            gPartial[threadIndex] += gPartial[threadIndex + stride];
            gPartial2[threadIndex] += gPartial2[threadIndex + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadIndex == 0)
    {
        float result = gPartial[0];
        if (mode == kModeCompensatedEnergy)
        {
            // 被検証対象はここ: 出荷している補償乗数をそのまま掛ける。
            const float3 compensation = SpecularEnergyCompensation(float3(f0, f0, f0), gPartial[0]);
            result = gPartial2[0] * compensation.x;
        }
        DescriptorHandle<RWByteAddressBuffer> handle = (DescriptorHandle<RWByteAddressBuffer>)uavIndex;
        RWByteAddressBuffer output = handle;
        output.Store(4 * (cellY * cellCountX + cellX), asuint(result));
    }
}
