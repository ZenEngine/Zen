// メッシュレット GPU シーンの共有データ契約(カリング / HW ラスタ / SW ラスタが共有)。
// インスタンスレコード(80B)・メッシュレコード(80B)・メッシュレットヘッダ(32B)・可視リスト・前フレーム transform の
// レイアウトとローダをここに一元化する(3 シェーダへの重複定義はレイアウト変更時の取りこぼし源)。
// インスタンスは個体の値(行列・ピッキング・フラグ・スロットテーブル)とメッシュレコードの番号だけを持ち、メッシュの値
// (境界・SRV・メッシュレットの位置と数・LOD)はメッシュレコードの表に 1 つだけ置く(Docs/Design/MaterialObjectContext.md §3.1 M1)。
//
// **凍結契約に注意**: インスタンス / メッシュレコードと可視リスト {instanceIndex, meshletIndex} は
// cook 済みマテリアルの resolve DXIL(ZnShaders.Shading.VisBufferResolve を焼き込んだもの)とも共有する。
// MaterialCooker の CacheStamp は ZnShaders の内容のハッシュなので、ここを変えると全マテリアルが焼き直しになる。
// VisBufferResolve / VisBufferResolveQuad も本モジュールのローダで読む(オフセットを手書きしない)。
module "ZnShaders.Scene.MeshletGpuScene";

// メッシュレットの上限(cook 側 ZnMeshCook/RenderMesh.h の kMeshletMax* と一致する契約)。
// 128v/128t(cook 側 RenderMesh.h と一致)。三角形 index は payload の 7bit(0..127)にちょうど収まる。
// 旧 cook(64v/124t)は上限以下なのでそのまま描ける(counts はヘッダ実値を読む)。
// 頂点の上限は配列と MS の出力の大きさ(256)。cook が実際に入れる数は ≤ 255(ヘッダの 8 bit。MeshletBuildOptions::maxClusterVertices・既定 128。§114.12)。
public static const uint kMeshletMaxVertices = 256;
public static const uint kMeshletMaxTriangles = 128;

// 可視リストの空きスロットマーカー(meshletIndex 側。instanceIndex 側の形式は凍結契約なので変えない)。
public static const uint kEmptyMeshlet = 0xFFFFFFFF;

// バッファストライド(C++ 側 static_assert / 生成レイアウトと一致)。
public static const uint kMeshletInstanceStrideBytes = 80; // MeshletInstanceGpu
public static const uint kMeshletMeshStrideBytes = 80;     // MeshletMeshGpu(メッシュレコードの表)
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

// DispatchMesh のグループ総数の上限(x*y*z <= 2^22。各次元 < 64K とは別の制約)。超える引数は未定義の動作なので、
// メッシュシェーダの起動引数はここで頭打ちにする(超えた分は描かれない = C++ の警告と対)。
public static const uint kMaxDispatchMeshGroups = 1u << 22;

/** メッシュシェーダの 2D タイル化した起動引数(groups を kMaxDispatchMeshGroups で頭打ち)。 */
public uint3 TiledDispatchMeshArgs(uint groups)
{
    const uint clamped = min(groups, kMaxDispatchMeshGroups);
    return uint3(min(clamped, kDispatchTileWidth), (clamped + kDispatchTileWidth - 1) / kDispatchTileWidth, 1);
}

/** 2D タイル化 dispatch のフラットグループ index。 */
public uint FlatTiledGroupIndex(uint3 groupId)
{
    return groupId.y * kDispatchTileWidth + groupId.x;
}

