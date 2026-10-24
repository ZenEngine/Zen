// **海洋の VisBuffer マテリアルリゾルブ**(不透明フォールバック = r.Ocean.Forward 0 のとき。
// 既定は半透明 forward(OceanForward.slang)で、こちらは VisBuffer 経路の G-Buffer 書き)。
// 幾何は共通テンプレート(VisBufferResolveComputeStage)が復元し、表面評価(4 カスケード合成法線 +
// foam + 未解像傾き分散)は ZnShaders.Shading.OceanShading を forward と共有する。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Shading.OceanShading;

struct OceanMaterial : IMaterial
{
    typedef WaterSlotParams ParameterType;

    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, WaterSlotParams params)
    {
        // WaterSlotParams / kOceanSlotMagic は WaterShading(forward と共有)。magic 不一致 = 海以外のスロットブロック
        // → 診断マゼンタ(任意 index の bindless 参照へ踏み込まない。forward の PsOceanForward と同じ扱い)。
        if (params.magic != kOceanSlotMagic)
        {
            MaterialSurface invalid;
            invalid.baseColor = float3(0.5, 0.0, 0.5);
            invalid.normalWS = ctx.normalWS;
            invalid.roughness = 1.0;
            invalid.metallic = 0.0;
            invalid.emissive = 0.0;
            invalid.alpha = 1.0;
            return invalid;
        }
        const WaterShadingHeader header = LoadWaterHeader(params.paramsSrv);
        const uint slot = min(params.slot, max(header.slotCount, 1u) - 1u);
        const OceanSlotInfo node = LoadOceanSlot(params.paramsSrv, slot);

        // 未変位ワールド XZ(頂点 uv = ノードローカル [0,1]²)とスクリーン微分(m 単位)。
        const float2 undisplaced = float2(node.originX, node.originZ) + ctx.uv0 * node.size;
        const float2 ddxM = ctx.uv0Ddx * node.size;
        const float2 ddyM = ctx.uv0Ddy * node.size;
        const WaterSurfaceSample s = SampleOceanSurface(header, params.paramsSrv, undisplaced, ddxM, ddyM, header.simResolution);

        MaterialSurface surface;
        const float3 deep = float3(header.deepColorR, header.deepColorG, header.deepColorB);
        const float3 foamAlbedo = float3(0.86, 0.9, 0.92);
        surface.baseColor = lerp(deep, foamAlbedo, s.coverage);
        surface.normalWS = normalize(lerp(s.normalWS, float3(0.0, 1.0, 0.0), 0.6 * s.coverage));
        surface.roughness = WaterEffectiveRoughness(lerp(header.roughness, header.foamRoughness, s.coverage), s.slopeVariance);
        surface.metallic = 0.0;
        surface.emissive = 0.0;
        surface.alpha = 1.0;
        const uint debugMode = OceanDebugMode(header); // 上位 16bit は計測用フラグ
        if (debugMode == 1)
        {
            surface.baseColor = saturate(s.displacementSum * 0.25 + 0.5);
            surface.roughness = 1.0;
        }
        else if (debugMode == 2)
        {
            surface.baseColor = float3(saturate(s.rawFoam), s.coverage, s.bubble);
            surface.roughness = 1.0;
        }
        else if (debugMode == 3)
        {
            surface.baseColor = float3(surface.roughness, 0.0, saturate(s.slopeVariance * 20.0));
            surface.roughness = 1.0;
        }
        return surface;
    }
};

[numthreads(64, 1, 1)] // = kVisBufferResolveGroupSize(16 quad)
[shader("compute")]
void CsOceanResolve(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<OceanMaterial>(groupId.x, groupThreadId.x);
}
