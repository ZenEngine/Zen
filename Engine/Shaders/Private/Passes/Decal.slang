// deferred G-Buffer デカールのエンジン側のエントリ(Docs/Design/Decal.md)。本体は ZnShaders.Shading.DecalMaterial。
//   VsDecalPrepare / PsDecalPrepare: G-Buffer 法線 + 深度のコピー(フルスクリーン MRT2)。
//   VsDecalBox: 箱のインスタンス描画の頂点段。ピクセル段はデカールのマテリアル(Blend Mode = Decal)の cook 産
//     (DecalMaterialPixelStage<GeneratedMaterial>)で、MaterialShaderCache の DecalOutside / DecalInside が組む。

import ZnShaders.Core.FullscreenTriangle;
import ZnShaders.Shading.DecalMaterial;

[shader("vertex")]
FullscreenVsOut VsDecalPrepare(uint vertexId : SV_VertexID)
{
    return MakeFullscreenTriangleVertex(vertexId);
}

[shader("pixel")]
DecalPrepareOut PsDecalPrepare(FullscreenVsOut input)
{
    return DecalPrepareStage(input);
}

[shader("vertex")]
DecalVsOut VsDecalBox(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return DecalBoxVertexStage(vertexId, instanceId);
}
