module ZenMaterial;

// bindless サンプル用の静的サンプラ(RhiTests/Shaders/Sampling.slang と同じヒープスロット規約)。
SamplerState gLinearWrap : register(s3);

// bindless SRV index を Texture2D として解決し、LinearWrap でサンプルする。
// 生成マテリアルの Texture Sample ノードはここへ落ちる(index は params の uint フィールド由来)。
public float4 sampleBindless2D(uint index, float2 uv)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)index;
    Texture2D<float4> texture = handle;
    return texture.Sample(gLinearWrap, uv);
}

public struct VertexContext
{
    public float3 positionOS;
    public float3 normalOS;
    public float2 uv0;
    public float time;
};

public struct SurfaceContext
{
    public float3 positionWS;
    public float3 normalWS;
    public float2 uv0;
    public float3 viewDirWS;
};

public struct VertexResult
{
    public float3 positionOffsetOS;
};

public struct MaterialSurface
{
    public float3 baseColor;
    public float3 normalWS;
    public float roughness;
    public float metallic;
    public float3 emissive;
    public float alpha;
};

public interface IMaterial
{
    associatedtype ParameterType;

    static const bool usesVertexStage;
    static const bool usesAlphaTest;

    VertexResult evalVertex(VertexContext ctx, ParameterType params)
    {
        VertexResult r;
        r.positionOffsetOS = 0.0;
        return r;
    }

    MaterialSurface evalSurface(SurfaceContext ctx, ParameterType params);
}
