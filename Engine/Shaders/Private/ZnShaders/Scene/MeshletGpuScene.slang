// メッシュレット GPU シーンの共有データ契約(カリング / HW ラスタ / SW ラスタが共有)。
// インスタンスレコード(128B)・メッシュレットヘッダ(32B)・可視リスト・前フレーム transform の
// レイアウトとローダをここに一元化する(3 シェーダへの重複定義はレイアウト変更時の取りこぼし源)。
//
// **凍結契約に注意**: MeshletInstanceRecord(128B)と可視リスト {instanceIndex, meshletIndex} は
// cook 済みマテリアルの resolve DXIL(ZnShaders.Shading.VisBufferResolve を焼き込んだもの)とも共有する。
// レイアウトを変える場合は MaterialCooker の CacheStamp を必ず上げること。
// VisBufferResolve / VisBufferResolveQuad も本モジュールのローダで読む(オフセットを手書きしない)。
module "ZnShaders.Scene.MeshletGpuScene";

// メッシュレットの上限(cook 側 ZnMeshCook/RenderMesh.h の kMeshletMax* と一致する契約)。
// 128v/128t(cook 側 RenderMesh.h と一致)。三角形 index は payload の 7bit(0..127)にちょうど収まる。
// 旧 cook(64v/124t)は上限以下なのでそのまま描ける(counts はヘッダ実値を読む)。
public static const uint kMeshletMaxVertices = 128;
public static const uint kMeshletMaxTriangles = 128;

// 可視リストの空きスロットマーカー(meshletIndex 側。instanceIndex 側の形式は凍結契約なので変えない)。
public static const uint kEmptyMeshlet = 0xFFFFFFFF;

// バッファストライド(C++ 側 static_assert / 生成レイアウトと一致)。
public static const uint kMeshletInstanceStrideBytes = 128; // MeshletInstanceGpu
public static const uint kMeshletPrevTransformStrideBytes = 80; // MeshletInstancePrevGpu
public static const uint kMeshletStrideBytes = 32;   // StaticMeshMeshlet
public static const uint kMeshletLodStrideBytes = 12; // StaticMeshMeshletLod
public static const uint kMeshletCullInfoStrideBytes = 48; // MeshletCullInfo(クラスタ LOD DAG)
public static const uint kMeshletVertexStrideBytes = 32; // StaticMeshVertex

// **Dispatch 次元の 65535 上限対策**: グループ数を 2D にタイル化する(x = 最大 kDispatchTileWidth・
// y = 残り)。フラット index = groupId.y * kDispatchTileWidth + groupId.x(端数は範囲ガード)。
// C++ 側 MeshletCullPass.h の kMeshletDispatchTileWidth と一致させること。
// 出典: Microsoft D3D12 Mesh Shader 仕様(DispatchMesh の各次元 < 64K・x*y*z <= 2^22)+
// D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION = 65535(compute も同上限)。
public static const uint kDispatchTileWidth = 4096;

/** 2D タイル化 dispatch のフラットグループ index。 */
public uint FlatTiledGroupIndex(uint3 groupId)
{
    return groupId.y * kDispatchTileWidth + groupId.x;
}

/**
* メッシュレット GPU 駆動のインスタンスレコード(128B・C++ MeshletInstanceGpu と 1:1)。
* model は Matrix44f のカラムメジャーそのまま(列の線形結合で変換する)。
*/
public struct MeshletInstanceRecord
{
    public float4 column0; // model の列(Matrix44f はカラムメジャー)
    public float4 column1;
    public float4 column2;
    public float4 column3;
    public float4 boundsCenterRadius; // ローカル球
    public float maxScale;            // 列の最大長(球半径のワールド換算)
    public uint lodCount;
    public uint flags;                // bit0 = 非一様スケール / bit1 = ミラー(負の行列式)
    uint meshletBufferSrv;            // モジュール外からは MeshletData*() で引く(下)
    public uint lodsOffsetBytes;
    public uint verticesOffsetBytes;
    public uint trianglesOffsetBytes;
    uint vertexBufferSrv;             // モジュール外からは Vertices*() で引く(下)
    public uint cullInfoOffsetBytes;  // byte 84: クラスタ LOD DAG(0 = DAG 無し = 従来 LOD 選択)
    public uint totalMeshletCount;    // byte 88: 全クラスタ数(DAG cut 時に [0,total) を予約)
    public uint pickingId;            // byte 92: GPU ピッキング ID(0 = 対象外。抽出 CS が payload から直引き)
    public uint slotTableOffset;      // byte 124: スロットテーブル(要素 index)。materialSlot を足して引く

