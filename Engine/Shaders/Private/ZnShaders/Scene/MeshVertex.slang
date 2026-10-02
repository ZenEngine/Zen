// メッシュ頂点の **GPU フォーマットの単一の真実**。全 vertex-pull シェーダ(レガシー GBuffer/シャドウ/
// velocity/picking/selection/RT シェーディング/メッシュレット SW・HW ラスタ/VisBuffer リゾルブ)が
// **この 1 デコードを共有**する。フォーマットを変えるときは、ここと C++ の MeshVertexPack
// (PackMeshVertex/WriteMeshVertexHeader)だけを一致させれば全経路へ伝播する。
//
// **凍結契約**: このフォーマットは cook 済みマテリアル resolve DXIL も読む。MaterialCooker の
// CacheStamp はモジュール内容ハッシュを含む(v8)ため、このファイルの変更で自動的に全マテリアルが
// 再 cook される(手動 bump は不要)。
//
// v4(接線追加・16B 不変): 頂点 = position 3×16bit(0..6)+ **tangent frame uint16(6..8)** /
// normal oct-snorm16×2(8..12)/ uv half2(12..16)。
//   - tangent frame = MikkTSpace 接線を「量子化法線周りの回転角 15bit(1..32767 = [0,2π))+
//     handedness 1bit(bit15)」で符号化(C++ EncodeTangentFrame と対称)。**0 = 接線なし**
//     (UV 無し cook/スキニング出力)で、マテリアルは cotangent frame へフォールバックする。
//   - 基準基底はデコード済み法線から BuildNormalBasis で作る(CPU/GPU で同一の決定的 ONB)。
// **位置は世界格子の量子化**:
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

// 八面体法線(snorm16)の encode/decode と SignNotZero は Core.Normal が正典。既存の消費者
// (DecodeOctNormalSnorm16 を本モジュール経由で見ていたパス)のため __exported で再公開する。
__exported import ZnShaders.Core.Normal;
import ZnShaders.Core.Math;     // TWO_PI
import ZnShaders.Core.Sampling; // BuildOrthonormalBasis

public static const uint kMeshVertexStrideBytes = 16;
public static const uint kMeshVertexHeaderBytes = 32; // float3 bias + float step + 16B 予約
// ヘッダ +20 = 追加の頂点属性ストリームの byte offset(バッファ先頭から。0 = 無し)/ +24 = そのビット。
// ストリームは頂点 index 並列 8B = 色 RGBA8 UNORM + UV1 half2(C++ PackMeshVertexAttributes と対称。VertexColorUv1.md §2.2)。
public static const uint kMeshVertexHeaderAttributeOffset = 20;
public static const uint kMeshVertexAttributeStrideBytes = 8;
public static const uint kMeshVertexAttributeColor0 = 1u; // C++ kMeshVertexAttributeColor0
public static const uint kMeshVertexAttributeUv1 = 2u;    // C++ kMeshVertexAttributeUv1

public struct MeshVertex
{
    public float3 position;
    public float3 normal;
    public float2 uv;
    // MikkTSpace 接線(xyz)+ handedness(w = ±1。bitangent = w · cross(normal, tangent))。
    // w == 0 = 接線なし(cotangent frame フォールバック)。
    public float4 tangent;
};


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

// **純関数(CPU 単体テスト対象)**: 法線から決定的な接平面基底を作る(C++ BuildNormalBasis と同値)。
// [Duff et al. 2017] "Building an Orthonormal Basis, Revisited" の branchless ONB。
public void BuildNormalBasis(float3 n, out float3 b1, out float3 b2)
{
    BuildOrthonormalBasis(n, b1, b2); // Core.Sampling の Duff ONB(同一式)
}

