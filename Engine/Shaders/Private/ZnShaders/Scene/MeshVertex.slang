// メッシュ頂点の **GPU フォーマットの単一の真実**。全 vertex-pull シェーダ(レガシー GBuffer/シャドウ/
// velocity/picking/selection/RT シェーディング/メッシュレット SW・HW ラスタ/VisBuffer リゾルブ)が
// **この 1 デコードを共有**する。フォーマットを変えるときは、ここと C++ の MeshVertexPack
// (PackMeshVertex/WriteMeshVertexHeader)だけを一致させれば全経路へ伝播する。
//
// **凍結契約**: このフォーマットは cook 済みマテリアル resolve DXIL も読む。MaterialCooker の
// CacheStamp はモジュール内容ハッシュを含む(v8)ため、このファイルの変更で自動的に全マテリアルが
// 再 cook される(手動 bump は不要)。
//
// v3(位置量子化・16B): 頂点 = position 3×16bit(0..6)+pad16(6..8)/ normal oct-snorm16×2(8..12)/
// uv half2(12..16)。**位置は世界格子の量子化**:
//   - 格子 step = 2^-11(≈0.49mm)既定の**ワールド共有格子**。同一 step のメッシュ同士は同じ格子に
//     乗る = メッシュ内(LOD/クラスタ境界含む)は構造的に亀裂ゼロ、隣接メッシュの完全一致シームも
//     保たれる(CEDEC 2025 の「共有グリッド必須」)。32m 超のメッシュだけ per-mesh に step を粗くする。
//   - 格納値 s = (格子 index q ∈ [0,65535]) - 32768 の **int16(snorm ビットパターン)**。
//     RT BLAS は同じバッファを R16G16B16A16_SNORM(w=pad は無視)で直読みでき、
//     復元 p = bias + s·step は TLAS インスタンス変換への合成で吸収する(ゼロコピー)。
//   - **頂点バッファ先頭に 32B ヘッダ**: float3 bias(= (minQ+32768)·step)/ float step / 16B 予約。
//     デコードが内部で読むため、**呼び出し側の offset 計算は従来どおり「頂点配列先頭からの byte offset
//     (index × kMeshVertexStrideBytes)」で不変**。
// v2(20B・位置 fp32)から更に 20% 減(32B 比 50% 減)。
module "ZnShaders.Scene.MeshVertex";

public static const uint kMeshVertexStrideBytes = 16;
public static const uint kMeshVertexHeaderBytes = 32; // float3 bias + float step + 16B 予約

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

// **純関数(CPU 単体テスト対象)**: 格納値(int16 符号拡張済み)+ ヘッダから位置を復元。
// p = bias + s·step = (minQ + q)·step(C++ の PackMeshVertex/ComputeMeshVertexQuantization と対称)。
public float3 DequantizeMeshVertexPosition(int3 s, float3 bias, float step)
{
    return bias + float3(s) * step;
}

// 位置デコードの共通経路: ヘッダ(bias/step)を読み、3×int16 を符号拡張して復元。
// ヘッダはメッシュ全頂点で同一キャッシュライン = 実効コストはほぼゼロ。
float3 LoadPositionQuantized(ByteAddressBuffer vertices, uint offsetBytes)
{
    const float3 bias = asfloat(vertices.Load3(0));
    const float step = asfloat(vertices.Load(12));
    const uint2 words = vertices.Load2(kMeshVertexHeaderBytes + offsetBytes);
    const int3 s = int3(
        int(words.x << 16) >> 16,   // x = word0 下位 16bit(符号拡張)
        asint(words.x) >> 16,       // y = word0 上位 16bit
        int(words.y << 16) >> 16);  // z = word1 下位 16bit(上位はパディング)
    return DequantizeMeshVertexPosition(s, bias, step);
}

// 位置のみ(シャドウ/velocity/picking/selection/ラスタ = 属性不要な経路の高速パス)。
// offsetBytes は**頂点配列先頭からの byte offset**(index × kMeshVertexStrideBytes。ヘッダは内部で加算)。
public float3 LoadMeshVertexPosition(ByteAddressBuffer vertices, uint offsetBytes)
{
    return LoadPositionQuantized(vertices, offsetBytes);
}

// 全属性(リゾルブ/レガシー材/RT シェーディング)。位置=格子量子化、法線=oct-snorm16、UV=half。
public MeshVertex LoadMeshVertex(ByteAddressBuffer vertices, uint offsetBytes)
{
    MeshVertex v;
    v.position = LoadPositionQuantized(vertices, offsetBytes);
    const uint attributeBase = kMeshVertexHeaderBytes + offsetBytes;
    v.normal = DecodeOctNormalSnorm16(vertices.Load(attributeBase + 8));
    const uint packedUv = vertices.Load(attributeBase + 12);
    v.uv = float2(f16tof32(packedUv & 0xFFFF), f16tof32(packedUv >> 16));
    return v;
}
