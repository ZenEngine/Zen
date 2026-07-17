// VisBuffer マテリアルリゾルブのエントリ群。共通処理は VisBufferResolve モジュール(テンプレート)にあり、
// ここでは**タイルクアッド VS**・分類 CS・「既定マテリアル」のピクセルエントリを定義する。
// グラフ由来のマテリアルは、エディタの MaterialCooker が同じテンプレートに GeneratedMaterial を
// 差し込んだ resolve PS を cook 時にコンパイルする(PsVisBufferResolveDefault と同型)。
import ZnShaders.Scene.ZenMaterial;
import ZnShaders.Shading.VisBufferResolve;

// **タイル分類 CS**: 1 グループ = 1 タイル(8x8px)。本体はモジュール(cbuffer と同居)。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsVisBufferClassify(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint3 dtid : SV_DispatchThreadID)
{
    VisBufferClassifyStage(groupId, gtid, dtid);
}

// **タイルクアッド VS**(1 インスタンス = 1 タイル。マスクに自バケットが無ければ NaN で棄却)。
// 本体はモジュール。出力署名は旧フルスクリーン VS と同一 = cook 済み resolve PS と互換。
[shader("vertex")]
VisBufferResolveVsOut VsVisBufferResolve(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    return VisBufferResolveTileVertexStage(vertexId, instanceId);
}

// 既定マテリアル(MeshGBuffer.slang の DefaultMaterial と同一定義・32B = C++ GpuMaterial.h と一致)。
// pass ファイル同士は import できないためここに再掲する(変更時は両方を揃えること)。
public struct DefaultMaterialParams
{
    public float4 baseColor;
    public float roughness;
    public float metallic;
    public uint albedoTextureIndex;
    public uint normalTextureIndex;
};

struct DefaultMaterial : IMaterial
{
    typedef DefaultMaterialParams ParameterType;

    static const bool usesVertexStage = false;
    static const bool usesAlphaTest = false;

    MaterialSurface evalSurface(SurfaceContext ctx, DefaultMaterialParams params)
    {
        float3 albedo = params.baseColor.rgb;
        if (params.albedoTextureIndex != 0xFFFFFFFF)
        {
            albedo *= sampleBindless2D(ctx, params.albedoTextureIndex).rgb; // 解析的勾配で SampleGrad
        }

        MaterialSurface surface;
        surface.baseColor = albedo;
        surface.normalWS = ctx.normalWS;
        surface.roughness = params.roughness;
        surface.metallic = params.metallic;
        surface.emissive = 0.0;
        surface.alpha = params.baseColor.a;
        return surface;
    }
};

[shader("pixel")]
GBufferOut PsVisBufferResolveDefault(VisBufferResolveVsOut input)
{
    return VisBufferResolvePixelStage<DefaultMaterial>(input);
}
