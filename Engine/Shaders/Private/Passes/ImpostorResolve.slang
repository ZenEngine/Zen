// 八面体インポスタのマテリアル(Foliage.md M6)。unit quad のインスタンスが VisBuffer 経路で描かれ、
// UV は ApplyImpostorVertex が視線方向のセルへ写している。ここはアトラスを引くだけ:
//  - マスク(Masked バケット): albedo.a >= 0.5 の画素だけ通す(木のシルエット)。
//  - リゾルブ: albedo / 木ローカル法線(oct)→ インスタンスのヨーで回してワールドへ / roughness 固定。
// 両エントリは MaterialShaderCache に "zen-impostor-*" として登録され、FoliageFeature がバインドする。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferRasterMask;
import ZnShaders.Shading.VisBufferResolve;
import ZnShaders.Core.Normal;

public struct ImpostorParams
{
    public uint albedoSrv;   // RGBA8: rgb = albedo, a = coverage
    public uint normalSrv;   // RG16F: 木ローカル法線(OctEncode)
    public uint viewsPerAxis;
    public float roughness;
};

struct ImpostorMaterial : IMaterial
{
    typedef ImpostorParams ParameterType;
    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = true;

    override bool alphaTestPasses(SurfaceContext ctx, ImpostorParams params)
    {
        // セル境界を跨ぐ mip 汚染を避けて mip0 固定(アトラスは mip なし)。
        return sampleBindless2DLevel0(params.albedoSrv, ctx.uv0).a >= 0.5;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, ImpostorParams params)
    {
        const float4 albedo = sampleBindless2DLevel0(params.albedoSrv, ctx.uv0);
        const float2 oct = sampleBindless2DLevel0(params.normalSrv, ctx.uv0).xy;
        const float3 normalLocal = OctDecode(oct);
        // quad のローカル法線 +Z はインスタンス回転(RotY(yaw))で (sinθ, 0, cosθ) になる = ヨーを復元して
        // 木ローカル法線をワールドへ回す(ビルボードの向きとは独立 = 焼いた法線がそのまま光る)。
        const float yaw = atan2(ctx.normalWS.x, ctx.normalWS.z);
        float s, c;
        sincos(yaw, s, c);
        const float3 normalWS = float3(c * normalLocal.x + s * normalLocal.z, normalLocal.y, -s * normalLocal.x + c * normalLocal.z);

        MaterialSurface surface;
        surface.baseColor = albedo.rgb;
        surface.normalWS = normalize(normalWS);
        surface.roughness = params.roughness;
        surface.metallic = 0.0;
        surface.emissive = float3(0.0, 0.0, 0.0);
        surface.alpha = albedo.a;
        return surface;
    }
};

[shader("pixel")]
uint PsImpostorMask(VisBufferMaskVertex vertex, VisBufferMaskPrimitive primitive) : SV_Target0
{
    return VisBufferMaskPixelStage<ImpostorMaterial>(vertex, primitive);
}

[numthreads(64, 1, 1)] // = kVisBufferResolveGroupSize(16 quad)
[shader("compute")]
void CsImpostorResolve(uint3 groupId : SV_GroupID, uint3 groupThreadId : SV_GroupThreadID)
{
    VisBufferResolveComputeStage<ImpostorMaterial>(groupId.x, groupThreadId.x);
}
