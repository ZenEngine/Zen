module "ZnShaders.Scene.RayTracing";

// インライン RayQuery の共通部(正典)。シーンの TLAS とヒットシェーディングテーブル(C++ RayTracingScene)を使う
// パス(PathTracer / ProbeBake / DebugView)は、トレースをここの RtTraceClosest / RtTraceOcclusion で行い、
// ヒットのベースカラーを RtEvaluateBaseColor で読む。
//
// アルファテスト(Masked マテリアル): RayTracingScene は BLAS のジオメトリを非不透明で作り、マスクのサブメッシュを
// 含まないインスタンスにだけ TLAS の ForceOpaque を付ける(ハードウェアで確定 = 候補は返らない)。マスクを含む
// インスタンスの三角形は候補としてここへ返り、テーブルの materialFlags bit1 が立ったものだけアルファテストする
// (それ以外の候補はそのまま確定)。生成マテリアルのマスク式はレイでは実行できないので、cook が式の形を解析して
// 記録した所在(テクスチャ × 動的係数 × 定数)をマテリアルのパラメータブロックから読み、>= しきい値で判定する
// (Docs/Design/RayTracing.md §2.1)。ベースカラーも同じ所在の形で読む。
//
// テーブル 1 エントリ(80B。C++ RayTracingScene::ShadeEntry と一致):
//   +0 vertexBufferSrv, +4 vertexOffsetBytes, +8 indexBufferSrv, +12 indexOffsetBytes,
//   +16 indexIs16bit, +20 materialParamOffset, +24 materialFlags, +28 clipValueRef,
//   +32 opacityTextureRef, +36 opacityFactorRef, +40 opacityConstant(float),
//   +44 baseColorTextureRef, +48 baseColorFactorRef, +52 baseColorConstant(float3),
//   +64 bakedBaseSrv, +68 bakedEmissiveSrv, +72 bakedRoughMetalSrv, +76 予約(焼いた面。kRtMaterialBaked のときだけ有効)
// *Ref はパラメータブロック先頭(materialParamOffset)からのバイトオフセット(0xFFFFFFFF = 無し)。
// テクスチャ参照欄の値は u32(0xFFFFFFFF = テクスチャ無し = 項は 1、それ以外は下位 24bit = SRV。上位 8bit は動的サンプラ)。

import ZnShaders.Scene.MeshVertex;
import ZnShaders.Scene.TextureStreaming;