/**
* インスタンスとそのメッシュレコードを合わせた読み出し結果(LoadMeshletInstance が 2 段で埋める)。
* GPU 上の配置はインスタンス 80B(C++ MeshletInstanceGpu)+ メッシュ 80B(C++ MeshletMeshGpu)。
* model は Matrix44f のカラムメジャーそのまま(列の線形結合で変換する)。
*/
public struct MeshletInstanceRecord
{
    // ---- インスタンス(個体の値) ----
    public float4 column0; // model の列(Matrix44f はカラムメジャー)
    public float4 column1;
    public float4 column2;
    public float4 column3;
    public float maxScale;            // 列の最大長(球半径のワールド換算)。保存せずローダが列から出す
    public uint meshIndex;            // メッシュレコードの番号(0 = 空き = 全ゼロのレコード)
    public uint flags;                // bit0 = 非一様スケール / bit1 = ミラー(負の行列式)
    public uint pickingId;            // GPU ピッキング ID(0 = 対象外。抽出 CS が payload から直引き)
    public uint slotTableOffset;      // スロットテーブル(要素 index)。materialSlot を足して引く
    public uint instanceSeed;         // Per-Instance Random の種(列 0 の w に載せて運ぶ。ローダが取り出して w を 0 に戻す)
    // ---- メッシュ(メッシュレコードの値) ----
    public float4 boundsCenterRadius; // ローカル球(カリング用。スキンは毎フレームの swept 境界)
    public float3 aabbCenter;         // ローカル AABB の中心(未変形メッシュ・LOD に依らない。Object Bounds)
    public float3 aabbExtent;         // ローカル AABB の半分の大きさ
    public uint lodCount;
    uint meshletBufferSrv;            // モジュール外からは MeshletData*() で引く(下)
    public uint lodsOffsetBytes;
    public uint verticesOffsetBytes;
    public uint trianglesOffsetBytes;
    uint vertexBufferSrv;             // モジュール外からは Vertices*() で引く(下)
    public uint cullInfoOffsetBytes;  // クラスタ LOD DAG(0 = DAG 無し = 従来 LOD 選択)
    public uint totalMeshletCount;    // 全クラスタ数(DAG cut 時に [0,total) を予約)。0 = 空き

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

// インスタンスレコード(80B): [0..63] 列 4 本(列 0 の w = Per-Instance Random の種の 32bit。アフィンなので他の列の w は 0 / 1)
//   / [64] meshIndex / [68] pickingId / [72] flags / [76] slotTableOffset。
// メッシュレコード(80B): [0] 境界球 / [16] AABB 中心 + cullInfoOffsetBytes / [32] AABB 半分 + totalMeshletCount /
//   [48] vertexBufferSrv, meshletBufferSrv, lodCount, lodsOffsetBytes / [64] verticesOffsetBytes, trianglesOffsetBytes, 予約 2。
// 表の 0 番は全ゼロ(空き)= 全ゼロのインスタンスは totalMeshletCount 0 を読み、カリングが素通りさせる。

public MeshletInstanceRecord LoadMeshletInstance(uint instancesSrv, uint meshesSrv, uint index)
{
    ByteAddressBuffer instances = (DescriptorHandle<ByteAddressBuffer>)instancesSrv;
    const uint base = index * kMeshletInstanceStrideBytes;
    MeshletInstanceRecord record;
    // 列 0 の w は種のビット列(浮動小数として扱わない = 生のまま取り出し、使う側には 0 を見せる)。
    const uint4 column0Bits = instances.Load4(base + 0);
    record.instanceSeed = column0Bits.w;
    record.column0 = float4(asfloat(column0Bits.xyz), 0.0);
    record.column1 = asfloat(instances.Load4(base + 16));
    record.column2 = asfloat(instances.Load4(base + 32));
    record.column3 = asfloat(instances.Load4(base + 48));
    const uint4 own = instances.Load4(base + 64);
    record.meshIndex = own.x;
    record.pickingId = own.y;
    record.flags = own.z;
    record.slotTableOffset = own.w;
    record.maxScale = max(length(record.column0.xyz), max(length(record.column1.xyz), length(record.column2.xyz)));

    // メッシュレコード(表の SRV は一様。番号はスレッドごとに違いうるが、読むのは同じバッファの位置だけ)。
    ByteAddressBuffer meshes = (DescriptorHandle<ByteAddressBuffer>)meshesSrv;
    const uint meshBase = record.meshIndex * kMeshletMeshStrideBytes;
    record.boundsCenterRadius = asfloat(meshes.Load4(meshBase + 0));
    const uint4 m1 = meshes.Load4(meshBase + 16);
    record.aabbCenter = asfloat(m1.xyz);
    record.cullInfoOffsetBytes = m1.w;
    const uint4 m2 = meshes.Load4(meshBase + 32);
    record.aabbExtent = asfloat(m2.xyz);
    record.totalMeshletCount = m2.w;
    const uint4 m3 = meshes.Load4(meshBase + 48);
    record.vertexBufferSrv = m3.x;
    record.meshletBufferSrv = m3.y;
    record.lodCount = m3.z;
    record.lodsOffsetBytes = m3.w;
    const uint2 m4 = meshes.Load2(meshBase + 64);
    record.verticesOffsetBytes = m4.x;
    record.trianglesOffsetBytes = m4.y;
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

// counts フィールドのデコード(vertexCount | triCount<<8 | slotField<<16)。
// slotField < 0xFF00 = 単一材質の slot / >= 0xFF00 = 多材質(下位 8 bit = 範囲数 2..64)で、三角形語の直後に範囲表
// {slot:16 | firstTri:8 | triCount:8} × 範囲数(slot 昇順・連続。三角形は slot 順)。cook 側 RenderMesh.h の定数と一致する契約
// (Docs/Design/MeshletMultiMaterialClusters.md F1 / F2)。三角形の slot は MeshletMaterialSlotOfTriangle で引く(header から直接引かない)。
public uint MeshletVertexCount(uint4 header) { return header.w & 0xFF; }
public uint MeshletTriangleCount(uint4 header) { return (header.w >> 8) & 0xFF; }
public static const uint kMeshletMultiMaterialTag = 0xFF00u;
public static const uint kMeshletMaxMaterialRanges = 64;
public bool MeshletIsMultiMaterial(uint4 header) { return (header.w >> 24) == 0xFFu; }
/** 範囲数(単一材質 = 1)。 */
public uint MeshletMaterialRangeCount(uint4 header) { return MeshletIsMultiMaterial(header) ? ((header.w >> 16) & 0xFFu) : 1u; }
/** 単一材質クラスタの slot(多材質の header で呼ばない = 呼び手は MeshletIsMultiMaterial で分けた後だけ)。 */
public uint MeshletSingleMaterialSlot(uint4 header) { return header.w >> 16; }

public struct MeshletMaterialRange
{
    public uint slot;
    public uint firstTriangle;
    public uint triangleCount;
};

/**
* 範囲 r(0 ≤ r < MeshletMaterialRangeCount)。単一材質は r = 0 が全三角形(表を読まない)。
* meshletData は呼び手のハンドル(MeshletData() / MeshletDataGroupUniform() = 一様性は呼び手で決まる)。
*/
public MeshletMaterialRange LoadMeshletMaterialRange(ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, uint r)
{
    MeshletMaterialRange range;
    if (!MeshletIsMultiMaterial(header))
    {
        range.slot = MeshletSingleMaterialSlot(header);
        range.firstTriangle = 0;
        range.triangleCount = MeshletTriangleCount(header);
        return range;
    }
    const uint word = meshletData.Load(trianglesOffsetBytes + (header.z + MeshletTriangleCount(header) + r) * 4);
    range.slot = word & 0xFFFFu;
    range.firstTriangle = (word >> 16) & 0xFFu;
    range.triangleCount = word >> 24;
    return range;
}

/** 三角形 → slot。単一材質なら追加ロード 0。多材質は Load4 で 4 範囲ずつ(範囲 ≤ 4 なら 1 ロード)。 */
public uint MeshletMaterialSlotOfTriangle(ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, uint triangleIndex)
{
    if (!MeshletIsMultiMaterial(header))
    {
        return MeshletSingleMaterialSlot(header);
    }
    const uint count = (header.w >> 16) & 0xFFu;
    const uint tableBytes = trianglesOffsetBytes + (header.z + MeshletTriangleCount(header)) * 4;
    uint slot = 0; // cook / ロード検査が「範囲は全三角形を覆う」を保証する(見つからないことは無い)
    [loop]
    for (uint r = 0; r < count; r += 4)
    {
        const uint4 words = meshletData.Load4(tableBytes + r * 4); // 表の末尾を超えた語は count のガードで使わない
        [unroll]
        for (uint i = 0; i < 4; ++i)
        {
            const uint word = words[i];
            const uint first = (word >> 16) & 0xFFu;
            if (r + i < count && triangleIndex >= first && triangleIndex < first + (word >> 24))
            {
                slot = word & 0xFFFFu;
            }
        }
    }
    return slot;
}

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

/** 三角形の slot のスロットレコード {paramOffset, bucketWord}(リゾルブ・デバッグ表示・SW ラスタ)。 */
public uint2 LoadMeshletSlotRecordOfTriangle(
    uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint triangleIndex)
{
    return LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset,
        MeshletMaterialSlotOfTriangle(meshletData, instance.trianglesOffsetBytes, header, triangleIndex));
}

/**
* クラスタの**いずれかの**範囲の slot のバケット語に flag が立っているか(masked / TwoSided 共用。保守的 = カリングの
* 「Masked を含む → HW」「TwoSided を含む → 裏向きでも残す」と統計)。sceneHasFlag = シーンにそのフラグのバケットが 1 つでもあるか
* (0 ならスロットを読まずに false = コンテンツが無い限り追加コストは無い)。単一材質 = 従来の 1 ロード。
*/
public bool MeshletAnySlotHasBucketFlag(
    uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint sceneHasFlag, uint flag)
{
    if (sceneHasFlag == 0)
    {
        return false;
    }
    const uint count = MeshletMaterialRangeCount(header);
    bool any = false;
    [loop]
    for (uint r = 0; r < count && !any; ++r)
    {
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, instance.trianglesOffsetBytes, header, r);
        any = MeshletSlotBucketHasFlag(LoadMeshletSlotRecord(slotsSrv, instance.slotTableOffset, range.slot).y, flag);
    }
    return any;
}