// **純関数(CPU 単体テスト対象)**: 接線フレーム 16bit(offset 6 の pad)→ 接線 xyz + handedness w。
// C++ EncodeTangentFrame と対称: 下位 15bit q ∈ [1,32767] が法線周りの回転角 [0,2π)、bit15 = handedness。
// q == 0 は「接線なし」= w 0 を返す(消費側は cotangent frame へフォールバック)。
public float4 DecodeTangentFrame(uint packedTangent, float3 normal)
{
    const uint q = packedTangent & 0x7FFFu;
    if (q == 0)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float angle = (float(q) - 1.0) * (TWO_PI / 32766.0);
    float3 b1, b2;
    BuildNormalBasis(normal, b1, b2);
    const float3 tangent = b1 * cos(angle) + b2 * sin(angle);
    const float sign = (packedTangent & 0x8000u) != 0 ? -1.0 : 1.0;
    return float4(tangent, sign);
}

// ---- 位置の量子化(C++ PackMeshVertex と対称。s = round((p - bias)/step)、範囲は int16)。 ----
// Raw 版は clamp 前の値を返す = 呼び出し側が範囲超過を検出したいとき(コンピュートスキニングの overflow counter)。
public float3 QuantizeMeshVertexPositionRaw(float3 position, float3 bias, float step)
{
    return round((position - bias) / step);
}

public bool MeshVertexQuantizedOverflows(float3 sRaw)
{
    return any(sRaw < -32768.0) || any(sRaw > 32767.0);
}

public int3 ClampMeshVertexQuantized(float3 sRaw)
{
    return int3(clamp(sRaw, -32768.0, 32767.0));
}

public int3 QuantizeMeshVertexPosition(float3 position, float3 bias, float step)
{
    return ClampMeshVertexQuantized(QuantizeMeshVertexPositionRaw(position, bias, step));
}

// ---- 16B パック(レイアウト契約: int16 pos.xy @0 / int16 pos.z + u16 tangentFrame @4 / oct normal @8 / half2 uv @12)。 ----
public uint PackMeshVertexUv(float2 uv)
{
    return f32tof16(uv.x) | (f32tof16(uv.y) << 16);
}

public uint4 PackMeshVertexWords(int3 s, uint packedNormal, uint tangentFrame, uint packedUv)
{
    const uint packedXY = (uint(s.x) & 0xFFFFu) | (uint(s.y) << 16);
    const uint packedZT = (uint(s.z) & 0xFFFFu) | (tangentFrame << 16);
    return uint4(packedXY, packedZT, packedNormal, packedUv);
}

// 頂点 1 個を dst の頂点配列へ書く(ヘッダ 32B は呼び出し側/CPU が別途書く)。
public void StoreMeshVertexWords(RWByteAddressBuffer dst, uint vertexIndex, uint4 words)
{
    dst.Store4(kMeshVertexHeaderBytes + vertexIndex * kMeshVertexStrideBytes, words);
}

// **エンコード**(GPU 生成頂点 = 地形ノード/将来の手続きジオメトリ用)。EncodeOctNormalSnorm16 は
// Core.Normal(デコードと同居 = 単一真実)。EncodeTangentFrame は C++ MeshVertexPack.h と対称(同じ丸め・同じ基底)。
// 接線(xyz + handedness w=±1)→ 15bit 回転角 + bit15 handedness(0 = 接線なし)。
// 基準基底は **デコード済み(oct 量子化後)法線** から作る(C++ と同じ理由)。
public uint EncodeTangentFrame(uint packedNormal, float4 tangent)
{
    if (tangent.w == 0.0)
    {
        return 0;
    }
    const float3 n = DecodeOctNormalSnorm16(packedNormal);
    const float3 t = tangent.xyz - n * dot(n, tangent.xyz);
    if (dot(t, t) < 1e-12)
    {
        return 0;
    }
    float3 b1, b2;
    BuildNormalBasis(n, b1, b2);
    float angle = atan2(dot(t, b2), dot(t, b1));
    if (angle < 0.0)
    {
        angle += TWO_PI;
    }
    int q = int(round(angle * (32766.0 / TWO_PI))) + 1;
    if (q > 32767)
    {
        q = 1;
    }
    uint result = uint(q);
    if (tangent.w < 0.0)
    {
        result |= 0x8000u;
    }
    return result;
}

