module "ZnShaders.Shading.MaterialInterpolants";

// メッシュマテリアルの VS→PS インターポラント署名と G-Buffer 出力の**純型モジュール**
// (リソース宣言・cbuffer を含まない)。
//
// 分離の理由: メッシュレット等の別頂点経路の VS は b0 のレイアウトが Material.slang の
// MeshPushConstants と異なるため、cbuffer を持つ Material.slang を import できない。
// インターポラント署名だけをここに置くことで、任意の VS が同一署名を生成でき、
// cook 済みマテリアル PS(MeshMaterialPixelStage 系)とリンクできる。
// Material.slang が __exported import で再公開するため、既存の消費者は無変更。

public struct MeshVsOut
{
    public float4 position : SV_Position;
    public float3 normalWS : NORMAL0;
    public float2 uv0 : TEXCOORD0;
    public float3 positionWS : TEXCOORD1;
    // MikkTSpace 接線(ワールド)。w = handedness(±1・nointerpolation 相当の定数だが補間しても符号は不変)。
    // w == 0 = 接線なし(SurfaceContext.tangentWS の契約と同じ)。
    public float4 tangentWS : TEXCOORD2;
    // 頂点カラー / UV1(持たないメッシュは白 / UV0。VertexColorUv1.md §3.2)。
    public float4 color0 : COLOR0;
    public float2 uv1 : TEXCOORD3;
};

public struct GBufferOut
{
    public float4 baseColor : SV_Target0; // RGBA8 : アルベド
    public float2 normal : SV_Target1;    // RG16F : octahedral 法線
    public float4 rm : SV_Target2;        // RGBA8 : roughness, metallic, clearCoat, clearCoatRoughness(ClearCoat.slang。非コートは b/a = 0)
    public float4 emissive : SV_Target3;  // RGBA16F: rgb = エミッシブ(シーンカラーの空間)/ a = マテリアル AO(GBufferEmissive.slang)
};