/** いずれかの範囲が masked か(カリングは HW へ強制・統計)。三角形ごとの判定は MeshletTriangleBucketWord。 */
public bool MeshletAnySlotIsMasked(uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint sceneHasMasked)
{
    return MeshletAnySlotHasBucketFlag(slotsSrv, meshletData, instance, header, sceneHasMasked, kMeshletSlotBucketMasked);
}

/** いずれかの範囲が TwoSided か(Foliage.md M1。裏向きのコーンでも残す)。 */
public bool MeshletAnySlotIsTwoSided(uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint sceneHasTwoSided)
{
    return MeshletAnySlotHasBucketFlag(slotsSrv, meshletData, instance, header, sceneHasTwoSided, kMeshletSlotBucketTwoSided);
}

/**
* 三角形の slot のバケット語(SW ラスタの三角形ごとの Masked / TwoSided)。needsSlot == false ならスロットを読まずに 0
* (= どのフラグも立たない。シーンに Masked も TwoSided も無い)。単一材質は三角形に依らず同じ語。
*/
public uint MeshletTriangleBucketWord(
    uint slotsSrv, ByteAddressBuffer meshletData, MeshletInstanceRecord instance, uint4 header, uint triangleIndex, bool needsSlot)
{
    return needsSlot ? LoadMeshletSlotRecordOfTriangle(slotsSrv, meshletData, instance, header, triangleIndex).y : 0u;
}