    // ---- 資源の参照(bindless)。一様性は**ここで**決める(使う側で素の index をキャストさせない = 欄は非公開)。 ----
    // MeshletData() / Vertices(): スレッド・画素ごとにインスタンスが違う所(VisBuffer リゾルブ・インスタンス/メッシュレット
    //   カリング・デバッグ表示)。nonuniform 付き。迷ったらこちら(一様な値に付けても結果は同じ)。
    // *GroupUniform(): スレッドグループ = 1 メッシュレット(= 1 インスタンス)で値が揃う所(メッシュシェーダ・SW ラスタ・
    //   velocity)。nonuniform を付けない。同じ関数で両方を使わない(ビルド時の DXIL 検査 DxilNonUniformCheck が印の混在を拒否する)。
    public ByteAddressBuffer MeshletData() { return nonuniform((DescriptorHandle<ByteAddressBuffer>)meshletBufferSrv); }
    public ByteAddressBuffer Vertices() { return nonuniform((DescriptorHandle<ByteAddressBuffer>)vertexBufferSrv); }
    public ByteAddressBuffer MeshletDataGroupUniform() { return (DescriptorHandle<ByteAddressBuffer>)meshletBufferSrv; }
    public ByteAddressBuffer VerticesGroupUniform() { return (DescriptorHandle<ByteAddressBuffer>)vertexBufferSrv; }
};

// インスタンスフラグ(MeshletScene.cpp が設定)。
public static const uint kMeshletInstanceFlagNonUniformScale = 0x1; // コーン軸が歪む = コーン判定を省略
public static const uint kMeshletInstanceFlagMirrored = 0x2;        // 巻き順反転 = コーン省略+ラスタが index 入替
public static const uint kMeshletInstanceFlagMoved = 0x4;           // 今フレーム transform が変化(velocity 対象)
// スキン(変形): cooked meshlet 球/cone はバインドポーズ由来で嘘になる。per-meshlet 球判定は
// インスタンス球(swept・毎フレーム更新)で代用し、cone は省略する。
public static const uint kMeshletInstanceFlagSkinned = 0x8;
// Masked スロットを含むインスタンス。シャドウビューのカリングが excludeFlagsMask で除外する
// (影はレガシー経路が対で描く。メインビューは除外しない = マスクラスタが描く)。
public static const uint kMeshletInstanceFlagHasMasked = 0x10;
// 植生の風(Foliage.md M4): 頂点バッファに植生ストリームを持つメッシュ。全消費者が ApplyFoliageWind で同じ変位を
// 評価する(HW/SW ラスタ・リゾルブ・影・velocity)。毎フレーム頂点が動く = 常に moved(bit2)。
public static const uint kMeshletInstanceFlagFoliageWind = 0x20;
// 0x40 / 0x80 は FoliageImpostor.slang(インポスタ / フェード反転)、bit 8..15 は距離フェード・bit 16..31 は風のスケール
// (FoliageFade.slang。GPU 生成の範囲が使う)= **フラグに空きビットは無い**。ページ化メッシュ(Docs/Design/MeshStreaming.md §5.3)の
// 判定はフラグではなく、カリング情報の直後のストリーミングヘッダ(flags bit0)で行う(MeshletCull.slang の IsPagedMesh)。

public MeshletInstanceRecord LoadMeshletInstance(uint instancesSrv, uint index)
{
    ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)instancesSrv;
    const uint base = index * kMeshletInstanceStrideBytes;
    MeshletInstanceRecord record;
    record.column0 = asfloat(instances.Load4(base + 0));
    record.column1 = asfloat(instances.Load4(base + 16));
    record.column2 = asfloat(instances.Load4(base + 32));
    record.column3 = asfloat(instances.Load4(base + 48));
    record.boundsCenterRadius = asfloat(instances.Load4(base + 64));
    record.maxScale = asfloat(instances.Load(base + 80));
    record.cullInfoOffsetBytes = instances.Load(base + 84);
    record.totalMeshletCount = instances.Load(base + 88);
    record.pickingId = instances.Load(base + 92);
    const uint4 misc0 = instances.Load4(base + 96);
    record.vertexBufferSrv = misc0.x;
    record.meshletBufferSrv = misc0.y;
    record.lodCount = misc0.z;
    record.flags = misc0.w;
    const uint4 misc1 = instances.Load4(base + 112);
    record.lodsOffsetBytes = misc1.x;
    record.verticesOffsetBytes = misc1.y;
    record.trianglesOffsetBytes = misc1.z;
    record.slotTableOffset = misc1.w;
    return record;
}

