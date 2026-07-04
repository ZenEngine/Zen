// トーンマップ + sRGB OETF のフルスクリーンパス。HDR シーンカラー(RGBA16F)を LDR(B8G8R8A8)へ変換する。
// トーンマップ演算子は GT(Uchimura 2017「HDR Theory and practice」= Gran Turismo のカーブ)。
// TODO: ACES 2.0 への差し替えを予定(TonemapGT の呼び出しを置き換えるだけで済む構造にしておく)。

// パス定数(b2)。C++ は生成ミラー(.g.h の gTonemapConstantsCB)を充填し SetPassConstants で供給する。
struct TonemapPassConstants
{
    uint sceneColorIndex; // HDR シーンカラー(RGBA16F)の SRV
    float exposure;       // トーンマップ前に乗じる露出(将来は自動露出がここへ書く)
    uint pad0;            // 16B 境界合わせ(C++ ミラーの sizeof 一致条件)
    uint pad1;
};
ConstantBuffer<TonemapPassConstants> gTonemapConstants : register(b2);

struct VsOut
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[shader("vertex")]
VsOut VsTonemap(uint id : SV_VertexID)
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    VsOut output;
    output.uv = uv;
    output.position = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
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

// リニア → sRGB OETF(表示用ガンマ)。
float3 LinearToSrgb(float3 c)
{
    const float3 lo = c * 12.92;
    const float3 hi = 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055;
    return select(c <= 0.0031308, lo, hi);
}

[shader("pixel")]
float4 PsTonemap(VsOut input) : SV_Target0
{
    DescriptorHandle<Texture2D<float4>> sceneHandle = (DescriptorHandle<Texture2D<float4>>)gTonemapConstants.sceneColorIndex;
    Texture2D<float4> sceneColor = sceneHandle;
    const int2 pixel = int2(input.position.xy); // 出力と同寸 → 1:1 Load
    const float3 hdr = sceneColor.Load(int3(pixel, 0)).rgb * gTonemapConstants.exposure;
    return float4(LinearToSrgb(saturate(TonemapGT(hdr))), 1.0);
}
