// カラーグレーディング・ビネット(Docs/Design/ColorGrading.md)。トーンマップのパスが露出の後・トーンマップの前に掛ける。
// 定数は CPU が Params から作る(ZnRenderer/PostProcess/ColorGradeMath.h の MakeGpuConstants。ColorGradeGpuConstants と同じ並び)。
// 式の正本は CPU 側(ApplyColorGradeReference)で、テストが GPU と比べる。
module "ZnShaders.PostProcess.ColorGrade";

/** グレードの定数(192B)。in = Rec.709 リニア → ホワイトバランス済み AP1 リニア、out = AP1 リニア → Rec.709 リニア。 */
public struct ColorGradeConstants
{
    public float4 inRow0;
    public float4 inRow1;
    public float4 inRow2;
    public float4 outRow0;
    public float4 outRow1;
    public float4 outRow2;
    public float4 lift;          // チャンネルごとの実効値(rgb)
    public float4 gammaExponent; // 2^(−gamma)
    public float4 gain;
    public float4 offset;
    public float contrast;
    public float pivot;
    public float saturation;
    public uint enabled;         // 0 = グレードしない
    public float hueCos;
    public float hueSin;
    public float pad0;
    public float pad1;
};

/** ビネットと色収差の定数(32B)。 */
public struct LensConstants
{
    public float vignetteIntensity; // 0 = 掛けない
    public float vignetteSize;
    public float vignetteFeather;
    public float vignetteRoundness;
    public float chromaticIntensity; // 0 = 掛けない(画面の幅に対する隅でのずれ)
    public float chromaticStart;
    public float aspect;             // 出力の幅 / 高さ
    public float pad0;
};

static const float3 kAp1Luma = float3(0.2722287168, 0.6740817658, 0.0536895174);

float AcesCctEncode(float linear)
{
    return linear <= 0.0078125 ? 10.5402377416545 * linear + 0.0729055341958355 : (log2(linear) + 9.72) / 17.52;
}

float AcesCctDecode(float cct)
{
    return cct <= 0.155251141552511 ? (cct - 0.0729055341958355) / 10.5402377416545 : exp2(min(cct, 1.468) * 17.52 - 9.72);
}

/** ACEScct の値へ Primaries(Offset → Lift → Gain → Gamma → コントラスト → 彩度・色相)。ColorGradeMath.cpp の GradeAcesCct と同じ。 */
float3 GradeAcesCct(ColorGradeConstants c, float3 x)
{
    x += c.offset.rgb;
    x = x + c.lift.rgb * (1.0 - x);
    x = x * c.gain.rgb;
    x = sign(x) * pow(abs(x), c.gammaExponent.rgb);
    x = (x - c.pivot) * c.contrast + c.pivot;
    const float luma = dot(x, kAp1Luma);
    const float3 chroma = x - luma;
    const float k = 0.57735026919;
    const float axisDot = (chroma.x + chroma.y + chroma.z) * k;
    const float3 axisCross = k * float3(chroma.z - chroma.y, chroma.x - chroma.z, chroma.y - chroma.x);
    const float3 rotated = chroma * c.hueCos + axisCross * c.hueSin + k * axisDot * (1.0 - c.hueCos);
    return luma + rotated * c.saturation;
}

/** グレード(Rec.709 リニア → Rec.709 リニア)。enabled = 0 なら入力のまま。 */
public float3 ApplyColorGrade(ColorGradeConstants c, float3 rec709)
{
    if (c.enabled == 0)
    {
        return rec709;
    }
    const float3 ap1 = float3(dot(c.inRow0.xyz, rec709), dot(c.inRow1.xyz, rec709), dot(c.inRow2.xyz, rec709));
    const float3 cct = float3(AcesCctEncode(ap1.x), AcesCctEncode(ap1.y), AcesCctEncode(ap1.z));
    const float3 graded = GradeAcesCct(c, cct);
    const float3 linearAp1 = float3(AcesCctDecode(graded.x), AcesCctDecode(graded.y), AcesCctDecode(graded.z));
    return float3(dot(c.outRow0.xyz, linearAp1), dot(c.outRow1.xyz, linearAp1), dot(c.outRow2.xyz, linearAp1));
}

/** 画面中心からの位置(-1〜1)を、短い辺の半分 = 1 の単位へ。roundness 1 = 真円 / 0 = 画面の縦横比の楕円。 */
float2 VignetteSpace(LensConstants lens, float2 uv)
{
    const float2 p = (uv - 0.5) * 2.0;
    const float2 circle = float2(max(lens.aspect, 1.0), max(1.0 / lens.aspect, 1.0));
    return p * lerp(float2(1.0, 1.0), circle, lens.vignetteRoundness);
}

/** ビネットの係数(1 = そのまま)。 */
public float VignetteFactor(LensConstants lens, float2 uv)
{
    if (lens.vignetteIntensity <= 0.0)
    {
        return 1.0;
    }
    const float d = length(VignetteSpace(lens, uv));
    return 1.0 - lens.vignetteIntensity * smoothstep(lens.vignetteSize, lens.vignetteSize + lens.vignetteFeather, d);
}

/**
* 色収差のずらし(uv の単位)。R は uv − shift、B は uv + shift から読む(R が外へ・B が内へずれて見える)。
* 大きさ = intensity × 画面の幅 × smoothstep(start, 1, r)(r = 中心 0・隅 1)。
*/
public float2 ChromaticShift(LensConstants lens, float2 uv)
{
    const float2 fromCenter = uv - 0.5;
    const float r = length(fromCenter) / 0.70710678;
    if (lens.chromaticIntensity <= 0.0 || r <= 1.0e-5)
    {
        return float2(0.0, 0.0);
    }
    const float amount = lens.chromaticIntensity * smoothstep(lens.chromaticStart, 1.0, r);
    // 向きは画素の空間で正規化する(uv のまま正規化すると、縦横比が 1 でない画面の斜めで中心からの向きとずれる)。
    // 画素の向き = normalize(fromCenter × (幅, 高さ)) ∝ normalize(fromCenter × (aspect, 1))。
    // 大きさは幅に対する割合 → uv へ戻す(u は 1 / 幅、v は 1 / 高さ = 幅 / 高さ倍)。
    const float2 pixelDirection = normalize(fromCenter * float2(lens.aspect, 1.0));
    return pixelDirection * amount * float2(1.0, lens.aspect);
}
