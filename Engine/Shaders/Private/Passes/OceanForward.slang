// **海洋の半透明 forward PS(組み込み既定)**(M2。Docs/Design/Ocean.md §2)。
// OceanComponent にマテリアル未設定のときの既定水面。シェーディング本体は
// ZnShaders.Shading.WaterMaterial(SingleLayerWater テンプレートと共有)で、
// 物性はヘッダの既定値(deepColor/roughness/foamRoughness 等)から詰める。
// WaterPass(スカイ/雲の後・半透明の前・TAA 前。深度 + velocity を書く準不透明)で Water packet として描かれる。
import ZnShaders.Shading.WaterMaterial;

// 水パス共有 VS(MaterialVertexPath::WaterForward。cook 産の水 PS もこの VS と組む)。
[shader("vertex")]
OceanWaterVsOut VsOceanWater(uint vertexId : SV_VertexID)
{
    return OceanWaterVertexStage(vertexId);
}

[shader("pixel")]
OceanWaterPsOut PsOceanForward(OceanWaterVsOut input)
{
    OceanWaterPsOut result;
    result.velocity = OceanWaterVelocity(input);
    const OceanSlotParams slotParams = LoadOceanSlotParamsFromPush();
    if (slotParams.magic != kOceanSlotMagic)
    {
        result.color = float4(0.5, 0.0, 0.5, 1.0); // 水面(OceanComponent)以外に貼られた
        return result;
    }
    const OceanShadingHeader header = LoadOceanHeader(slotParams.paramsSrv);
    const uint slot = min(slotParams.slot, max(header.slotCount, 1u) - 1u);
    const OceanSlotInfo node = LoadOceanSlot(slotParams.paramsSrv, slot);

    const float2 undisplaced = float2(node.originX, node.originZ) + input.uv0 * node.size;
    const float2 ddxM = ddx(input.uv0) * node.size;
    const float2 ddyM = ddy(input.uv0) * node.size;
    const OceanSurfaceSample surface = SampleOceanSurface(header, slotParams.paramsSrv, undisplaced, ddxM, ddyM, header.simResolution);

    WaterShadingInputs w;
    w.scatterColor = float3(header.deepColorR, header.deepColorG, header.deepColorB);
    w.roughness = header.roughness; // foam との lerp と未解像傾き分散の畳み込みは ShadeOceanWater
    w.normalWS = surface.normalWS;
    w.emissive = 0.0;
    w.absorption = float3(0.32, 0.09, 0.06); // 1/m(赤から死ぬ)
    w.refractionStrength = 1.0;
    w.sssStrength = 1.0;
    w.foamColor = float3(0.86, 0.9, 0.92);
    w.foamRoughness = header.foamRoughness;
    w.foamMask = 1.0;
    w.specularScale = 1.0;
    w.scatterIntensity = 1.0;
    result.color = ShadeOceanWater(header, input, surface, w);
    return result;
}
