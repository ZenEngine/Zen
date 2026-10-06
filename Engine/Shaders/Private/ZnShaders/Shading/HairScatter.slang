// 髪の多重散乱と自己遮蔽(Docs/Design/StrandHair.md §5.2 / §6.2 / §6.4)。
// - HairDensityOpticalDepth: 密度ボリューム(Passes/HairDensity.slang)を受光点から向きへ辿った光学的厚み(手前の毛の本数)。
// - HairDualScattering: Zinke らの Dual Scattering(2008)の簡略形。手前の毛の本数 n から
//     直接光の割合 exp(−n)、前方散乱の透過 T_f = d_f × ā_f^n、広がり σ_f² = n β²、後方散乱 ā_b を作り、
//     F = 直接 × (f_s + d_b f_back) + max(T_f − 直接, 0) × d_f × (f_s(広げた) + π d_b f_back(広げた))。
//   ā_f / ā_b は BSDF の TT / R+TRT の平均を閉形式で近似する(表は持たない。既知の近似)。
module "ZnShaders.Shading.HairScatter";
import ZnShaders.Core.Math;
import ZnShaders.Shading.Hair;

public static const float kHairScatterForwardDensity = 0.7;  // d_f
public static const float kHairScatterBackwardDensity = 0.7; // d_b

/** 密度ボリュームの置き方(ローカルの境界箱と、ワールド → ローカル)。 */
public struct HairDensityVolume
{
    public float4x4 worldToLocal;
    public float3 boundsMin;
    public float3 boundsMax;
    public uint volumeSrv;      // Texture3D<float>(減衰係数 1/m)。無効 = ボリューム無し
};

/**
* 受光点 worldPos から向き dirWs(単位。光へ向かう)へ密度を辿った光学的厚み(= 期待される毛の横断本数)。
* 境界箱の外に出たら止める。ボリュームが無ければ 0。歩幅は升の一辺(薄い層を踏んだ歩が過大にならない)、歩数は maxSteps まで
* (足りなければ歩幅を伸ばす = 遠くほど粗い)。
*/
public float HairDensityOpticalDepth(HairDensityVolume volume, SamplerState linearClamp, float3 worldPos, float3 dirWs, uint maxSteps)
{
    if (volume.volumeSrv == 0xFFFFFFFFu)
    {
        return 0.0;
    }
    const float3 local = mul(volume.worldToLocal, float4(worldPos, 1.0)).xyz;
    const float3 dir = mul(volume.worldToLocal, float4(dirWs, 0.0)).xyz; // 拡大率込み(距離はローカルで測る)
    const float dirLength = max(length(dir), 1e-6);
    const float3 unit = dir / dirLength;
    // 境界箱との交差(入っていなければ 0)。
    const float3 invDir = 1.0 / (abs(unit) > 1e-6 ? unit : (unit >= 0.0 ? 1e-6 : -1e-6));
    const float3 t0 = (volume.boundsMin - local) * invDir;
    const float3 t1 = (volume.boundsMax - local) * invDir;
    const float tExit = min(min(max(t0.x, t1.x), max(t0.y, t1.y)), max(t0.z, t1.z));
    if (tExit <= 0.0)
    {
        return 0.0;
    }
    Texture3D<float> tex = (DescriptorHandle<Texture3D<float>>)volume.volumeSrv;
    const float3 extent = max(volume.boundsMax - volume.boundsMin, 1e-6);
    uint width, height, depth;
    tex.GetDimensions(width, height, depth);
    const float voxel = min(min(extent.x / float(width), extent.y / float(height)), extent.z / float(depth));
    const uint steps = clamp(uint(ceil(tExit / voxel)), 1u, max(maxSteps, 1u));
    const float stepLength = tExit / float(steps);
    float sum = 0.0;
    for (uint i = 0; i < steps; ++i)
    {
        const float3 p = local + unit * (stepLength * (float(i) + 0.5));
        const float3 uvw = (p - volume.boundsMin) / extent;
        sum += tex.SampleLevel(linearClamp, uvw, 0.0);
    }
    // 密度はローカルの単位長さあたり: ワールドの距離 = ローカルの距離 / 拡大率。
    return sum * stepLength / dirLength;
}