public static const uint kRtShadeEntryBytes = 80;
public static const uint kRtInvalidIndex = 0xFFFFFFFF;
/** materialFlags bit0: ブロックが既定マテリアルレイアウト(GpuMaterial 32B。粗さ +16 / 金属度 +20)。 */
public static const uint kRtMaterialDefaultLayout = 1u << 0;
/** materialFlags bit6: 肌(サブサーフェス)。bit16..23 = プロファイルの枠番号(シーンの表)。 */
public static const uint kRtMaterialSubsurface = 1u << 6;
public static const uint kRtMaterialSubsurfaceSlotShift = 16;
/** materialFlags bit1: マスクの候補をアルファテストする(Masked で、マスクとしきい値の所在が分かっている)。 */
public static const uint kRtMaterialAlphaTested = 1u << 1;
/** materialFlags bit2: ベースカラーの所在が分かっている(無ければ灰)。 */
public static const uint kRtMaterialBaseColorValid = 1u << 2;
/** materialFlags bit3: ベースカラーの動的係数は rgb(無ければスカラを rgb へブロードキャスト)。 */
public static const uint kRtMaterialBaseColorFactorRgb = 1u << 3;
/** materialFlags bit4 / bit5: マスク / ベースカラーのテクスチャを UV1 で読む。 */
public static const uint kRtMaterialOpacityUv1 = 1u << 4;
public static const uint kRtMaterialBaseColorUv1 = 1u << 5;
/** materialFlags bit7: 両面マテリアル(布・葉)。裏面ヒットも表として扱う(RtHitIsInsideGeometry)。 */
public static const uint kRtMaterialTwoSided = 1u << 7;
// materialFlags bit10: マテリアルのヒット面を焼いたテクスチャがある(Docs/Design/RtSurfaceBake.md §3.6。C++ kShadeFlagBaked)。
// ベースカラー・発光・粗さ・金属・マスクを所在の解析ではなく焼いた面から読む。bit11: 焼いた面を UV1 で引く。
public static const uint kRtMaterialBaked = 1u << 10;
public static const uint kRtMaterialBakedUv1 = 1u << 11;
// materialFlags bit12: 半透明。レイは素通りする(C++ kShadeFlagTranslucent。ラスタでも影を落とさず G-Buffer に載らないのと揃える)。
public static const uint kRtMaterialTranslucent = 1u << 12;
// materialFlags bit13: マスクにヒット点の頂点カラーの a を掛ける / bit14: ベースカラーに頂点カラーの rgb を掛ける(所在の解析が頂点カラーを
// 乗算の項として見つけた = glTF の取り込みの COLOR_0。C++ kShadeFlagOpacityVertexColor / kShadeFlagBaseColorVertexColor)。
// 焼いた面は頂点カラー = 1 で焼くので、bit13 のマスクは焼いた A.a ではなく所在の式で判定し、bit14 は焼いたベースカラーにも掛ける。
public static const uint kRtMaterialOpacityVertexColor = 1u << 13;
public static const uint kRtMaterialBaseColorVertexColor = 1u << 14;
/** materialFlags bit8..9: マスクのテクスチャの成分。 */
public static const uint kRtOpacityChannelShift = 8u;
/** 所在の無いときのベースカラー。 */
public static const float3 kRtFallbackBaseColor = float3(0.5, 0.5, 0.5);

/**
* ヒットシェーディングテーブルの所在(raw SRV + トランジェント内の先頭オフセット)と、所在の読み先の
* 共有マテリアルパラメータバッファ(raw SRV。パスが DeclareMaterialBufferRead で宣言した index。無効 = 所在を読まない)。
*/
public struct RtShadeTable
{
    public uint srvIndex;
    public uint offsetBytes;
    public uint materialParamsSrv;
};

public struct RtShadeEntry
{
    uint vertexBufferSrv;             // モジュール外からは Vertices() で引く(下)
    public uint vertexOffsetBytes;
    uint indexBufferSrv;              // モジュール外からは Indices() で引く(下)
    public uint indexOffsetBytes;
    public uint indexIs16bit;
    public uint materialParamOffset;
    public uint materialFlags;
    public uint clipValueRef;
    public uint opacityTextureRef;
    public uint opacityFactorRef;
    public float opacityConstant;
    public uint baseColorTextureRef;
    public uint baseColorFactorRef;
    public float3 baseColorConstant;
    uint bakedBaseSrv;       // 焼いた面 A(リニアのベースカラー + 不透明度)。モジュール外からは Baked*() で引く
    uint bakedEmissiveSrv;   // B(発光)
    uint bakedRoughMetalSrv; // C(粗さ・金属・AO)

    // 資源の参照(bindless)。エントリはヒットごと = レーン間で一様でないので常に nonuniform(使う側で素の index を
    // キャストさせない = 欄は非公開)。
    public ByteAddressBuffer Vertices() { return nonuniform((DescriptorHandle<ByteAddressBuffer>)vertexBufferSrv); }
    public ByteAddressBuffer Indices() { return nonuniform((DescriptorHandle<ByteAddressBuffer>)indexBufferSrv); }
    public Texture2D<float4> BakedBase() { return nonuniform((DescriptorHandle<Texture2D<float4>>)bakedBaseSrv); }
    public Texture2D<float4> BakedEmissive() { return nonuniform((DescriptorHandle<Texture2D<float4>>)bakedEmissiveSrv); }
    public Texture2D<float4> BakedRoughMetal() { return nonuniform((DescriptorHandle<Texture2D<float4>>)bakedRoughMetalSrv); }
};

