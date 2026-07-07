// トーンマップ + sRGB OETF のフルスクリーンパス。HDR シーンカラー(RGBA16F)を LDR(B8G8R8A8)へ変換する。
// 演算子は r.Tonemap で選択: 1=GT(Uchimura 2017)、2=ACES 2.0(既定。AcesTonemap.slang)。
// 将来は ACES 変換を 3D LUT へベイクして LUT サンプルに置き換える(同モジュールの関数を焼くだけ)。

// パス定数(b2)。C++ は生成ミラー(.g.h の gTonemapConstantsCB)を充填し SetPassConstants で供給する。
struct TonemapPassConstants
{
    uint sceneColorIndex;      // HDR シーンカラー(RGBA16F)の SRV
    float exposure;            // マニュアル露出(自動露出が無効なときに使う)
    uint exposureBufferIndex;  // 自動露出状態バッファ(AutoExposure.slang)の SRV。0xFFFFFFFF = マニュアル
    uint tonemapOperator;      // 1=GT(Uchimura) 2=ACES 2.0(r.Tonemap の値そのまま)
};
ConstantBuffer<TonemapPassConstants> gTonemapConstants : register(b2);

import ZnShaders.Core.Color;
import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.PostProcess.AcesTonemap;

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

    // 露出: 自動露出バッファ(GPU 常駐。AutoExposure.slang の縮約 CS が書く)があればそれを、無ければマニュアル値。
    // マーカー(AutoExposure.slang の kAutoExposureMagic と一致)未設定 = 未初期化はマニュアルへフォールバック。
    float exposure = gTonemapConstants.exposure;
    if (gTonemapConstants.exposureBufferIndex != 0xFFFFFFFF)
    {
        DescriptorHandle<ByteAddressBuffer> exposureHandle =
            (DescriptorHandle<ByteAddressBuffer>)gTonemapConstants.exposureBufferIndex;
        ByteAddressBuffer exposureState = exposureHandle;
        if (exposureState.Load(8) == 0xA1B2C3D4)
        {
            exposure = asfloat(exposureState.Load(0));
        }
    }

    const float3 hdr = sceneColor.Load(int3(pixel, 0)).rgb * exposure;
    const float3 display = gTonemapConstants.tonemapOperator == 2
        ? TonemapAces2(hdr)            // ACES 2.0(表示リニア [0,1]。saturate 済み)
        : saturate(TonemapGT(hdr));    // GT(Uchimura)フォールバック
    // α に知覚空間の luma を書く(後段 FXAA の入力。FXAA 無効時は無害=コンポジットは α を使わない)。
    const float3 srgb = LinearToSrgb(display);
    return float4(srgb, dot(srgb, float3(0.299, 0.587, 0.114)));
}