/** 多重散乱の入力(毛 1 本の平均の前方・後方散乱。BSDF の吸収から閉形式で近似)。 */
public struct HairScatterTerms
{
    public float3 forwardAlbedo;  // ā_f: TT を 1 回通ったときの平均の透過(色)
    public float3 backwardAlbedo; // ā_b: R + TRT の平均の反射(色)
    public float forwardWidth;    // β_f: 前方散乱の縦方向の広がり(sin の空間)
};

public HairScatterTerms MakeHairScatterTerms(HairBsdfParams params, float cosThetaD)
{
    HairScatterTerms t;
    const float c = max(cosThetaD, 0.3);
    // TT: 吸収 color^(0.45 / cosθd)(h の平均)× (1 − F)²(F ≈ 0.05)。
    t.forwardAlbedo = pow(max(params.baseColor, 1e-4), 0.45 / c) * 0.9;
    // R(無彩色・小)+ TRT(2 回通った色 × 反射率 F × (1 − F)²)。
    t.backwardAlbedo = float3(0.04, 0.04, 0.04) * params.specularScale + pow(max(params.baseColor, 1e-4), 0.8 / c) * 0.12;
    const float r = clamp(params.roughness, 0.08, 1.0);
    t.forwardWidth = r * r;
    return t;
}

/**
* 多重散乱込みの BSDF(放射輝度 / 放射照度)。n = 手前の毛の本数(光学的厚み)、scatter = 強さ(0 = 単一散乱だけ = 従来の式)。
* T = 接線、L = 光、V = 視線。
*/
public float3 HairDualScattering(HairBsdfParams params, float3 T, float3 L, float3 V, float n, float scatter)
{
    const float3 single = EvaluateHairBsdf(params, T, L, V);
    if (scatter <= 0.0)
    {
        return single;
    }
    const float sinThetaL = clamp(dot(T, L), -1.0, 1.0);
    const float sinThetaV = clamp(dot(T, V), -1.0, 1.0);
    const float cosThetaD = cos(0.5 * abs(asin(sinThetaV) - asin(sinThetaL)));
    const HairScatterTerms terms = MakeHairScatterTerms(params, cosThetaD);

    const float direct = exp(-n);                                                  // 散乱せずに届く割合
    const float3 forward = kHairScatterForwardDensity * pow(terms.forwardAlbedo, n); // T_f
    const float3 scattered = max(forward - direct, 0.0);

    // 後方散乱 f_back = 2 ā_b g(θh; σ_b) / (π cos²θd): 縦方向の正規分布(幅 σ_b)。θh = (θL + θV) / 2。
    const float sinSum = sinThetaL + sinThetaV;
    const float cos2 = max(cosThetaD * cosThetaD, 1e-3);
    const float sigmaB = terms.forwardWidth;
    const float gBack = exp(-0.5 * sinSum * sinSum / (sigmaB * sigmaB)) / (sqrt(TWO_PI) * sigmaB);
    const float3 fBack = 2.0 * terms.backwardAlbedo * gBack / (PI * cos2);

    // 前方散乱で広がった単一散乱: 粗さを σ_f² = n β² ぶん広げて評価する。
    HairBsdfParams wide = params;
    const float widthSq = terms.forwardWidth * terms.forwardWidth * (1.0 + n);
    wide.roughness = sqrt(sqrt(widthSq));
    const float3 singleWide = EvaluateHairBsdf(wide, T, L, V);
    const float sigmaFB = terms.forwardWidth * sqrt(1.0 + n);
    const float gBackWide = exp(-0.5 * sinSum * sinSum / (sigmaFB * sigmaFB)) / (sqrt(TWO_PI) * sigmaFB);
    const float3 fBackWide = 2.0 * terms.backwardAlbedo * gBackWide / (PI * cos2);

    const float3 directTerm = direct * (single + kHairScatterBackwardDensity * fBack * scatter);
    const float3 scatterTerm = scattered * kHairScatterForwardDensity * (singleWide + PI * kHairScatterBackwardDensity * fBackWide) * scatter;
    // scatter = 0 で single(自己遮蔽も掛けない)、1 で Dual Scattering。間は補間。
    return lerp(single, directTerm + scatterTerm, scatter);
}
