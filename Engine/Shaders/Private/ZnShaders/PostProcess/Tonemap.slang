// トーンマップのフルスクリーンパス。HDR シーンカラー(RGBA16F)を表示用へ変換する。
//  - PsTonemap    : SDR 表示。トーンマップ + sRGB OETF + 出力のディザ → LDR(B8G8R8A8 / R10G10B10A2)= FinalColor。
//  - PsTonemapHdr : HDR 表示。トーンマップ(ピーク = 表示のピーク)→ 表示リニア(1.0 = 100 nits・Rec.709・RGBA16F)
//                   = HdrOutputColor。符号化(scRGB / PQ)は表示側(DisplayComposite.slang)。設計 = Docs/Design/HdrOutput.md。
// 演算子はポストプロセスの設定(TonemapParams。CVar r.Tonemap は開発用の強制)で選択: 1=GT(Uchimura 2017)、2=ACES 2.0(既定。AcesTonemap.slang = フル出力変換)、
// 3=UCS(UcsTonemap.slang。SDR と HDR で中間調の絶対輝度を揃える)。
// 3D LUT(r.Tonemap.Lut。Docs/Design/HdrOutput.md §13): CsTonemapLutBake が演算子 + 符号化(SDR = sRGB / HDR = 表示リニア)を size³ の LUT に焼き、
// PsTonemap / PsTonemapHdr は lut.srv が有効なら露出・グレード・ビネットの後の値を log2 のシェーパーで引いて LUT を 1 回サンプルする(演算子は評価しない)。

import ZnShaders.PostProcess.UcsTonemap; // UcsTonemapParams(定数バッファのメンバ)
import ZnShaders.PostProcess.LocalExposure; // LocalExposureApplyParams(定数バッファのメンバ)と適用の式
import ZnShaders.PostProcess.ColorGrade; // ColorGradeConstants / LensConstants(定数バッファのメンバ)と式(Docs/Design/ColorGrading.md)
import ZnShaders.PostProcess.OutputDither; // OutputDitherParams(定数バッファのメンバ)と式(Docs/Design/HdrOutput.md §12)

// 3D LUT のパラメータ。srv / uav は bindless の index(0xFFFFFFFF = 無し)。size = 一辺のテクセル数。hdrOutput = 1 なら HDR 表示(表示リニアを焼く)。
struct TonemapLutParams
{
    uint srv;
    uint uav;
    uint size;
    uint hdrOutput;
};

// Bloom の合成(Bloom.slang のピラミッドの最上段 = 半解像度)。srv = 0xFFFFFFFF なら掛けない = 追加の読みもしない。
struct TonemapBloomParams
{
    uint srv;
    float strength; // lerp(scene, bloom, strength)。しきい値なしの低強度
    uint pad0;
    uint pad1;
};

// パス定数(b2)。C++ は生成ミラー(.g.h の gTonemapConstantsCB)を充填し SetPassConstants で供給する。
struct TonemapPassConstants
{
    uint sceneColorIndex;      // HDR シーンカラー(RGBA16F)の SRV
    float exposure;            // マニュアル露出(自動露出が無効なときに使う)
    uint exposureBufferIndex;  // 自動露出状態バッファ(AutoExposure.slang)の SRV。0xFFFFFFFF = マニュアル
    uint tonemapOperator;      // 1=GT(Uchimura) 2=ACES 2.0 3=UCS(TonemapOperator の値そのまま)
    uint acesParamsIndex;      // ACES 2.0 パラメータ raw バッファ(Aces2OutputTransform が生成。HDR はそのピーク用)の SRV
    float screenFade;          // 画面フェード(0 = そのまま / 1 = 黒。暗転・暗転明け = RenderViewSettings::screenFade)
    float hdrPeak;             // HDR 表示のピーク(1.0 = 100 nits の単位)。PsTonemapHdr だけが使う
    uint pad0;
    UcsTonemapParams ucs;      // r.Tonemap 3 のパラメータ(SDR / HDR で別の値。UcsToneMapping.cpp が生成)
    LocalExposureApplyParams localExposure; // ローカル露出(gridSrv = 0xFFFFFFFF なら掛けない = 追加の読みもしない)
    ColorGradeConstants grade; // カラーグレーディング(enabled = 0 なら掛けない)
    LensConstants lens;        // ビネット・色収差(強さ 0 なら掛けない。色収差 0 ならシーンは従来どおり 1:1 で読む)
    OutputDitherParams dither; // 出力のディザ(PsTonemap だけ。levels = 0 なら掛けない)
    TonemapLutParams lut;      // 3D LUT(srv = 0xFFFFFFFF なら使わず演算子を画素ごとに評価する = 従来)
    TonemapBloomParams bloom;  // Bloom の合成(srv = 0xFFFFFFFF なら掛けない)
};