/** entryIndex = InstanceID + GeometryIndex。 */
public RtShadeEntry LoadRtShadeEntry(RtShadeTable table, uint entryIndex)
{
    DescriptorHandle<ByteAddressBuffer> tableHandle = (DescriptorHandle<ByteAddressBuffer>)table.srvIndex;
    ByteAddressBuffer buffer = tableHandle;
    const uint offset = table.offsetBytes + entryIndex * kRtShadeEntryBytes;
    const uint4 a = buffer.Load4(offset);
    const uint4 b = buffer.Load4(offset + 16);
    const uint4 c = buffer.Load4(offset + 32);
    const uint4 d = buffer.Load4(offset + 48);
    RtShadeEntry e;
    e.vertexBufferSrv = a.x;
    e.vertexOffsetBytes = a.y;
    e.indexBufferSrv = a.z;
    e.indexOffsetBytes = a.w;
    e.indexIs16bit = b.x;
    e.materialParamOffset = b.y;
    e.materialFlags = b.z;
    e.clipValueRef = b.w;
    e.opacityTextureRef = c.x;
    e.opacityFactorRef = c.y;
    e.opacityConstant = asfloat(c.z);
    e.baseColorTextureRef = c.w;
    e.baseColorFactorRef = d.x;
    e.baseColorConstant = asfloat(d.yzw);
    const uint4 baked = buffer.Load4(offset + 64);
    e.bakedBaseSrv = baked.x;
    e.bakedEmissiveSrv = baked.y;
    e.bakedRoughMetalSrv = baked.z;
    return e;
}

/** ヒット三角形の UV(重心補間)。 */
public float2 LoadRtTriangleUv(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics)
{
    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();
    const uint i0 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 0);
    const uint i1 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 1);
    const uint i2 = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + 2);
    const float2 uv0 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i0 * kMeshVertexStrideBytes).uv;
    const float2 uv1 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i1 * kMeshVertexStrideBytes).uv;
    const float2 uv2 = LoadMeshVertex(vertices, entry.vertexOffsetBytes + i2 * kMeshVertexStrideBytes).uv;
    const float w = 1.0 - barycentrics.x - barycentrics.y;
    return uv0 * w + uv1 * barycentrics.x + uv2 * barycentrics.y;
}

/** ヒット三角形の UV1(重心補間。UV1 を持たないメッシュは UV0)。所在が UV1 を読むときだけ呼ぶ。 */
public float2 LoadRtTriangleUv1(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics)
{
    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();
    float2 uvs[3];
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint index = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + corner);
        const uint offset = entry.vertexOffsetBytes + index * kMeshVertexStrideBytes;
        uvs[corner] = LoadMeshVertexAttributes(vertices, offset, LoadMeshVertex(vertices, offset).uv).uv1;
    }
    const float w = 1.0 - barycentrics.x - barycentrics.y;
    return uvs[0] * w + uvs[1] * barycentrics.x + uvs[2] * barycentrics.y;
}

/**
* レイからのテクスチャ読み(index はヒットごと = nonuniform)。lod を常駐している最も細かい mip でクランプする
* (テクスチャストリーミングの予約テクスチャは未マップの mip を読むと 0 = アルファ 0 / 黒になるため)。
*/
public float4 RtSampleTexture(uint textureSrv, SamplerState textureSampler, float2 uv, float lod)
{
    DescriptorHandle<Texture2D<float4>> handle = (DescriptorHandle<Texture2D<float4>>)textureSrv;
    Texture2D<float4> texture = nonuniform(handle);
    return texture.SampleLevel(textureSampler, uv, max(lod, LoadTextureMinMip(textureSrv)));
}

