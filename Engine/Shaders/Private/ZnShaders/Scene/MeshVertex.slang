// メッシュ頂点の **GPU フォーマットの単一の真実**。全 vertex-pull シェーダ(レガシー GBuffer/シャドウ/
// velocity/picking/selection/RT シェーディング/メッシュレット SW・HW ラスタ/VisBuffer リゾルブ)が
// **この 1 デコードを共有**する。フォーマットを変える(= 量子化で VRAM/帯域削減)ときは、ここと
// C++ の PackMeshVertex(StaticMeshRenderResource)だけを一致させれば全経路へ伝播する。
//
// **凍結契約**: このフォーマットは cook 済みマテリアル resolve DXIL も読むので、変更時は
// MaterialCooker の CacheStamp を上げて全マテリアル再 cook が必要。
//
// v2(量子化・20B): position **fp32[3]**(offset 0)/ normal oct-snorm16×2(12)/ uv half2(16)。
//   **位置は fp32 のまま offset 0** = RT BLAS(R32G32B32_FLOAT・先頭12B前提)と位置-only 経路が無改修。
//   量子化は法線(八面体 snorm16 = ほぼ無損失)と UV(half)のみ。32B→20B で VRAM/帯域を 37.5% 削減。
module "ZnShaders.Scene.MeshVertex";

public static const uint kMeshVertexStrideBytes = 20;

public struct MeshVertex
{
    public float3 position;
    public float3 normal;
    public float2 uv;
};

// 成分ごとの符号(0 も +1 扱い)。八面体エンコードの折り返しに使う。
float2 SignNotZero(float2 v)
{
    return float2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
}

// 八面体スナップ 2×snorm16(uint 1 個)→ 単位法線。C++ の EncodeOctNormalSnorm16 と対称。
// [Cigolle 2014] "A Survey of Efficient Representations for Independent Unit Vectors" の oct decode。
public float3 DecodeOctNormalSnorm16(uint packed)
{
    // 下位/上位 16bit を符号拡張して [-1,1] へ(int16 → float / 32767)。
    const int2 s = int2(packed << 16, packed & 0xFFFF0000u) >> 16;
    const float2 e = clamp(float2(s) / 32767.0, -1.0, 1.0);

    float3 n = float3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0)
    {
        n.xy = (1.0 - abs(float2(n.y, n.x))) * SignNotZero(n.xy);
    }
    return normalize(n);
}

// 位置のみ(シャドウ/velocity/picking/selection/ラスタ = 属性不要な経路の高速パス)。
// **位置は fp32・offset 0**(RT BLAS がここを R32G32B32_FLOAT で読む契約)= v1 と読み方が同一。
public float3 LoadMeshVertexPosition(ByteAddressBuffer vertices, uint offsetBytes)
{
    return asfloat(vertices.Load3(offsetBytes));
}

// 全属性(リゾルブ/レガシー材/RT シェーディング)。位置=fp32、法線=oct-snorm16、UV=half。
public MeshVertex LoadMeshVertex(ByteAddressBuffer vertices, uint offsetBytes)
{
    MeshVertex v;
    v.position = asfloat(vertices.Load3(offsetBytes));
    v.normal = DecodeOctNormalSnorm16(vertices.Load(offsetBytes + 12));
    const uint packedUv = vertices.Load(offsetBytes + 16);
    v.uv = float2(f16tof32(packedUv & 0xFFFF), f16tof32(packedUv >> 16));
    return v;
}