/**
* HW メッシュシェーダの範囲単位の出力(Docs/Design/MeshletMultiMaterialClusters.md R3 (c))。採る範囲の集合(64 bit のマスク)と
* その三角形数の和を持ち、スレッド番号 → 元の三角形番号・slot を範囲の再走査で写す。単一材質 = 範囲 1 つ(今と同じ)。
*/
public struct MeshletRangeSelection
{
    public uint2 keepMask;     // 範囲 r を採るか(bit r。範囲 ≤ 64)
    public uint keptTriangles; // 採った範囲の三角形数の和(SetMeshOutputCounts の三角形数)
};

public bool MeshletRangeSelected(MeshletRangeSelection selection, uint r)
{
    return ((r < 32 ? selection.keepMask.x >> r : selection.keepMask.y >> (r - 32)) & 1u) != 0;
}

public void MeshletSelectRange(inout MeshletRangeSelection selection, uint r, uint triangleCount)
{
    if (r < 32)
    {
        selection.keepMask.x |= 1u << r;
    }
    else
    {
        selection.keepMask.y |= 1u << (r - 32);
    }
    selection.keptTriangles += triangleCount;
}

/**
* 出力スレッド thread(< keptTriangles)→ 元の三角形番号(payload / 三角形の読みに使う)と範囲の slot。範囲は排他なので各三角形は
* ちょうど 1 つのスレッドに写る。単一材質で採るなら thread がそのまま三角形番号。
*/
public uint MeshletSelectedTriangle(
    ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, MeshletRangeSelection selection, uint thread, out uint slot)
{
    slot = 0;
    uint triangle = thread;
    uint base = 0;
    bool found = false;
    const uint count = MeshletMaterialRangeCount(header);
    [loop]
    for (uint r = 0; r < count && !found; ++r)
    {
        if (!MeshletRangeSelected(selection, r))
        {
            continue;
        }
        const MeshletMaterialRange range = LoadMeshletMaterialRange(meshletData, trianglesOffsetBytes, header, r);
        if (thread < base + range.triangleCount)
        {
            triangle = range.firstTriangle + (thread - base);
            slot = range.slot;
            found = true;
        }
        base += range.triangleCount;
    }
    return triangle;
}

/**
* 三角形番号だけ(範囲の slot を使わない不透明の MS 用)。全範囲を採るとき(多材質クラスタの大半 = 範囲が同じ描画の分類)は
* 三角形番号 = thread なので表を引かない。keptTriangles はグループ内で一様 = 分岐は割れない。
*/
public uint MeshletSelectedTriangleIndex(
    ByteAddressBuffer meshletData, uint trianglesOffsetBytes, uint4 header, MeshletRangeSelection selection, uint thread)
{
    if (selection.keptTriangles == MeshletTriangleCount(header))
    {
        return thread;
    }
    uint slot;
    return MeshletSelectedTriangle(meshletData, trianglesOffsetBytes, header, selection, thread, slot);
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