// LUT のシェーパー(入力の符号化): 露出後のシーンリニア c を log2 で [kTonemapLutMinLog2, kTonemapLutMinLog2 + kTonemapLutRangeLog2] → [0, 1] へ。
// 2^-14(ほぼ黒。8 bit の 1 段に届かない)から 2^10(= 1024。どの演算子も白に張り付く)の 24 段。LUT の格子はこの空間で等間隔 = 暗部ほど細かい。
static const float kTonemapLutMinLog2 = -14.0;
static const float kTonemapLutRangeLog2 = 24.0;

float3 TonemapLutEncode(float3 hdr)
{
    return saturate((log2(max(hdr, exp2(kTonemapLutMinLog2))) - kTonemapLutMinLog2) / kTonemapLutRangeLog2);
}

float3 TonemapLutDecode(float3 encoded)
{
    return exp2(encoded * kTonemapLutRangeLog2 + kTonemapLutMinLog2);
}
ConstantBuffer<TonemapPassConstants> gTonemapConstants : register(b2);
import ZnShaders.Scene.ZenMaterial; // gLinearClamp(静的サンプラの単一宣言。色収差でずらして読むときだけ使う)

import ZnShaders.Core.Color;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.PostProcess.AcesTonemap;
import ZnShaders.PostProcess.ExposureState; // ResolveExposure(自動露出状態バッファの共有読み)

// ACES 2.0 の色相表: raw バッファ([Aces2Params][Aces2HueEntry × 363])上の実行時実装。
struct Aces2RawHueTable : IAces2HueTable
{
    ByteAddressBuffer buffer;
    Aces2HueEntry Load(uint index)
    {
        return buffer.Load<Aces2HueEntry>(kAces2ParamsBytes + index * kAces2HueEntryBytes);
    }
};

[shader("vertex")]
FullscreenVsOut VsTonemap(uint id : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(id);
}

// GT トーンマップ(Uchimura 2017)。既定パラメータ:
//   P=1(最大表示輝度) a=1(コントラスト) m=0.22(リニア区間の開始) l=0.4(リニア区間の長さ)
//   c=1.33(黒の締まり) b=0(ペデスタル)
float3 TonemapGT(float3 x)
{
    const float P = 1.0;
    const float a = 1.0;
    const float m = 0.22;
    const float l = 0.4;
    const float c = 1.33;
    const float b = 0.0;

    const float l0 = ((P - m) * l) / a;
    const float S0 = m + l0;
    const float S1 = m + a * l0;
    const float C2 = (a * P) / (P - S1);
    const float CP = -C2 / P;

    const float3 w0 = 1.0 - smoothstep(float3(0.0), float3(m), x);
    const float3 w2 = step(float3(S0), x);
    const float3 w1 = 1.0 - w0 - w2;

    const float3 T = m * pow(max(x / m, 0.0), c) + b;              // トゥ(暗部)
    const float3 L = m + a * (x - m);                              // リニア区間
    const float3 S = P - (P - S1) * exp(CP * (x - S0));            // ショルダー(高輝度ロールオフ)

    return T * w0 + L * w1 + S * w2;
}

