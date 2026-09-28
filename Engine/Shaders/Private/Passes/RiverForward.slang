// **川の水面 forward PS**(Docs/Design/River.md)。TerrainSplineComponent(River)の帯メッシュを WaterPass の Water packet として描く。
// シェーディングは海と同じ ZnShaders.Shading.WaterMaterial.ShadeOceanWater(屈折/吸収/SSR/IBL/太陽 GGX/影/霧/泡)で、
// 表面(流向 2 位相のさざ波・岸/急流の泡)だけ ZnShaders.Shading.RiverWater が作る。
import ZnShaders.Shading.RiverWater;

// 水パス共有 VS(MaterialVertexPath::WaterForward。海と同じ = 前フレーム VB 無し(0)なら静止扱いで velocity はカメラ分だけ)。
[shader("vertex")]
OceanWaterVsOut VsRiverWater(uint vertexId : SV_VertexID)
{
    return OceanWaterVertexStage(vertexId);
}

[shader("pixel")]
OceanWaterPsOut PsRiverForward(OceanWaterVsOut input)
{
    OceanWaterPsOut result;
    result.velocity = OceanWaterVelocity(input);
    const OceanSlotParams slotParams = LoadOceanSlotParamsFromPush();
    if (slotParams.magic != kRiverSlotMagic)
    {
        result.color = float4(0.5, 0.0, 0.5, 1.0); // 川(RiverFeature)以外に貼られた
        return result;
    }
    const OceanShadingHeader header = LoadOceanHeader(slotParams.paramsSrv);
    const RiverParams rp = LoadRiverParams(slotParams.paramsSrv, slotParams.slot);
    const RiverFlowSample flow = SampleRiverFlow(rp, input);
    if (rp.debugView != 0)
    {
        result.color = float4(RiverDebugColor(rp, input, flow), 1.0);
        return result;
    }
    float2 flowDir;
    const OceanSurfaceSample surface = EvaluateRiverSurface(rp, input, flow, WaterTimeSeconds(), flowDir);
    const WaterShadingInputs w = RiverShadingInputs(rp, surface.normalWS);
    result.color = ShadeOceanWater(header, input, surface, w, flowDir);
    return result;
}
