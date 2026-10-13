// **川の水面 forward**(Docs/Design/River.md)。TerrainSplineComponent(River)の帯メッシュを WaterPass の Water packet として描く。
// シェーディングは水(海・川)共有の ZnShaders.Shading.WaterMaterial.ShadeWater(屈折/吸収/SSR/IBL/太陽 GGX/影/霧/泡)で、
// 表面(flow map で流す FBM 波・泡テクスチャ)と頂点変位(FBM 波の長い波長)だけ ZnShaders.Shading.RiverWater が作る。
import ZnShaders.Shading.RiverWater;
import ZnShaders.Scene.ShadowReceiverMark; // 影の受光面の印の VS 出力(VsRiverReceiverMark)

// 川の水面の頂点(水の共有 VS + FBM 波の頂点変位)。水パスの VS と影の受光面の印の VS が同じ変位を使う。
WaterVsOut RiverWaterVertex(uint vertexId)
{
    const WaterSlotParams slotParams = LoadWaterSlotParamsFromPush();
    if (slotParams.magic != kRiverSlotMagic)
    {
        return WaterVertexStage(vertexId); // 川以外に貼られた = params を読まない(PS が診断色)
    }
    RiverFbmDisplacement displacement;
    displacement.rp = LoadRiverParams(slotParams.paramsSrv, slotParams.slot);
    displacement.timeSeconds = WaterTimeSeconds();
    return WaterVertexStage(vertexId, displacement);
}

// 水の共有 VS(MaterialVertexPath::WaterForward)+ FBM 波の頂点変位。前フレーム VB 無し(0)= 静止扱いで velocity はカメラ分だけ。
[shader("vertex")]
WaterVsOut VsRiverWater(uint vertexId : SV_VertexID)
{
    return RiverWaterVertex(vertexId);
}

// 影の受光面の印(r.Shadow.Meshlet.Occlusion 2。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7): 川の水面は深度に無く、
// 頂点を VS で変位させるので、水パスと同じ変位の位置を出す。PS = Passes.ShadowReceiverHzb の PsReceiverMark
// (b2 はそのパス定数。この VS は b2 を読まない)。
[shader("vertex")]
ShadowReceiverMarkVsOut VsRiverReceiverMark(uint vertexId : SV_VertexID)
{
    const WaterVsOut water = RiverWaterVertex(vertexId);
    ShadowReceiverMarkVsOut output;
    output.position = water.position;
    output.positionWS = water.positionWS;
    return output;
}

[shader("pixel")]
WaterPsOut PsRiverForward(WaterVsOut input)
{
    WaterPsOut result;
    result.velocity = WaterVelocity(input);
    const WaterSlotParams slotParams = LoadWaterSlotParamsFromPush();
    if (slotParams.magic != kRiverSlotMagic)
    {
        result.color = float4(0.5, 0.0, 0.5, 1.0); // 川(RiverFeature)以外に貼られた
        return result;
    }
    const WaterShadingHeader header = LoadWaterHeader(slotParams.paramsSrv);
    const RiverParams rp = LoadRiverParams(slotParams.paramsSrv, slotParams.slot);
    if (IsRiverBank(input.uv0))
    {
        result.color = float4(RiverBankColor(rp, header, input), 1.0); // 岸の濡れ帯(§10)
        return result;
    }
    const RiverFlowSample flow = SampleRiverFlow(rp, input.uv0, input.tangentWS.xz);
    if (rp.debugView != 0)
    {
        result.color = float4(RiverDebugColor(rp, input.uv0, input.positionWS.xz, flow), 1.0);
        return result;
    }
    float2 flowDir;
    const WaterSurfaceSample surface = EvaluateRiverSurface(rp, header, input, flow, WaterTimeSeconds(), flowDir);
    const WaterShadingInputs w = RiverShadingInputs(rp, surface.normalWS);
    const float caustics = (rp.profileFlags & kRiverProfileNoCaustics) != 0 ? 0.0 : rp.causticsStrength;
    result.color = ShadeWater(header, input, surface, w, flowDir, caustics); // 水底のコースティクス(§13)
    return result;
}