// GT トーンマップの最大表示輝度 P を変えられる版(HDR 用。P = ピーク / 100 nits)。他の係数は TonemapGT と同じ。
float3 TonemapGTPeak(float3 x, float P)
{
    const float a = 1.0;
    const float m = 0.22;
    const float l = 0.4;
    const float c = 1.33;
    const float b = 0.0;

    const float l0 = ((P - m) * l) / a;
    const float S0 = m + l0;
    const float S1 = m + a * l0;
    const float C2 = (a * P) / (P - S1);
    const float CP = -C2 / P;

    const float3 w0 = 1.0 - smoothstep(float3(0.0), float3(m), x);
    const float3 w2 = step(float3(S0), x);
    const float3 w1 = 1.0 - w0 - w2;

    const float3 T = m * pow(max(x / m, 0.0), c) + b;
    const float3 L = m + a * (x - m);
    const float3 S = P - (P - S1) * exp(CP * (x - S0));

    return T * w0 + L * w1 + S * w2;
}

// Bloom の合成: シーンを読んだ直後(露出・グレードの前 = リニアの HDR)に、ピラミッドの最上段を低強度で混ぜる。
// chromaticShift = 色収差のずれ(0 = 無し)。シーンと同じ点から読む(R は内側・B は外側)= 合成済みの画に色収差を掛けたのと同じ結果。
float3 ApplyBloom(float3 scene, float2 uv, float2 chromaticShift)
{
    if (gTonemapConstants.bloom.srv == 0xFFFFFFFF)
    {
        return scene;
    }
    DescriptorHandle<Texture2D<float4>> bloomHandle = (DescriptorHandle<Texture2D<float4>>)gTonemapConstants.bloom.srv;
    Texture2D<float4> bloomColor = bloomHandle;
    float3 bloom = bloomColor.SampleLevel(gLinearClamp, uv, 0.0).rgb;
    if (any(chromaticShift != 0.0))
    {
        bloom.r = bloomColor.SampleLevel(gLinearClamp, uv - chromaticShift, 0.0).r;
        bloom.b = bloomColor.SampleLevel(gLinearClamp, uv + chromaticShift, 0.0).b;
    }
    return lerp(scene, bloom, gTonemapConstants.bloom.strength);
}

// 露出を掛けたシーンリニア(Rec.709)。露出は自動露出バッファ(GPU 常駐。AutoExposure.slang の縮約 CS が書く)が
// あればそれを、無ければマニュアル値(ExposureState.slang の共有規則。DebugView の露出付き表示も同じ)。
float3 LoadExposedScene(FullscreenVsOut input)
{
    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gTonemapConstants.sceneColorIndex;
    Texture2D<float4> sceneColor = sceneHandle;
    const int2 pixel = int2(input.position.xy); // 出力と同寸 → 1:1 Load
    float exposure = ResolveExposure(gTonemapConstants.exposureBufferIndex, gTonemapConstants.exposure);
    float3 scene = sceneColor.Load(int3(pixel, 0)).rgb;
    const float2 chromaticShift = ChromaticShift(gTonemapConstants.lens, input.uv);
    if (any(chromaticShift != 0.0))
    {
        // 色収差: R は内側の点から・B は外側の点から読む(R が外へ・B が内へずれて見える。G はそのまま)。
        scene.r = sceneColor.SampleLevel(gLinearClamp, input.uv - chromaticShift, 0.0).r;
        scene.b = sceneColor.SampleLevel(gLinearClamp, input.uv + chromaticShift, 0.0).b;
    }
    scene = ApplyBloom(scene, input.uv, chromaticShift);
    if (gTonemapConstants.localExposure.gridSrv != 0xFFFFFFFF)
    {
        // ローカル露出: 画素ごとの無次元の EV 補正を全体露出へ掛ける(RGB に同じ倍率 = 色の比を保つ)。
        // グリッドは内部解像度で作ってあり、ここで出力解像度の画素の log 輝度をガイドに読む。
        exposure *= exp2(LocalExposureEvaluate(gTonemapConstants.localExposure, input.uv, Luminance(scene), exposure).deltaEV);
    }
    return scene * exposure;
}

// 露出の後のシーンへカラーグレーディングとビネットを掛ける(トーンマップの直前。Docs/Design/ColorGrading.md §2)。
float3 LoadGradedScene(FullscreenVsOut input)
{
    const float3 graded = ApplyColorGrade(gTonemapConstants.grade, LoadExposedScene(input));
    return graded * VignetteFactor(gTonemapConstants.lens, input.uv);
}