public float3 TransformPoint(MeshletInstanceRecord instance, float3 p)
{
    return instance.column0.xyz * p.x + instance.column1.xyz * p.y + instance.column2.xyz * p.z
        + instance.column3.xyz;
}

public float3 TransformDirection(MeshletInstanceRecord instance, float3 d)
{
    return instance.column0.xyz * d.x + instance.column1.xyz * d.y + instance.column2.xyz * d.z;
}

/**
* 前フレームの transform(80B/instance の並列配列。MeshletScene が prevTransform から充填)。
* occlusion は「前フレーム HZB × 前フレーム行列 × **前フレーム位置**」で判定する(動体対応)。
* 出典: 二相オクルージョンカリングの原典 [Haar & Aaltonen 2015] "GPU-Driven Rendering Pipelines"
* (SIGGRAPH)。相1を完全に前フレーム空間で閉じるのが非投機的にする要。
*/
public struct MeshletPrevTransform
{
    public float4 column0;
    public float4 column1;
    public float4 column2;
    public float4 column3;
    public float maxScale;
    public uint prevVertexBufferSrv; // byte 68: スキンの前フレーム頂点バッファ(0 = 非スキン)
};

public MeshletPrevTransform LoadMeshletPrevTransform(uint prevInstancesSrv, uint index)
{
    ByteAddressBuffer prev = (DescriptorHandle<ByteAddressBuffer>)prevInstancesSrv;
    const uint base = index * kMeshletPrevTransformStrideBytes;
    MeshletPrevTransform t;
    t.column0 = asfloat(prev.Load4(base + 0));
    t.column1 = asfloat(prev.Load4(base + 16));
    t.column2 = asfloat(prev.Load4(base + 32));
    t.column3 = asfloat(prev.Load4(base + 48));
    t.maxScale = asfloat(prev.Load(base + 64));
    t.prevVertexBufferSrv = prev.Load(base + 68);
    return t;
}

public float3 TransformPointPrev(MeshletPrevTransform t, float3 p)
{
    return t.column0.xyz * p.x + t.column1.xyz * p.y + t.column2.xyz * p.z + t.column3.xyz;
}

/** メッシュレットヘッダ(32B)の bounds 部(ローカル球 center.xyz + radius)。 */
public float4 LoadMeshletBoundsLocal(ByteAddressBuffer meshletData, uint meshletIndex)
{
    return asfloat(meshletData.Load4(meshletIndex * kMeshletStrideBytes));
}

/** メッシュレットヘッダ(32B)の後半 {coneAxisCutoff, vertexOffset, triangleOffset, counts}。 */
public uint4 LoadMeshletHeader(ByteAddressBuffer meshletData, uint meshletIndex)
{
    return meshletData.Load4(meshletIndex * kMeshletStrideBytes + 16);
}

// counts フィールドのデコード(vertexCount | triCount<<8 | materialSlot<<16)。
public uint MeshletVertexCount(uint4 header) { return header.w & 0xFF; }
public uint MeshletTriangleCount(uint4 header) { return (header.w >> 8) & 0xFF; }
public uint MeshletMaterialSlot(uint4 header) { return header.w >> 16; }

/**
* スロットテーブル(8B/要素 {paramOffset, bucketWord}・C++ MeshletScene::SlotGpu と 1:1)の読み。
* bucketWord(C++ MeshletScene::PackSlotBucketWord と対で変更すること):
*   bit 0..23 = リゾルブ/マスクラスタ共用のマテリアルバケット index
*   bit 24    = masked / bit 25 = TwoSided(バケットの性質をスロットに焼く = バケット数に上限なし)
*   全体 0xFFFFFFFF = 未使用番兵
*/
public static const uint kMeshletSlotBucketIndexMask = 0x00FFFFFFu;
public static const uint kMeshletSlotBucketMasked = 1u << 24;
public static const uint kMeshletSlotBucketTwoSided = 1u << 25;
public static const uint kMeshletSlotBucketUnused = 0xFFFFFFFFu;

