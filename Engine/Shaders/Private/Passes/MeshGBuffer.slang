// メッシュ G-Buffer 描画のエントリ群。共通処理は MeshMaterial モジュール(テンプレート)にあり、
// ここでは頂点エントリと「既定マテリアル」のピクセルエントリを定義する。
// グラフ由来のマテリアルは、エディタの MaterialCooker が同じテンプレートに GeneratedMaterial を
// 差し込んだ PS を cook 時にコンパイルする(このファイルの PsMeshGBufferDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.Material;
import ZnShaders.Scene.DefaultMaterial; // 既定マテリアル(両パス共有の単一定義)
import ZnShaders.Scene.GBufferTestMaterials; // テスト専用(RendererTests)の G-Buffer3 / Unlit 検証材
import ZnShaders.Shading.ForwardTranslucent; // テスト専用: 既定マテリアルを半透明の forward で照らす(LitTranslucency.md §3)


// 既定マテリアル(usesVertexStage=false)の共有 VS。WPO 付き生成マテリアルは cook が
// MeshMaterialVertexStage<GeneratedMaterial> を差し込んだ専用 VS(VsMaterial)を焼く。
[shader("vertex")]
MeshVsOut VsMeshGBufferMaterial(uint vertexId : SV_VertexID)
{
    return MeshMaterialVertexStage<DefaultMaterial>(vertexId);
}

[shader("pixel")]
GBufferOut PsMeshGBufferDefault(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<DefaultMaterial>(input, isFrontFace);
}

// 半透明 forward の既定 PS(cook 産 forward PS の欠落/生成失敗のフォールバック)。
// マゼンタ 50% =「見えるが明らかに壊れている」。出力は premultiplied 契約
// (rgb は opacity 乗算済み・a = 被覆率)。ブレンドステートは PSO 側で
// color = One/InvSrcAlpha・alpha = Zero/One に固定される(MaterialShaderCache)。
[shader("pixel")]
float4 PsMeshForwardDefault(MeshVsOut input) : SV_Target0
{
    const float opacity = 0.5;
    return float4(float3(1.0, 0.0, 1.0) * opacity, opacity);
}

// ---- テスト専用(RendererTests)。G-Buffer3(エミッシブ + マテリアル AO)と Unlit の印のラスタ側の書き込み検証 ----
[shader("pixel")]
GBufferOut PsMeshGBufferEmissiveAoTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestEmissiveAoMaterial>(input, isFrontFace);
}

[shader("pixel")]
GBufferOut PsMeshGBufferUnlitTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestUnlitMaterial>(input, isFrontFace);
}

// 頂点カラー / UV1 の結線(VertexColorUv1.md)。
[shader("pixel")]
GBufferOut PsMeshGBufferVertexAttributesTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestVertexAttributesMaterial>(input, isFrontFace);
}

// オブジェクトの行列(MaterialObjectContext.md O1)。
[shader("pixel")]
GBufferOut PsMeshGBufferObjectContextTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestObjectContextMaterial>(input, isFrontFace);
}

// 範囲・乱数・露出(MaterialObjectContext.md O2〜O4)。
[shader("pixel")]
GBufferOut PsMeshGBufferObjectBoundsRandomTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestObjectBoundsRandomMaterial>(input, isFrontFace);
}

// 頂点段のオブジェクトの行列(MaterialObjectContext.md O1)。WPO 付きなので専用 VS。
[shader("vertex")]
MeshVsOut VsMeshGBufferObjectOffsetTest(uint vertexId : SV_VertexID)
{
    return MeshMaterialVertexStage<GBufferTestObjectOffsetMaterial>(vertexId);
}

[shader("pixel")]
GBufferOut PsMeshGBufferObjectOffsetTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace)
{
    return MeshMaterialPixelStage<GBufferTestObjectOffsetMaterial>(input, isFrontFace);
}

// ---- テスト専用(RendererTests LitTranslucencyPipelineTest)。既定マテリアルを半透明の forward で照らす PS。
//      同じ板を Opaque(G-Buffer + 遅延)と Translucent(opacity 1)で描いて一致を見る = 照明資源の結線漏れの網。 ----
[shader("pixel")]
float4 PsMeshForwardLitDefaultTest(MeshVsOut input, bool isFrontFace : SV_IsFrontFace) : SV_Target0
{
    return MeshMaterialForwardLitPixelStage<DefaultMaterial>(input, isFrontFace, false);
}
