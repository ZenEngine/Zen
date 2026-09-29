// トーンマップ + sRGB OETF のフルスクリーンパス。HDR シーンカラー(RGBA16F)を LDR(B8G8R8A8)へ変換する。
// 演算子は r.Tonemap で選択: 1=GT(Uchimura 2017)、2=ACES 2.0(既定。AcesTonemap.slang = フル出力変換)。
// 将来は ACES 変換を 3D LUT へベイクして LUT サンプルに置き換える(同モジュールの関数を焼くだけ)。

// パス定数(b2)。C++ は生成ミラー(.g.h の gTonemapConstantsCB)を充填し SetPassConstants で供給する。
struct TonemapPassConstants
{
    uint sceneColorIndex;      // HDR シーンカラー(RGBA16F)の SRV
    float exposure;            // マニュアル露出(自動露出が無効なときに使う)
    uint exposureBufferIndex;  // 自動露出状態バッファ(AutoExposure.slang)の SRV。0xFFFFFFFF = マニュアル
    uint tonemapOperator;      // 1=GT(Uchimura) 2=ACES 2.0(r.Tonemap の値そのまま)
    uint acesParamsIndex;      // ACES 2.0 パラメータ raw バッファ(Aces2OutputTransform が生成)の SRV
    float screenFade;          // 画面フェード(0 = そのまま / 1 = 黒。暗転・暗転明け = RenderViewSettings::screenFade)
    uint pad1;
    uint pad2;
};
ConstantBuffer<TonemapPassConstants> gTonemapConstants : register(b2);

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


[shader("pixel")]
float4 PsTonemap(FullscreenVsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gTonemapConstants.sceneColorIndex;
    Texture2D<float4> sceneColor = sceneHandle;
    const int2 pixel = int2(input.position.xy); // 出力と同寸 → 1:1 Load

    // 露出: 自動露出バッファ(GPU 常駐。AutoExposure.slang の縮約 CS が書く)があればそれを、無ければマニュアル値
    //(ExposureState.slang の共有規則。DebugView の露出付き表示も同じ)。
    const float exposure = ResolveExposure(gTonemapConstants.exposureBufferIndex, gTonemapConstants.exposure);

    const float3 hdr = sceneColor.Load(int3(pixel, 0)).rgb * exposure;
    float3 display;
    if (gTonemapConstants.tonemapOperator == 2)
    {
        // ACES 2.0 出力変換(AcesTonemap.slang)。表示リニア。ガマット圧縮後の僅かな残差を saturate。
        DescriptorHandle<ByteAddressBuffer> acesHandle = (DescriptorHandle<ByteAddressBuffer>)gTonemapConstants.acesParamsIndex;
        Aces2RawHueTable table;
        table.buffer = acesHandle;
        display = saturate(TonemapAces2(hdr, table.buffer.Load<Aces2Params>(0), table));
    }
    else
    {
        display = saturate(TonemapGT(hdr)); // GT(Uchimura)フォールバック
    }
    // FinalColor の契約 = LDR・sRGB 符号化・**α 未使用**(後段の FXAA は luma を自前計算する。旧: α に luma を事前計算)。
    // 画面フェード(暗転): 表示値を黒へ寄せる(トーンマップ後 = 露出・色に依らず 1 で完全な黒)。
    const float3 srgb = LinearToSrgb(display) * (1.0 - saturate(gTonemapConstants.screenFade));
    return float4(srgb, 1.0);
}