/** 追加の頂点属性(頂点カラー / UV1)。持たないメッシュ・属性は既定値(色 = 白 / UV1 = UV0)。 */
public struct MeshVertexAttributes
{
    public float4 color0; // リニア RGBA
    public float2 uv1;
};

// offsetBytes は LoadMeshVertex と同じ「頂点配列先頭からの byte offset」(index × kMeshVertexStrideBytes)。
// uv0 = その頂点の UV0(UV1 を持たないメッシュの UV1 の代わり)。追加属性を持たないメッシュはヘッダの Load 1 回だけ。
public MeshVertexAttributes LoadMeshVertexAttributes(ByteAddressBuffer vertices, uint offsetBytes, float2 uv0)
{
    MeshVertexAttributes attributes;
    attributes.color0 = float4(1.0, 1.0, 1.0, 1.0);
    attributes.uv1 = uv0;
    const uint2 header = vertices.Load2(kMeshVertexHeaderAttributeOffset); // {offset, flags}
    if (header.x == 0u)
    {
        return attributes;
    }
    const uint2 words = vertices.Load2(header.x + (offsetBytes / kMeshVertexStrideBytes) * kMeshVertexAttributeStrideBytes);
    if ((header.y & kMeshVertexAttributeColor0) != 0u)
    {
        attributes.color0 = float4(float(words.x & 0xFFu), float((words.x >> 8) & 0xFFu),
            float((words.x >> 16) & 0xFFu), float(words.x >> 24)) / 255.0;
    }
    if ((header.y & kMeshVertexAttributeUv1) != 0u)
    {
        attributes.uv1 = float2(f16tof32(words.y & 0xFFFFu), f16tof32(words.y >> 16));
    }
    return attributes;
}

// 全属性(リゾルブ/レガシー材/RT シェーディング)。位置=格子量子化、法線=oct-snorm16、UV=half、
// 接線=法線周り回転角(16B を Load4 一発で読む)。
public MeshVertex LoadMeshVertex(ByteAddressBuffer vertices, uint offsetBytes)
{
    MeshVertex v;
    const float3 bias = asfloat(vertices.Load3(0));
    const float step = asfloat(vertices.Load(12));
    const uint4 words = vertices.Load4(kMeshVertexHeaderBytes + offsetBytes);
    const int3 s = int3(
        int(words.x << 16) >> 16,   // x = word0 下位 16bit(符号拡張)
        asint(words.x) >> 16,       // y = word0 上位 16bit
        int(words.y << 16) >> 16);  // z = word1 下位 16bit(上位は接線フレーム)
    v.position = DequantizeMeshVertexPosition(s, bias, step);
    v.normal = DecodeOctNormalSnorm16(words.z);
    v.uv = float2(f16tof32(words.w & 0xFFFF), f16tof32(words.w >> 16));
    v.tangent = DecodeTangentFrame(words.y >> 16, v.normal);
    return v;
}

/**
* index バッファ(raw)の i 番目。indexIs16bit != 0 は 16bit index(2 個ずつ 4B に詰まる)。offsetBytes = バッファ内の先頭。
* レイトレーシングのヒット(パストレーサ・プローブ焼き)とデバッグ表示が共有する。
*/
public uint LoadMeshIndex(ByteAddressBuffer indices, uint offsetBytes, uint indexIs16bit, uint i)
{
    if (indexIs16bit != 0)
    {
        const uint byteAddress = offsetBytes + i * 2;
        const uint word = indices.Load(byteAddress & ~3u);
        return ((byteAddress & 2u) != 0) ? (word >> 16) : (word & 0xFFFF);
    }
    return indices.Load(offsetBytes + i * 4);
}