/** バケット語 → バケット index(番兵は 0xFFFFFF = どのバケットとも一致しない)。 */
public uint MeshletSlotBucket(uint bucketWord)
{
    return bucketWord & kMeshletSlotBucketIndexMask;
}

/** バケット語のフラグ判定(番兵は全ビットが立って見えるので先に除く)。 */
public bool MeshletSlotBucketHasFlag(uint bucketWord, uint flag)
{
    return bucketWord != kMeshletSlotBucketUnused && (bucketWord & flag) != 0;
}

public uint2 LoadMeshletSlotRecord(uint slotsSrv, uint slotTableOffset, uint materialSlot)
{
    ByteAddressBuffer slots = (DescriptorHandle<ByteAddressBuffer>)slotsSrv;
    return slots.Load2((slotTableOffset + materialSlot) * 8);
}

/**
* このメッシュレットのマテリアルスロットのバケット語に flag が立っているか(masked / TwoSided 共用)。
* sceneHasFlag = シーンにそのフラグのバケットが 1 つでもあるか(0 ならスロットを読まずに false =
* コンテンツが無い限り追加コストは無い)。
*/
public bool MeshletSlotHasBucketFlag(
    uint slotsSrv, MeshletInstanceRecord instance, uint4 header, uint sceneHasFlag, uint flag)
{
    if (sceneHasFlag == 0)
    {
        return false;
    }
    const uint bucketWord = LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset, MeshletMaterialSlot(header)).y;
    return MeshletSlotBucketHasFlag(bucketWord, flag);
}

/** masked スロットか(opaque ラスタはスキップ・SW/hybrid は HW へ強制)。 */
public bool MeshletSlotIsMasked(uint slotsSrv, MeshletInstanceRecord instance, uint4 header, uint sceneHasMasked)
{
    return MeshletSlotHasBucketFlag(slotsSrv, instance, header, sceneHasMasked, kMeshletSlotBucketMasked);
}

/** TwoSided スロットか(Foliage.md M1。HW は cull None の別 dispatch・SW は背面を巻き順反転)。 */
public bool MeshletSlotIsTwoSided(uint slotsSrv, MeshletInstanceRecord instance, uint4 header, uint sceneHasTwoSided)
{
    return MeshletSlotHasBucketFlag(slotsSrv, instance, header, sceneHasTwoSided, kMeshletSlotBucketTwoSided);
}

/** meshlet ローカル三角形(u8 × 3 パック)のデコード。mirrored は巻き順反転の補正(i1↔i2 入替)。 */
public uint3 LoadMeshletTriangle(
    ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, uint triangleIndex, bool mirrored)
{
    const uint packed = meshletData.Load(trianglesOffsetBytes + (header.z + triangleIndex) * 4);
    const uint i0 = packed & 0xFF;
    const uint i1 = (packed >> 8) & 0xFF;
    const uint i2 = (packed >> 16) & 0xFF;
    return mirrored ? uint3(i0, i2, i1) : uint3(i0, i1, i2);
}

/** meshlet ローカル頂点 index → グローバル頂点 index。 */
public uint LoadMeshletGlobalVertex(
    ByteAddressBuffer meshletData, uint verticesOffsetBytes, uint4 header, uint localVertex)
{
    return meshletData.Load(verticesOffsetBytes + (header.y + localVertex) * 4);
}

/** 可視リストのスロット読み {instanceIndex, meshletIndex}(meshletIndex == kEmptyMeshlet = 空き)。 */
public uint2 LoadVisibleListEntry(uint visibleListSrv, uint slot)
{
    ByteAddressBuffer visibleList = (DescriptorHandle<ByteAddressBuffer>)visibleListSrv;
    return visibleList.Load2(slot * 8);
}

/** ハイブリッド分類(カリングが1回だけ書いた slotClass)の読み。1 = SW 担当。 */
public bool MeshletSlotIsSw(uint slotClassSrv, uint slot)
{
    ByteAddressBuffer slotClass = (DescriptorHandle<ByteAddressBuffer>)slotClassSrv;
    return slotClass.Load(slot * 4) == 1u;
}