/**
* ローカル露出のデバッグ表示(r.LocalExposure.DebugView)。表示リニアの色を返す(呼び出し側がそのまま出力へ)。
*  1 = 補正量(灰 = 0、明るい = 持ち上げ、暗い = 抑え。±4 EV で白 / 黒。上限で頭打ちの画素は赤)
*  2 = base(灰 = ピボット。±8 EV)  3 = detail(画素 - base。±2 EV)。統計の無い画素は青。
*/
bool TryLocalExposureDebugColor(FullscreenVsOut input, out float3 color)
{
    color = float3(0.0, 0.0, 0.0);
    const LocalExposureApplyParams params = gTonemapConstants.localExposure;
    if (params.gridSrv == 0xFFFFFFFF || params.debugMode == 0)
    {
        return false;
    }
    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gTonemapConstants.sceneColorIndex;
    Texture2D<float4> sceneColor = sceneHandle;
    const float3 scene = ApplyBloom(sceneColor.Load(int3(int2(input.position.xy), 0)).rgb, input.uv, float2(0.0, 0.0));
    const float exposure = ResolveExposure(gTonemapConstants.exposureBufferIndex, gTonemapConstants.exposure);
    const LocalExposureEvaluation evaluation = LocalExposureEvaluate(params, input.uv, Luminance(scene), exposure);
    if (!evaluation.valid)
    {
        color = float3(0.0, 0.0, 0.25);
        return true;
    }
    float value = 0.5;
    if (params.debugMode == 1)
    {
        value = 0.5 + evaluation.deltaEV / 8.0;
    }
    else if (params.debugMode == 2)
    {
        value = 0.5 + evaluation.base / 16.0;
    }
    else
    {
        value = 0.5 + (evaluation.relative - evaluation.base) / 4.0;
    }
    color = saturate(value).xxx;
    if (params.debugMode == 1 && evaluation.clamped)
    {
        color = float3(color.x, 0.0, 0.0);
    }
    return true;
}

float3 TonemapAces2Bound(float3 hdr)
{
    DescriptorHandle<ByteAddressBuffer> acesHandle = (DescriptorHandle<ByteAddressBuffer>)gTonemapConstants.acesParamsIndex;
    Aces2RawHueTable table;
    table.buffer = acesHandle;
    return TonemapAces2(hdr, table.buffer.Load<Aces2Params>(0), table);
}

// SDR の表示リニア(演算子の評価。画素ごとの経路と LUT の焼き込みの両方が使う)。
float3 TonemapDisplaySdr(float3 hdr)
{
    if (gTonemapConstants.tonemapOperator == 2)
    {
        // ACES 2.0 出力変換(AcesTonemap.slang)。表示リニア。ガマット圧縮後の僅かな残差を saturate。
        return saturate(TonemapAces2Bound(hdr));
    }
    if (gTonemapConstants.tonemapOperator == 3)
    {
        // UCS(SDR パラメータ = 紙白 250 nits の HDR として処理して 100/250 倍)。Rec.2020 で処理し Rec.709 へ戻す。
        return saturate(Rec2020ToRec709(UcsTonemap(Rec709ToRec2020(hdr), gTonemapConstants.ucs)));
    }
    return saturate(TonemapGT(hdr)); // GT(Uchimura)フォールバック
}

// HDR の表示リニア(1.0 = 100 nits。上限はピーク。Rec.709 の外の色は負の成分として残す)。
float3 TonemapDisplayHdr(float3 hdr, float peak)
{
    if (gTonemapConstants.tonemapOperator == 2)
    {
        // パラメータはピーク用に生成済み(出力は 1.0 = 100 nits)。ガマット圧縮後の僅かな残差を [0, peak] へ。
        return clamp(TonemapAces2Bound(hdr), 0.0, peak);
    }
    if (gTonemapConstants.tonemapOperator == 3)
    {
        return Rec2020ToRec709(UcsTonemap(Rec709ToRec2020(hdr), gTonemapConstants.ucs));
    }
    return clamp(TonemapGTPeak(hdr, peak), 0.0, peak);
}