/**
* 所在のテクスチャ項(ref = パラメータブロック内のテクスチャ参照欄の位置)。欄が無い / 値が 0xFFFFFFFF は 1。
* 値の無効判定は下位 24bit へ落とす前に行う(上位 8bit は動的サンプラ。RT は固定サンプラで読む)。
*/
float4 RtSourceTexture(ByteAddressBuffer materials, uint blockOffset, uint ref, float2 uv, SamplerState textureSampler, float lod)
{
    if (ref == kRtInvalidIndex)
    {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    const uint packedRef = materials.Load(blockOffset + ref);
    if (packedRef == kRtInvalidIndex)
    {
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    return RtSampleTexture(packedRef & 0x00FFFFFFu, textureSampler, uv, lod);
}

/** ヒット三角形の頂点カラー(重心補間。リニア RGBA。頂点カラーを持たないメッシュは 1)。所在が頂点カラーを掛けるときだけ呼ぶ。 */
float4 LoadRtTriangleColor0(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics)
{
    ByteAddressBuffer vertices = entry.Vertices();
    ByteAddressBuffer indices = entry.Indices();
    float4 colors[3];
    for (uint corner = 0; corner < 3; ++corner)
    {
        const uint index = LoadMeshIndex(indices, entry.indexOffsetBytes, entry.indexIs16bit, primitiveIndex * 3 + corner);
        const uint offset = entry.vertexOffsetBytes + index * kMeshVertexStrideBytes;
        colors[corner] = LoadMeshVertexAttributes(vertices, offset, float2(0.0, 0.0)).color0;
    }
    const float w = 1.0 - barycentrics.x - barycentrics.y;
    return colors[0] * w + colors[1] * barycentrics.x + colors[2] * barycentrics.y;
}

/** 焼いた面を引く UV(kRtMaterialBakedUv1 なら UV1 を読み直す)。kRtMaterialBaked のエントリだけが呼ぶ。 */
float2 RtBakedUv(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics, float2 uv0)
{
    return (entry.materialFlags & kRtMaterialBakedUv1) != 0 ? LoadRtTriangleUv1(entry, primitiveIndex, barycentrics) : uv0;
}

/** ヒットが焼いた面を持つか(RtSurfaceBake.md)。持たなければ発光 0・粗さ / 金属は呼び出し側の既定。 */
public bool RtHasBakedSurface(RtShadeEntry entry)
{
    return (entry.materialFlags & kRtMaterialBaked) != 0;
}

/** 焼いた面の発光(シーンの放射輝度)。焼いていなければ 0。 */
public float3 RtEvaluateEmissive(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics, float2 uv0,
    SamplerState textureSampler, float lod)
{
    if (!RtHasBakedSurface(entry))
    {
        return float3(0.0, 0.0, 0.0);
    }
    const float2 uv = RtBakedUv(entry, primitiveIndex, barycentrics, uv0);
    return entry.BakedEmissive().SampleLevel(textureSampler, uv, lod).rgb;
}

/** 焼いた面の粗さ・金属(x, y)。焼いていなければ fallback をそのまま返す。 */
public float2 RtEvaluateRoughMetal(RtShadeEntry entry, uint primitiveIndex, float2 barycentrics, float2 uv0,
    SamplerState textureSampler, float lod, float2 fallback)
{
    if (!RtHasBakedSurface(entry))
    {
        return fallback;
    }
    const float2 uv = RtBakedUv(entry, primitiveIndex, barycentrics, uv0);
    return entry.BakedRoughMetal().SampleLevel(textureSampler, uv, lod).xy;
}

/**
* ヒットのベースカラー。焼いた面があればそれ(マテリアルの式を UV 空間で評価した値。RtSurfaceBake.md)、無ければ所在の解析
* (テクスチャ.rgb × 動的係数 × 定数)。uv0 = 呼び出し側で補間済みの UV0(UV1 を読むなら内部で読み直す)。
* どちらも無い・マテリアルバッファ無しは kRtFallbackBaseColor。
*/
public float3 RtEvaluateBaseColor(RtShadeTable table, RtShadeEntry entry, uint primitiveIndex, float2 barycentrics, float2 uv0,
    SamplerState textureSampler, float lod)
{
    if (RtHasBakedSurface(entry))
    {
        const float2 bakedUv = RtBakedUv(entry, primitiveIndex, barycentrics, uv0);
        const float3 baked = entry.BakedBase().SampleLevel(textureSampler, bakedUv, lod).rgb;
        return (entry.materialFlags & kRtMaterialBaseColorVertexColor) != 0
            ? baked * LoadRtTriangleColor0(entry, primitiveIndex, barycentrics).rgb : baked;
    }
    if ((entry.materialFlags & kRtMaterialBaseColorValid) == 0 || table.materialParamsSrv == kRtInvalidIndex)
    {
        return kRtFallbackBaseColor;
    }
    DescriptorHandle<ByteAddressBuffer> materialHandle = (DescriptorHandle<ByteAddressBuffer>)table.materialParamsSrv;
    ByteAddressBuffer materials = materialHandle;
    const float2 uv = (entry.materialFlags & kRtMaterialBaseColorUv1) != 0
        ? LoadRtTriangleUv1(entry, primitiveIndex, barycentrics) : uv0;
    float3 color = RtSourceTexture(materials, entry.materialParamOffset, entry.baseColorTextureRef, uv, textureSampler, lod).rgb;
    if (entry.baseColorFactorRef != kRtInvalidIndex)
    {
        const uint factorAddress = entry.materialParamOffset + entry.baseColorFactorRef;
        color *= (entry.materialFlags & kRtMaterialBaseColorFactorRgb) != 0
            ? asfloat(materials.Load3(factorAddress)) : asfloat(materials.Load(factorAddress)).xxx;
    }
    if ((entry.materialFlags & kRtMaterialBaseColorVertexColor) != 0)
    {
        color *= LoadRtTriangleColor0(entry, primitiveIndex, barycentrics).rgb;
    }
    return color * entry.baseColorConstant;
}

/** マスクの値(テクスチャの成分 × 動的係数 × 頂点カラーの a × 定数)。kRtMaterialAlphaTested のエントリだけが呼ぶ。 */
float RtEvaluateOpacity(ByteAddressBuffer materials, RtShadeEntry entry, uint primitiveIndex, float2 barycentrics, float2 uv0,
    SamplerState textureSampler)
{
    const float2 uv = (entry.materialFlags & kRtMaterialOpacityUv1) != 0
        ? LoadRtTriangleUv1(entry, primitiveIndex, barycentrics) : uv0;
    const float4 texel = RtSourceTexture(materials, entry.materialParamOffset, entry.opacityTextureRef, uv, textureSampler, 0.0);
    float opacity = texel[(entry.materialFlags >> kRtOpacityChannelShift) & 3u];
    if (entry.opacityFactorRef != kRtInvalidIndex)
    {
        opacity *= asfloat(materials.Load(entry.materialParamOffset + entry.opacityFactorRef));
    }
    if ((entry.materialFlags & kRtMaterialOpacityVertexColor) != 0)
    {
        opacity *= LoadRtTriangleColor0(entry, primitiveIndex, barycentrics).a;
    }
    return opacity * entry.opacityConstant;
}

/** 候補(非不透明三角形)を確定してよいか。アルファテストしないエントリ・マテリアルバッファ無しは常に確定。 */
public bool RtCandidatePassesAlphaTest(RtShadeTable table, uint entryIndex, uint primitiveIndex, float2 barycentrics,
    SamplerState textureSampler)
{
    const RtShadeEntry entry = LoadRtShadeEntry(table, entryIndex);
    if ((entry.materialFlags & kRtMaterialTranslucent) != 0)
    {
        return false; // 半透明は素通り
    }
    if ((entry.materialFlags & kRtMaterialAlphaTested) == 0)
    {
        return true;
    }
    // 焼いた A.a は頂点カラー = 1 で焼いた判定なので、マスクが頂点カラーを掛ける(bit13)ときは所在の式で判定する。
    const bool opacityNeedsVertexColor = (entry.materialFlags & kRtMaterialOpacityVertexColor) != 0
        && table.materialParamsSrv != kRtInvalidIndex;
    if (RtHasBakedSurface(entry) && !opacityNeedsVertexColor)
    {
        // 焼いた A.a = マスクの判定(alphaTestPasses)の 0/1。mip 0 を双線形で読み、半分で切る。
        const float2 bakedUv = RtBakedUv(entry, primitiveIndex, barycentrics, LoadRtTriangleUv(entry, primitiveIndex, barycentrics));
        return entry.BakedBase().SampleLevel(textureSampler, bakedUv, 0.0).a >= 0.5;
    }
    if (table.materialParamsSrv == kRtInvalidIndex)
    {
        return true;
    }
    DescriptorHandle<ByteAddressBuffer> materialHandle = (DescriptorHandle<ByteAddressBuffer>)table.materialParamsSrv;
    ByteAddressBuffer materials = materialHandle;
    const float2 uv0 = LoadRtTriangleUv(entry, primitiveIndex, barycentrics);
    const float clipValue = asfloat(materials.Load(entry.materialParamOffset + entry.clipValueRef));
    return RtEvaluateOpacity(materials, entry, primitiveIndex, barycentrics, uv0, textureSampler) >= clipValue;
}

/** 最近接ヒットの結果。hit=false のとき他の値は未定義。 */
public struct RtHit
{
    public bool hit;
    public uint instanceId;
    public uint geometryIndex;
    public uint primitiveIndex;
    public float2 barycentrics;
    public float t;
    public bool frontFace;
    public float3x4 objectToWorld;
    public float3x4 worldToObject;
};

/** 最近接ヒット(マスクの候補はアルファテストで採否を決める)。 */
public RtHit RtTraceClosest(RaytracingAccelerationStructure tlas, RayDesc ray, uint instanceMask, RtShadeTable table,
    SamplerState textureSampler)
{
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, instanceMask, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && RtCandidatePassesAlphaTest(table, query.CandidateInstanceID() + query.CandidateGeometryIndex(),
                query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(), textureSampler))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    RtHit result;
    result.hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
    result.instanceId = query.CommittedInstanceID();
    result.geometryIndex = query.CommittedGeometryIndex();
    result.primitiveIndex = query.CommittedPrimitiveIndex();
    result.barycentrics = query.CommittedTriangleBarycentrics();
    result.t = query.CommittedRayT();
    result.frontFace = query.CommittedTriangleFrontFace();
    result.objectToWorld = query.CommittedObjectToWorld3x4();
    result.worldToObject = query.CommittedWorldToObject3x4();
    return result;
}

/** 遮蔽の有無(最初に確定したヒットで打ち切る。マスクの候補はアルファテストで採否を決める)。 */
public bool RtTraceOcclusion(RaytracingAccelerationStructure tlas, RayDesc ray, uint instanceMask, RtShadeTable table,
    SamplerState textureSampler)
{
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(tlas, RAY_FLAG_NONE, instanceMask, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE
            && RtCandidatePassesAlphaTest(table, query.CandidateInstanceID() + query.CandidateGeometryIndex(),
                query.CandidatePrimitiveIndex(), query.CandidateTriangleBarycentrics(), textureSampler))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

/**
* ヒットが「ジオメトリの内側」か = 片面マテリアルの裏面(巻き順)に当たった。両面マテリアル(布・葉など薄い 1 枚の面)の裏面は
* 表として扱う(ラスタの両面描画と同じ定義)。GI プローブの「壁の中」判定(放射輝度 0・validity 減点・距離の短縮・位置補正の押し出し)は
* これで決める。巻き順だけで決めると、カーテンの裏に置いたプローブが真っ黒な「壁の中」になり、受光面に黒い楕円が出る。
*/
public bool RtHitIsInsideGeometry(RtShadeTable table, RtHit hit)
{
    if (!hit.hit || hit.frontFace)
    {
        return false;
    }
    const RtShadeEntry entry = LoadRtShadeEntry(table, hit.instanceId + hit.geometryIndex);
    return (entry.materialFlags & kRtMaterialTwoSided) == 0;
}