// LUT の格子 → サンプル座標(テクセルの中心に乗せる)。
float3 TonemapLutUvw(float3 encoded, uint size)
{
    const float n = float(size);
    return encoded * ((n - 1.0) / n) + 0.5 / n;
}

float3 SampleTonemapLut(float3 hdr)
{
    Texture3D<float4> lut = (DescriptorHandle<Texture3D<float4>>)gTonemapConstants.lut.srv;
    return lut.SampleLevel(gLinearClamp, TonemapLutUvw(TonemapLutEncode(hdr), gTonemapConstants.lut.size), 0.0).rgb;
}

// 3D LUT を焼く(1 スレッド = 1 テクセル。格子 i / (size − 1) をシェーパーの逆で露出後のシーンリニアへ戻し、演算子 + 符号化を評価して書く)。
// SDR = sRGB 符号化した値(補間が知覚の空間で起きる)、HDR = 表示リニア(1.0 = 100 nits)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsTonemapLutBake(uint3 id : SV_DispatchThreadID)
{
    const uint size = gTonemapConstants.lut.size;
    if (any(id >= size))
    {
        return;
    }
    const float3 hdr = TonemapLutDecode(float3(id) / float(size - 1));
    float3 value;
    if (gTonemapConstants.lut.hdrOutput != 0)
    {
        value = TonemapDisplayHdr(hdr, gTonemapConstants.hdrPeak);
    }
    else
    {
        value = LinearToSrgb(TonemapDisplaySdr(hdr));
    }
    RWTexture3D<float4> lut = (DescriptorHandle<RWTexture3D<float4>>)gTonemapConstants.lut.uav;
    lut[id] = float4(value, 1.0);
}

[shader("pixel")]
float4 PsTonemap(FullscreenVsOut input) : SV_Target0
{
    const float3 hdr = LoadGradedScene(input);
    // LUT があれば符号化済み(sRGB)の値を 1 回のサンプルで得る。無ければ演算子を評価して符号化する。
    float3 srgb = gTonemapConstants.lut.srv != 0xFFFFFFFF ? SampleTonemapLut(hdr) : LinearToSrgb(TonemapDisplaySdr(hdr));
    float3 localExposureDebug;
    if (TryLocalExposureDebugColor(input, localExposureDebug))
    {
        srgb = LinearToSrgb(localExposureDebug);
    }
    // FinalColor の契約 = LDR・sRGB 符号化・**α 未使用**(後段の FXAA は luma を自前計算する。旧: α に luma を事前計算)。
    // 画面フェード(暗転): 表示値を黒へ寄せる(トーンマップ後 = 露出・色に依らず 1 で完全な黒)。
    srgb *= (1.0 - saturate(gTonemapConstants.screenFade));
    // 出力のディザ: 描く先の UNORM(8 / 10 bit)へ丸める直前 = 符号化後の空間で ±1 段の三角分布(OutputDither.slang)。
    return float4(ApplyOutputDither(srgb, uint2(input.position.xy), gTonemapConstants.dither), 1.0);
}

// HDR 表示: 表示リニア(1.0 = 100 nits・Rec.709)。上限はピーク。Rec.709 の外の色(UCS の Rec.2020 出力)は負の
// 成分として残す(scRGB はそのまま運べ、HDR10 は Rec.2020 へ戻すので失われない)。
[shader("pixel")]
float4 PsTonemapHdr(FullscreenVsOut input) : SV_Target0
{
    const float3 hdr = LoadGradedScene(input);
    const float peak = gTonemapConstants.hdrPeak;
    float3 display = gTonemapConstants.lut.srv != 0xFFFFFFFF ? SampleTonemapLut(hdr) : TonemapDisplayHdr(hdr, peak);
    float3 localExposureDebug;
    if (TryLocalExposureDebugColor(input, localExposureDebug))
    {
        display = localExposureDebug;
    }
    // 画面フェード: 表示リニアに掛ける(1 で完全な黒。SDR は符号化後に掛けるので途中の明るさの進み方は異なる)。
    return float4(display * (1.0 - saturate(gTonemapConstants.screenFade)), 1.0);
}
