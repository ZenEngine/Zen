// メッシュレット GPU カリング(VisBuffer 前段)。
//   1. CsInstanceCull            : 1 スレッド = 1 インスタンス。フラスタム球 + LOD 段選択 → 可視インスタンス
//   2. CsMeshletCullScan         : 1 グループ並列プレフィックス和で base スロットと合計スロット数を確定し、
//                                  **DispatchMesh の引数(グループ数 = 合計スロット数)**を書く
//   3. CsMeshletVisibleListClear : 可視リストを空きマーカーでクリア
//   4. CsMeshletCull             : 1 グループ = 1 可視インスタンス。meshlet の球/コーン判定 → 可視リスト
// 可視リストはマテリアル非依存({instance, meshlet} のみ)。VisBuffer のメッシュシェーダがそのまま消費する
// (1 グループ = 1 スロット。スロット番号は SV_GroupID)。

// データ契約(インスタンスレコード/メッシュレットヘッダ/可視リスト/前フレーム transform)は
// 共有モジュールに一元化(HW/SW ラスタと同一定義)。
import ZnShaders.Scene.MeshletGpuScene;
import ZnShaders.Scene.FoliageWind; // 植生の風(エンジン側頂点プログラム。Foliage.md M4)
import ZnShaders.Scene.FoliageImpostor; // kMeshletInstanceFlagImpostor(頂点の矩形の判定から除く)
import ZnShaders.Scene.MeshVertex;      // 頂点の位置(r.VisBuffer.Occlusion.VertexRefine・遮蔽の診断)
// 純粋数学(投影誤差・フラスタム球)は CPU 単体テスト可能にするため別モジュールへ分離
// (RendererTests が Slang CPU ターゲットで検証)。cbuffer 読みの本体はこれへ委譲する。
import ZnShaders.Cull.MeshletCullMath;
import ZnShaders.Raster.VisBufferRasterMath; // 主ビュー SW の投影・ガードバンド・固定小数点化を共有

// パス定数(b2)。C++ は生成ミラー(MeshletCull.CsMeshletCull.g.h)を充填する。全エントリで共有。
struct MeshletCullConstants
{
    float4 frustumPlanes[6]; // ワールド空間。法線は内向き(dot(n, p) + w >= -radius で可視)

    float3 cameraPos;
    uint instanceCount;

    uint instancesSrv;        // MeshletInstanceGpu 配列(80B)raw SRV
    uint countersUav;         // raw: [byte0]=可視インスタンス数 [byte4]=可視メッシュレット数
    uint visibleInstancesUav; // raw: uint4 {instanceIndex, meshletOffset, meshletCount, 0}
    uint visibleInstancesSrv;

    uint visibleListUav;        // raw: uint2 {instanceIndex, meshletIndex}
    uint meshDispatchArgsUav;   // raw: uint3 = D3D12_DISPATCH_MESH_ARGUMENTS(グループ数 xyz)
    uint visibleMeshletCapacity;
    float lodScale;             // 投影誤差換算係数(誤差[world] * lodScale / 距離 = 誤差[px])

    float lodPixelThreshold; // 投影誤差がこれ以下なら粗い LOD を許す(<=0 で常に LOD0)
    uint occlusionEnabled;   // 0 = Hi-Z オクルージョンテストをスキップ(初回/リサイズ/CVar off)
    uint hzbSrv;             // 前フレーム Hi-Z(R32_Float・mip0 半解像度)の SRV
    uint hzbWidth;           // Hi-Z mip0 の幅(= 描画解像度を 2 冪へ切り上げた半分)

    uint hzbHeight;
    uint hzbMipCount;
    uint occludedFlagsUav;   // debug: per-slot occluded フラグ(occlusionDebug 時のみ書く)
    uint occlusionDebug;     // 1 = カリングせず occlusion 判定だけ記録(見えているのに消える物の可視化)

    uint occlusionProbeUav;  // debug: occlusion 判定の集計 256B(occlusionDebug 時のみ)
    uint occlusionMinHzbTexels; // この mip で HZB がこの値未満なら occlusion スキップ(粗すぎ = 保守的に可視)
    uint clusterLodEnabled;  // 1 = クラスタ LOD DAG cut / 0 = LOD0 固定(切り分け用。v3 でも従来 LOD 選択へ)
    uint deferredListUav;    // 二相 render-once: 相1 が occluded クラスタを退避する先(0 = 退避しない)

    uint deferredListSrv;    // 相2(CsDeferredCull): 退避リスト読み
    uint visibleList2Uav;    // 相2: hzb1 で復活したクラスタの書き先(相2 ラスタが描く)
    uint deferredEnabled;    // 二相 render-once の相1 か(UAV index 0 が有効値なので index を sentinel にしない)
    uint prevInstancesSrv;   // 前フレーム transform 配列(80B/instance)。occlusion は前フレーム空間で判定する

    uint slotClassUav;       // ハイブリッド分類(uint/slot: 0=HW, 1=SW)。カリングが1回だけ判定して書く
    float swPixelThreshold;  // 投影半径がこれ未満 = SW(<=0 でハイブリッド分類なし)
    uint countersSrv;        // CsMeshletCull: 合計スロット数([byte4])の読み(スロット中心の総数ガード)
    uint cullDispatchArgsUav; // CsMeshletCullScan が書く CsMeshletCull 用 dispatch 引数(グループ = スロット/64)

    // スロット詰め(compaction)。cut/カリング通過分だけを密なリストへ詰め、ラスタのグループ数を
    // 「予約スロット総数(DAG は全クラスタ)」から「実際に描くクラスタ数」へ縮める。
    uint blockSumsUav;      // uint × ceil(capacity/64): カウントが生存数を書き、スキャンが排他プレフィックスへ変換(in-place)
    uint compactedListUav;  // uint2 × capacity: 詰めた可視リスト(ラスタ/リゾルブが読む方)
    uint compactedClassUav; // uint × capacity: 詰めた slotClass(hybrid のみ)
    uint compactAppendMode; // 1 = 相2 の追記詰め(散布先 += counters[byte8]=相1生存数・counters[8] は保持)

    // シャドウビュー(ライト空間カリング)用。メインビューは orthoLod=0 / coneCullEnabled=1。
    uint orthoLod;        // 1 = 平行投影の LOD 誤差(誤差[world]×lodScale。距離除算なし。CSM カスケード)
    uint coneCullEnabled; // 0 = backface cone カリングをしない(シャドウは CullMode::None で片面キャスターを
                          // 拾う契約なので、コーンで裏向きクラスタを落とすとカーテン等の一枚板の影が欠ける)
    uint occlusionOrtho;  // 1 = HZB 判定を ortho 標準 Z(シャドウ)で行う: probe は ComputeHzbProbeOrtho・
                          // HZB は Max 縮小(タイル最遠 = 最大値)・判定 nearest > farthest(透視 reverse-Z の反転)
    // 真 SDSM(GPU フィット): カスケードの平面/lodScale を CPU 定数でなく GPU フィットバッファから読む
    // (行列は同フレームの CsShadowCascadeFit が書く = CPU はまだ知らない)。0xFFFFFFFF = 無効(従来経路)。
    uint cascadeFitSrv;

    uint cascadeFitOffsetBytes; // このカスケードのブロック先頭(cascade * 256)
    // Masked(アルファテスト)統合:
    uint excludeFlagsMask;   // このビットが立つインスタンスを不可視扱い(シャドウビューが hasMasked を除外し
                             // レガシーシャドウ提出に委ねる。メインビューは 0)
    uint slotsSrv;           // スロットテーブル(8B {paramOffset, bucketWord})。masked 分類用
    uint hasMaskedBuckets;   // 1 = masked バケットがある(masked スロットは SW/hybrid 分類で常に HW へ強制)

    // 平行投影(orthoLod=1)の視線方向(正規化・ワールド)。透視では cameraPos→中心が視線だが、平行投影は
    // 全クラスタで一定なのでコーンカリングはこれを使う(cameraPos ベースだと画面端で向きが狂い、パンで
    // クラスタが出入りする)。
    float3 viewForward;
    // 1 = TwoSided バケットがある(TwoSided スロットは backface cone で落とさない = 裏から見ても描く)。
    uint hasTwoSidedBuckets;

    float4x4 prevViewProj;   // 前フレーム unjittered viewProj(球を前フレームクリップへ投影)

    // メッシュのページストリーミング(Docs/Design/MeshStreaming.md §5)。ページ化メッシュ(ストリーミングヘッダの flags bit0 = IsPagedMesh)だけが使う。
    uint pageResidencySrv;    // 常駐表(u32/ページ。0 = 未常駐)。0xFFFFFFFF = ストリーマ無し(ページ化メッシュは根だけで描く)
    uint pageStampUav;        // 要求の印(u32/ページ = 最後に使用・要求を書いたフレーム)
    uint useListUav;          // 使用リスト(常駐ページ)。0xFFFFFFFF = このビューは要求を出さない(影など)
    uint requestListUav;      // 要求リスト(未常駐ページ)
    uint useListCapacity;
    uint requestListCapacity;
    uint streamingFrame;      // 1 以上・単調増加
    // 植生の風の振幅の上界(FoliageWindAmplitudeBound。0 = 無風)。境界の膨張と法錐の無効化に使う。全ビュー・全判定で同じ値。
    float foliageWindBound;
    // 1 = 判定パス(CsMeshletCull)がブロック(64 スロット)の生存数も数えて blockSumsUav へ書く(詰めの計数パスを兼ねる)。
    // 0 = 詰めない経路(occlusionDebug)。
    uint countLiveInCull;
    // 1 = 詰めを HW 担当 → SW 担当の 2 区画にして、区画ごとの起動引数も書く(hybrid かつ詰める経路。MeshletRevision.md B4-a)。
    uint partitionByRasterClass;
    uint hwDispatchArgsUav; // RW raw: uint3(HW 担当の数のグループ。2D タイル化)
    uint swDispatchArgsUav; // RW raw: uint3(SW 担当の数のグループ。2D タイル化)

    uint meshesSrv;         // メッシュレコードの表(MeshletMeshGpu 80B)raw SRV。インスタンスの meshIndex で引く
    // 寄与カリング: 投影した境界球の直径(px。ortho は lodScale 換算 = 影テクセル)がこれ未満のインスタンス / クラスタを描かない
    // (画素にほとんど寄与しない。<=0 で無効)。影のビューが使う。メインビューは 0。
    float minContributionPx;
    // 1 = 遮蔽の HZB が**今フレーム**のもの(影の受光面の再投影。r.Shadow.Meshlet.Occlusion 2): 球は今フレームの変換で作り、
    // GPU フィット SDSM(cascadeFitSrv)なら行列もフィットバッファから読む。0 = 前フレームの HZB(履歴二相)= 前フレームの変換と prevViewProj。
    uint occlusionCurrentFrame;
    uint swClustersPerGroup; // SW ラスタの 1 グループが受け持つクラスタ数(0/1 = 1。影 = 4)。swDispatchArgs = ceil(SW 担当 / これ)
    // 1 = スロットの確保を順序なし(CsInstanceCull が wave ごとのアトミックで確保・CsMeshletSlotFill が slotInstance を埋めて
    // 起動引数を書く・CullSlot は表で引く)。深度だけのビュー(CSM)だけ。Docs/Design/MeshletUnorderedSlotAlloc.md。
    uint unorderedSlots;
    uint slotInstanceUav;   // RW raw: uint × capacity(スロット → インスタンス番号)
    uint slotInstanceSrv;
    // 影のキャッシュの層(Docs/Design/ShadowCache.md §4.1): 0 = 全部 / 1 = 静的(層ビット 1)だけ / 2 = 動的(層ビット 0)だけ。
    // 層ビットはインスタンスのスロットごとに 1 bit(layerBitsSrv の raw。範囲外の読みは 0 = 動的)。
    uint layerSelect;
    // 階層カリング(Docs/Design/MeshletHierarchyCull.md §8。段ごとの走査と bit の詰め): 1 = 木の経路。
    uint hierarchyMode;
    uint hierarchyPrune;        // 1 = 枝を捨てる(0 = 全部の葉を積む。経路の一致の確認用)
    uint hierCountersUav;       // RW raw: 256 B(レイアウトは kHierCounter*)
    uint hierCountersSrv;
    uint nodeListInSrv;         // 段の入力の一覧 uint2 {インスタンス, ノード | kHierarchyRangeLeafBit}
    uint nodeListOutUav;        // 段の出力の一覧(次の段の入力)
    uint workListUav;           // uint2 {インスタンス, クラスタ番号}(判定する仕事)
    uint workListSrv;
    uint survivorListUav;       // uint2 {インスタンス | 担当 << 31, クラスタ番号}(見えたもの。散布が読む)
    uint survivorListSrv;
    uint hwBitsUav;             // uint × ceil(capacity / 32): HW 担当の生存 bit(スロット順の詰めの順位)
    uint swBitsUav;             // SW 担当(2 区画に詰めない構成は 0xFFFFFFFF)
    uint bitPrefixUav;          // uint2 × 語: 語ごとの詰め先(ブロック = 1024 語の中の排他プレフィックス {HW, SW}。BitBlockScan が書く)
    uint nextLevelArgsUav;      // RW raw 16 B: 次の段の起動引数(最後のグループが書く。0xFFFFFFFF = 次の段は無い)
    uint judgeArgsUav;          // RW raw 16 B: 判定(CsMeshletCullWork)の起動引数(全部の段が上書きで書く)
    uint scatterArgsUav;        // RW raw 16 B: 散布(CsMeshletBitScatter)の起動引数(BitScan が書く)
    uint deferredArgsUav;       // RW raw 16 B: 相 2(CsDeferredCullList)の起動引数(相 1 の BitScan が書く。0xFFFFFFFF = 二相でない)
    uint hierarchyLevel;        // 今の段(seed = 0)
    uint hierarchyListCapacity; // 一覧の容量(要素。段の一覧・仕事・生存・退避)
    uint hierarchyPruneContribution; // 1 = ノードを寄与で捨ててよい(寄与の判定があり、このビューは要求を出さない。§8.1)
    uint layerBitsSrv;          // 影のキャッシュの層ビット(layerSelect != 0 のときだけ読む)
    // 遮蔽の判定(MeshletCookQuality.md §31):
    // 1 = 球で隠れていないクラスタを、頂点を投影した矩形と最も近い頂点の深度で判定し直す(r.VisBuffer.Occlusion.VertexRefine。透視の主ビューだけ。
    // 変形する物 = スキン・風・インポスタは球のまま)。
    uint occlusionVertexRefine;
    // 診断(r.VisBuffer.OcclusionDebug 2。occlusionDebug のときだけ): 1 = 代わりの判定も計算してスロットごとの分類の bit を occlusionClassUav へ書く。
    uint occlusionClassify;
    uint occlusionClassUav;          // RW raw: uint2 × capacity {分類の bit | 三角形数 << 16, インスタンス番号}
    uint occlusionInstanceFlagsUav;  // RW raw: uint × instanceCount(インスタンスごとの OR)
    uint visBufferSrv;               // 診断: 遮蔽なしで描いた VisBuffer(画素を持つスロットの印)
    uint visBufferWidth;
    uint visBufferHeight;
    // 1 = 球で隠れていないクラスタを、cook のクラスタの箱(8 隅)で判定し直す(r.VisBuffer.Occlusion.ClusterBox。主ビューの透視・正射影だけ。
    // 箱の無いメッシュ・スキン・インポスタは球のまま。RenderPipeline.md §2-1-h)。
    uint occlusionClusterBox;
    // 16 B 境界までの詰め物(C++ の生成ミラーは float4x4 の整列で大きさを 16 の倍数へ切り上げるので、Slang 側の大きさも合わせる)。
    // Masked(アルファテスト)のスロットを含むインスタンス(flags の kMeshletInstanceFlagHasMasked)だけの切り口の閾値。
    // > 0 ならそのインスタンスは lodPixelThreshold の代わりにこれを使う(r.Shadow.Meshlet.LodPixelError.Masked。影のビューだけ入れる。
    // 葉の影は深度だけ = 粗い切り口でも画に出にくいので、葉だけ粗くして影の費用を下げる試み)。<= 0 で lodPixelThreshold と同じ。
    float maskedLodPixelThreshold;
    // 木のノード(根 = インスタンス)の遮蔽(r.Meshlet.HierarchyCull.Occlusion。MeshletHierarchyCull.md §9)。bit の組み合わせ:
    // kNodeOcclusionDefer = 相 1 で前フレームの Hi-Z に隠れたノードを展開せず退避のノードの一覧へ、kNodeOcclusionPaged = ページ化メッシュも対象
    // (遮蔽の前に要求を出す契約を外れる = 計測用)、kNodeOcclusionPhase2 = 相 2(今フレームの Hi-Z で判定し、隠れたノードは捨てる)。0 = しない。
    uint hierarchyNodeOcclusion;
    uint deferredNodeArgsUav;   // RW raw 16 B: 相 2 の退避ノードの再判定の起動引数(相 1 の BitScan が書く。0xFFFFFFFF = 無い)

    // 主ビュー SW の部分処理。InstanceCull が 0 初期化、SW 分類時にクラスタの保守的矩形を OR。
    uint swTileMarksUav; // 32px タイルの row-major bitset。0xFFFFFFFF = 無効
    uint swTileWidth;
    uint swTileHeight;
    uint swTileArgsUav; // RW raw 32 B: dispatch@0 / draw@16。相 1 の詰めの仕上げだけが書く。0xFFFFFFFF = 無効
    uint deferredNodeListUav;   // uint2 {インスタンス, ノード}: 相 1 で遮蔽により退避したノード(kHierCounterDeferredNodes 件)
    uint deferredNodeListSrv;
    uint auditUavPlusOne;       // 監査(stats.Meshlet.DumpVisible のフレームの主ビュー相 1。MeshletHierarchyCull.md §13)。0 = しない、それ以外 = UAV + 1
    uint _padTail2;
    float4x4 swTileViewProj; // 現在フレームのラスタと同じジッタ込み行列(prevViewProj とは別)
};
ConstantBuffer<MeshletCullConstants> gMeshletCull : register(b2);

// クラスタ LOD DAG のカル専用データ(48B/meshlet の並列配列)。cullInfoOffsetBytes からロード。
// (カリング専用なので共有モジュールへは出さない。ストライドは kMeshletCullInfoStrideBytes と一致)
struct ClusterCullInfo
{
    float3 lodCenter; float lodRadius; float lodError;
    float3 parentCenter; float parentRadius; float parentError;
    // ページ化メッシュだけ(cook が _pad0 / _pad1 に書く): 自分の分割グループのページ / 子グループのページ。
    // 0xFFFFFFFF = 根ブロックにある(常に常駐)・子が無い。ページ化でないメッシュでは 0(読まない)。
    uint selfPage; uint childPage;
};
ClusterCullInfo LoadClusterCullInfo(ByteAddressBuffer meshletData, uint cullInfoOffsetBytes, uint meshletIndex)
{
    const uint base = cullInfoOffsetBytes + meshletIndex * kMeshletCullInfoStrideBytes;
    ClusterCullInfo info;
    info.lodCenter = asfloat(meshletData.Load3(base + 0));
    info.lodRadius = asfloat(meshletData.Load(base + 12));
    info.lodError = asfloat(meshletData.Load(base + 16));
    info.parentCenter = asfloat(meshletData.Load3(base + 20));
    info.parentRadius = asfloat(meshletData.Load(base + 32));
    info.parentError = asfloat(meshletData.Load(base + 36));
    info.selfPage = meshletData.Load(base + 40);
    info.childPage = meshletData.Load(base + 44);
    return info;
}

// ---- メッシュのページストリーミング(Docs/Design/MeshStreaming.md §5)----
static const uint kStreamingNoPage = 0xFFFFFFFFu;

// 根ブロックのストリーミングヘッダ {pageTableBase, streamKey, pageCount, flags}(カリング情報の直後)。
// ページ化でない DAG メッシュのメッシュレットバッファも同じ位置に 16 B のゼロを持つ(StaticMeshRenderResource)= flags 0。
uint4 LoadStreamHeader(ByteAddressBuffer meshletData, MeshletInstanceRecord instance)
{
    return meshletData.Load4(instance.cullInfoOffsetBytes + instance.totalMeshletCount * kMeshletCullInfoStrideBytes);
}

// ページ化メッシュか(インスタンスフラグには空きビットが無いので、ストリーミングヘッダの flags bit0 で見る。§5.3)。
static const uint kStreamHeaderFlagPaged = 1u; // C++ kMeshStreamingHeaderFlagPaged
static const uint kStreamHeaderFlagLeafMarker = 4u; // C++ kMeshStreamingHeaderFlagLeafMarker
static const uint kStreamingNoChild = 0xFFFFFFFEu; // C++ kMeshStreamingNoChild(childPage 専用)
bool IsPagedMesh(ByteAddressBuffer meshletData, MeshletInstanceRecord instance)
{
    return instance.cullInfoOffsetBytes != 0 && (LoadStreamHeader(meshletData, instance).w & kStreamHeaderFlagPaged) != 0;
}

// ページが常駐しているか。根(NoPage)と子無し(NoChild)は待たない。ストリーマ無しなら実ページは未常駐。
bool IsPageResident(uint pageTableBase, uint page)
{
    if (page == kStreamingNoPage || page == kStreamingNoChild)
    {
        return true;
    }
    if (gMeshletCull.pageResidencySrv == 0xFFFFFFFFu)
    {
        return false;
    }
    ByteAddressBuffer residency = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.pageResidencySrv;
    return residency.Load((pageTableBase + page) * 4) != 0;
}

// 使用 / 要求を 1 ページ 1 フレーム 1 件だけ書く(要求の印 = 最後に書いたフレーム)。常駐していれば使用リスト、していなければ要求リスト。
// 使用リストに載るのは常駐ページだけ = 件数 <= スロット数 = 容量(あふれない)。要求リストはあふれた分を捨て、件数だけ残る。
void EmitStreamingFeedback(uint4 streamHeader, uint page, bool resident, float priority)
{
    if (gMeshletCull.useListUav == 0xFFFFFFFFu || page == kStreamingNoPage)
    {
        return;
    }
    RWByteAddressBuffer stamps = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.pageStampUav;
    uint previous;
    stamps.InterlockedMax((streamHeader.x + page) * 4, gMeshletCull.streamingFrame, previous);
    if (previous >= gMeshletCull.streamingFrame)
    {
        return; // このフレームは既に書いた(別のクラスタ・別のビュー)
    }
    // 分岐で別々のハンドルを使う(スレッドごとに選んだハンドルは wave 内で一様でなくなる = nonuniform が要る)。
    // どちらのハンドルも定数バッファの値 = 一様。
    const uint3 record = uint3(streamHeader.y, page, asuint(priority));
    uint index;
    if (resident)
    {
        RWByteAddressBuffer list = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.useListUav;
        list.InterlockedAdd(0, 1u, index);
        if (index < gMeshletCull.useListCapacity)
        {
            list.Store3(16 + index * 12, record);
        }
    }
    else
    {
        RWByteAddressBuffer list = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.requestListUav;
        list.InterlockedAdd(0, 1u, index);
        if (index < gMeshletCull.requestListCapacity)
        {
            list.Store3(16 + index * 12, record);
        }
    }
}

// 誤差球の投影スクリーン誤差(px)。CsInstanceCull と同じ、球内の視線角と前方深度を考慮した上界。
// 純粋部分は ProjectClusterErrorPx(MeshletCullMath)へ委譲(cbuffer 値と world 変換だけここで解決)。
// 真 SDSM モードか(カスケードの平面/lodScale は GPU フィットバッファが真実)。
bool UseCascadeFit()
{
    return gMeshletCull.cascadeFitSrv != 0xFFFFFFFFu;
}

// フィットバッファの lodScale(+72。= 1/texelWorldSize。ShadowCascadeFit.slang のレイアウト)。
float ResolveLodScale()
{
    if (UseCascadeFit())
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.cascadeFitSrv;
        return asfloat(fit.Load(gMeshletCull.cascadeFitOffsetBytes + 72));
    }
    return gMeshletCull.lodScale;
}

// このインスタンスの切り口の閾値(T)。Masked のスロットを含むインスタンスは maskedLodPixelThreshold(> 0 のとき)で置き換える。
float LodPixelThresholdOf(MeshletInstanceRecord instance)
{
    const bool masked = (instance.flags & kMeshletInstanceFlagHasMasked) != 0 && gMeshletCull.maskedLodPixelThreshold > 0.0;
    return masked ? gMeshletCull.maskedLodPixelThreshold : gMeshletCull.lodPixelThreshold;
}

float ProjectedClusterError(MeshletInstanceRecord instance, float3 centerLocal, float radiusLocal, float errorLocal)
{
    // ortho(シャドウカスケード等)は距離に依存しない(lodScale = 1/texelWorldSize)。
    if (gMeshletCull.orthoLod != 0)
    {
        return ProjectClusterErrorOrthoPx(ResolveLodScale(), errorLocal * instance.maxScale);
    }
    const float3 centerWorld = TransformPoint(instance, centerLocal);
    const float radiusWorld = radiusLocal * instance.maxScale;
    return ProjectClusterErrorPx(gMeshletCull.cameraPos, gMeshletCull.viewForward, gMeshletCull.lodScale,
        centerWorld, radiusWorld, errorLocal * instance.maxScale);
}

// 寄与カリング: 境界球(ワールド)の投影直径(影テクセル)が minContributionPx 未満なら true(描かない)。
// **平行投影(orthoLod)だけ**: 直径 = 2r × lodScale は画面のどこでも厳密。透視は光軸から外れた球ほど投影が引き伸ばされ、
// 距離で割る式では小さく見積もって落としすぎる(Docs/Design/ShadowContributionCulling.md §3)ので判定しない。
bool BelowMinContribution(float radiusWorld)
{
    if (gMeshletCull.minContributionPx <= 0.0 || gMeshletCull.orthoLod == 0)
    {
        return false;
    }
    return ProjectClusterErrorOrthoPx(ResolveLodScale(), 2.0 * radiusWorld) < gMeshletCull.minContributionPx;
}

bool SphereInFrustum(float3 center, float radius)
{
    if (UseCascadeFit())
    {
        // フィットバッファの平面 6 枚(+80。法線内向き・near は {0,0,0,1e30} = 常時通過)。
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.cascadeFitSrv;
        const uint base = gMeshletCull.cascadeFitOffsetBytes + 80;
        for (uint i = 0; i < 6; ++i)
        {
            const float4 plane = asfloat(fit.Load4(base + i * 16));
            if (dot(plane.xyz, center) + plane.w < -radius)
            {
                return false;
            }
        }
        return true;
    }
    return SphereInFrustumPlanes(gMeshletCull.frustumPlanes, center, radius);
}

// 前フレームの Hi-Z で球が完全に隠れているか(保守的 = 隠れていると確信できるときだけ true)。
//
// reverse-Z(near=1, far=0)。Hi-Z は **Min reduction** → 各テクセル = タイル内の最遠サーフェス(最小深度値)。
// 画面矩形は球の AABB 8 隅を **mul() だけで**投影して作る(行列の行/列アクセスを使わない = Slang の
// column-major パッキングでの `matrix[i]` の曖昧さ= カメラ回転依存の矩形ずれ=グレージング角での過剰
// カリングを避ける)。矩形は球の実フットプリントより僅かに大 = 保守側(取りこぼさない)。
// occlusion 判定の内部値ダンプ(計装用)。reason: 0=判定実行 1=disabled 2=near跨ぎ 3=隅跨ぎ 4=画面外clamp
struct HzbProbe
{
    float nearestDepth;
    float farthest;
    float2 uvMin;
    float2 uvMax;
    uint mip;
    uint reason;
};

bool IsOccludedByHzb(float3 centerWorld, float radiusWorld, out HzbProbe probe)
{
    // テクスチャに触れない全計算(射影・near深度・mip選択・画面外/粗mip判定)は MeshletCullMath の
    // ComputeHzbProbe / ComputeHzbProbeOrtho(CPU 単体テスト済み)へ委譲。残るのは HZB サンプリングだけ。
    // mip は常に従来の選び方(span の bit = r.VisBuffer.Occlusion.ProbeTexels は外す)。細かい mip は、ここで隠れなかった物だけを
    // IsOccludedByRefinement が判定し直す(細かい mip の範囲は粗い mip の範囲の部分集合 = 最遠は同じか手前にならない = 結果は
    // 初めから細かい mip で判定したのと同じで、読むテクセルの多い判定を生き残りだけにする)。
    // ortho(シャドウ)= 標準 Z: HZB は Max 縮小(タイル最遠 = 最大値)・判定は nearest > farthest。
    // 正射影メインビュー(orthoLod=1・occlusionOrtho=0)は reverse-Z の平行投影版(w=1 なので透視版の
    // near 深度式が使えない)。判定の向き・HZB(Min 縮小)は透視と同じ。
    const bool ortho = gMeshletCull.occlusionOrtho != 0;
    // 球を投影する行列: 今フレームの HZB(受光面の再投影)かつ GPU フィット SDSM なら、フィットバッファのカスケード行列
    // (列 4 本 @ +0。影のラスタの TransformToLightClip と同じ = mul(M, p) が列の線形結合になるよう転置して組む)。
    float4x4 probeViewProj = gMeshletCull.prevViewProj;
    if (ortho && gMeshletCull.occlusionCurrentFrame != 0 && UseCascadeFit())
    {
        ByteAddressBuffer fit = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.cascadeFitSrv;
        const uint base = gMeshletCull.cascadeFitOffsetBytes;
        probeViewProj = transpose(float4x4(asfloat(fit.Load4(base + 0)), asfloat(fit.Load4(base + 16)),
            asfloat(fit.Load4(base + 32)), asfloat(fit.Load4(base + 48))));
    }
    const HzbProbeSetup setup = ortho
        ? ComputeHzbProbeOrtho(probeViewProj, centerWorld, radiusWorld,
            gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight,
            gMeshletCull.hzbMipCount, gMeshletCull.occlusionMinHzbTexels & ~kHzbProbeSpanMask)
        : (gMeshletCull.orthoLod != 0
            ? ComputeHzbProbeOrthoReverseZ(gMeshletCull.prevViewProj, centerWorld, radiusWorld,
                gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight,
                gMeshletCull.hzbMipCount, gMeshletCull.occlusionMinHzbTexels & ~kHzbProbeSpanMask)
            : ComputeHzbProbe(gMeshletCull.prevViewProj, centerWorld, radiusWorld,
                gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight,
                gMeshletCull.hzbMipCount, gMeshletCull.occlusionMinHzbTexels & ~kHzbProbeSpanMask));
    probe.nearestDepth = setup.nearestDepth;
    probe.farthest = 0.0;
    probe.uvMin = setup.uvMin;
    probe.uvMax = setup.uvMax;
    probe.mip = setup.mip;
    probe.reason = setup.reason;
    if (!setup.proceed)
    {
        return false; // 早期リターン(保守的に可視。reason に理由)
    }

    Texture2D<float4> hzb = (DescriptorHandle<Texture2D<float4>>)gMeshletCull.hzbSrv;
    if (ortho)
    {
        float farthest = 0.0; // 標準 Z: 最遠 = 最大深度値
        for (int y = setup.texelMin.y; y <= setup.texelMax.y; ++y)
        {
            for (int x = setup.texelMin.x; x <= setup.texelMax.x; ++x)
            {
                farthest = max(farthest, hzb.Load(int3(x, y, (int)setup.mip)).x);
            }
        }
        probe.farthest = farthest;
        return setup.nearestDepth > farthest; // 球の最近点(ライト向き)が最遠オクルーダより奥 = 隠れている
    }
    float farthest = 1.0; // reverse-Z: 最遠 = 最小深度値
    for (int y = setup.texelMin.y; y <= setup.texelMax.y; ++y)
    {
        for (int x = setup.texelMin.x; x <= setup.texelMax.x; ++x)
        {
            farthest = min(farthest, hzb.Load(int3(x, y, (int)setup.mip)).x);
        }
    }
    probe.farthest = farthest;

    return setup.nearestDepth < farthest; // 球の最近点が最遠オクルーダより奥 = 隠れている
}

// ---- 頂点の矩形の判定(r.VisBuffer.Occlusion.VertexRefine)と遮蔽の診断(r.VisBuffer.OcclusionDebug 2)。MeshletCookQuality.md §31 ----

// 透視 reverse-Z の主ビュー(Min 縮小の HZB)で、判定の準備 setup の範囲が隠れているか。
bool IsOccludedBySetupReverseZ(HzbProbeSetup setup)
{
    if (!setup.proceed)
    {
        return false;
    }
    Texture2D<float4> hzb = (DescriptorHandle<Texture2D<float4>>)gMeshletCull.hzbSrv;
    float farthest = 1.0;
    for (int y = setup.texelMin.y; y <= setup.texelMax.y; ++y)
    {
        for (int x = setup.texelMin.x; x <= setup.texelMax.x; ++x)
        {
            farthest = min(farthest, hzb.Load(int3(x, y, (int)setup.mip)).x);
        }
    }
    return setup.nearestDepth < farthest;
}

// 頂点の矩形の判定が使えるビュー(透視の主ビュー)とインスタンス(頂点が cook の位置のまま = スキン・風・インポスタでない)か。
bool VertexBoundsUsable(MeshletInstanceRecord instance)
{
    return gMeshletCull.orthoLod == 0 && gMeshletCull.occlusionOrtho == 0
        && (instance.flags & (kMeshletInstanceFlagSkinned | kMeshletInstanceFlagFoliageWind | kMeshletInstanceFlagImpostor)) == 0;
}

// クラスタの頂点を変換(列 c0..c3)して viewProj で投影した矩形と最も近い深度。localMin / localMax = ローカルの AABB(診断用)。
ProjectedPointBounds ClusterVertexBounds(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, uint4 header,
    float3 c0, float3 c1, float3 c2, float3 c3, float4x4 viewProj, out float3 localMin, out float3 localMax)
{
    ProjectedPointBounds b = MakeProjectedPointBounds();
    localMin = float3(1e30, 1e30, 1e30);
    localMax = float3(-1e30, -1e30, -1e30);
    ByteAddressBuffer vertices = instance.Vertices(); // スレッドごとに違うインスタンス(nonuniform のアクセサ)
    const uint count = MeshletVertexCount(header);
    for (uint i = 0; i < count; ++i)
    {
        const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, i);
        const float3 p = LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes);
        localMin = min(localMin, p);
        localMax = max(localMax, p);
        const float3 world = c0 * p.x + c1 * p.y + c2 * p.z + c3;
        AccumulateProjectedPoint(b, mul(viewProj, float4(world, 1.0)));
    }
    return b;
}

// ローカルの箱(中心 ± 半分)の 8 隅を変換して投影した矩形と最も近い深度(箱の凸包 = 隅の極値)。
ProjectedPointBounds BoxPointBounds(float3 center, float3 extent, float3 c0, float3 c1, float3 c2, float3 c3, float4x4 viewProj)
{
    ProjectedPointBounds b = MakeProjectedPointBounds();
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float3 p = center + extent * float3((i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        const float3 world = c0 * p.x + c1 * p.y + c2 * p.z + c3;
        AccumulateProjectedPoint(b, mul(viewProj, float4(world, 1.0)));
    }
    return b;
}

// 点の矩形で隠れているか(flags = occlusionMinHzbTexels と同じ形の bit。ProbeTexels を差し替えて細かい判定にも使う)。
bool IsOccludedByPointBounds(ProjectedPointBounds b, uint flags)
{
    return IsOccludedBySetupReverseZ(ComputeHzbProbeFromPointBounds(b, gMeshletCull.occlusionEnabled,
        gMeshletCull.hzbWidth, gMeshletCull.hzbHeight, gMeshletCull.hzbMipCount, flags));
}

// 球の判定(透視)を flags を差し替えて行う(診断: 細かい mip)。
bool IsSphereOccludedWithFlags(float3 centerWorld, float radiusWorld, uint flags)
{
    return IsOccludedBySetupReverseZ(ComputeHzbProbe(gMeshletCull.prevViewProj, centerWorld, radiusWorld,
        gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight, gMeshletCull.hzbMipCount, flags));
}

// 1 辺のテクセル数の上限を差し替えた flags(診断の「細かい mip」= 32 × 32 テクセルまで)。
uint WithProbeSpan(uint flags, uint span)
{
    return (flags & ~kHzbProbeSpanMask) | (span << kHzbProbeSpanShift);
}

// 頂点の矩形の判定(r.VisBuffer.Occlusion.VertexRefine)をグループ(64 スレッド)で協調して行う。pending のスレッドのクラスタを
// groupshared の一覧に集め、8 スレッドで 1 クラスタ(スレッド k が頂点 k, k + 8, …)を受け持って 8 クラスタずつ並べて処理する
// (1 スレッドが最大 128 頂点を直列に読む待ちを、1 スレッドあたり最大 16 頂点・独立の読みにする)。8 スレッドの矩形と深度は groupshared で畳む。
// entry = {インスタンス, クラスタ}。usePrevTransform = 前フレームの変換(相 1)/ 今フレーム(相 2)。
// **グループの全スレッドが同じ所で呼ぶこと**(中でグループ同期する。分岐の中・スレッドごとの早期 return の後から呼ばない)。
// 使えないビュー(正射影・影)・インスタンス(スキン・風・インポスタ)は false(球の結果のまま)。
static const uint kRefineLanes = 8;
groupshared uint gRefineCount;
groupshared uint2 gRefineEntry[64];
groupshared float4 gRefineRect[64];
groupshared float gRefineDepth[64];
groupshared uint gRefineValid[64];
groupshared uint gRefineResult[64];

bool IsOccludedByVertexRefineGroup(bool pending, uint2 entry, bool usePrevTransform, uint threadInGroup)
{
    if (gMeshletCull.occlusionVertexRefine == 0 || gMeshletCull.occlusionEnabled == 0
        || gMeshletCull.orthoLod != 0 || gMeshletCull.occlusionOrtho != 0)
    {
        return false; // 定数バッファの値 = グループ内で一様(同期の手前で抜けても全スレッドが同じ)
    }
    if (threadInGroup == 0)
    {
        gRefineCount = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    uint myIndex = 0;
    if (pending)
    {
        InterlockedAdd(gRefineCount, 1u, myIndex);
        gRefineEntry[myIndex] = entry;
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = gRefineCount; // グループ内で一様
    for (uint base = 0; base < count; base += 64 / kRefineLanes)
    {
        const uint item = base + threadInGroup / kRefineLanes;
        const uint sub = threadInGroup % kRefineLanes;
        ProjectedPointBounds b = MakeProjectedPointBounds();
        bool usable = false;
        if (item < count)
        {
            const uint2 target = gRefineEntry[item];
            const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, target.x);
            usable = VertexBoundsUsable(instance);
            if (usable)
            {
                ByteAddressBuffer meshletData = instance.MeshletData(); // 8 スレッドごとに違うインスタンス(nonuniform のアクセサ)
                const uint4 header = LoadMeshletHeader(meshletData, target.y);
                float3 c0 = instance.column0.xyz;
                float3 c1 = instance.column1.xyz;
                float3 c2 = instance.column2.xyz;
                float3 c3 = instance.column3.xyz;
                if (usePrevTransform)
                {
                    const MeshletPrevTransform prevXf = LoadMeshletPrevTransform(gMeshletCull.prevInstancesSrv, target.x);
                    c0 = prevXf.column0.xyz;
                    c1 = prevXf.column1.xyz;
                    c2 = prevXf.column2.xyz;
                    c3 = prevXf.column3.xyz;
                }
                ByteAddressBuffer vertices = instance.Vertices();
                const uint vertexCount = MeshletVertexCount(header);
                for (uint i = sub; i < vertexCount; i += kRefineLanes)
                {
                    const uint globalVertex = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, i);
                    const float3 p = LoadMeshVertexPosition(vertices, globalVertex * kMeshVertexStrideBytes);
                    AccumulateProjectedPoint(b, mul(gMeshletCull.prevViewProj, float4(c0 * p.x + c1 * p.y + c2 * p.z + c3, 1.0)));
                }
            }
        }
        gRefineRect[threadInGroup] = float4(b.ndcMin, b.ndcMax);
        gRefineDepth[threadInGroup] = b.nearestDepth;
        gRefineValid[threadInGroup] = (usable && b.valid) ? 1u : 0u;
        GroupMemoryBarrierWithGroupSync();
        if (sub == 0 && item < count)
        {
            ProjectedPointBounds merged = MakeProjectedPointBounds();
            bool valid = true;
            for (uint k = 0; k < kRefineLanes; ++k)
            {
                const float4 rect = gRefineRect[threadInGroup + k];
                merged.ndcMin = min(merged.ndcMin, rect.xy);
                merged.ndcMax = max(merged.ndcMax, rect.zw);
                merged.nearestDepth = max(merged.nearestDepth, gRefineDepth[threadInGroup + k]);
                valid = valid && gRefineValid[threadInGroup + k] != 0;
            }
            merged.valid = valid;
            gRefineResult[item] = (valid && IsOccludedByPointBounds(merged, gMeshletCull.occlusionMinHzbTexels)) ? 1u : 0u;
        }
        GroupMemoryBarrierWithGroupSync(); // 次の回が gRefineRect を書く前に / 最後の回の結果を読む前に
    }
    return pending && gRefineResult[myIndex] != 0;
}

// 球(従来の mip)で隠れなかったクラスタの二度目の判定(主ビューだけ。透視と正射影): 細かい mip の球(r.VisBuffer.Occlusion.ProbeTexels)。
// centerWorld / radiusWorld = 判定の HZB と同じ時刻の球。bit が無ければ何もしない。影のビュー(occlusionOrtho = 標準 Z・Max 縮小の HZB)は
// 判定しない(影は span の bit を立てない契約。IsOccludedByHzb も bit を外す)。正射影の主ビューは IsOccludedByHzb と同じ
// ComputeHzbProbeOrthoReverseZ(8 隅の矩形・隅の最大深度)で、mip の選び方は透視と共通の FinishHzbProbeRect(UV の矩形の大きさで選ぶ =
// 投影によらない)。頂点の矩形(VertexRefine)はカーネルが判定の後にグループで協調して行う(IsOccludedByVertexRefineGroup)。
bool IsOccludedByRefinement(float3 centerWorld, float radiusWorld)
{
    if (gMeshletCull.occlusionEnabled == 0 || gMeshletCull.occlusionOrtho != 0
        || (gMeshletCull.occlusionMinHzbTexels & kHzbProbeSpanMask) == 0)
    {
        return false;
    }
    if (gMeshletCull.orthoLod != 0)
    {
        return IsOccludedBySetupReverseZ(ComputeHzbProbeOrthoReverseZ(gMeshletCull.prevViewProj, centerWorld, radiusWorld,
            gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight, gMeshletCull.hzbMipCount,
            gMeshletCull.occlusionMinHzbTexels));
    }
    return IsSphereOccludedWithFlags(centerWorld, radiusWorld, gMeshletCull.occlusionMinHzbTexels);
}

// クラスタの遮蔽の箱(r.VisBuffer.Occlusion.ClusterBox。RenderPipeline.md §2-1-h)。メッシュレットバッファの「カリング情報の直後の 16 B の
// ストリーミングヘッダ」の flags bit1 が立っていれば、その直後に MeshletOcclusionBox(8 B)× クラスタ数がある(C++ kMeshStreamingHeaderFlagClusterBoxes)。
static const uint kStreamHeaderFlagClusterBoxes = 2u;

// 球(従来の mip → ProbeTexels)で隠れなかったクラスタを、cook のクラスタの箱の 8 隅で判定し直す(主ビューの透視・正射影)。
// boundsLocal = cook の描画の球(箱の格子の基準)、c0..c3 = 判定の HZB と同じ時刻の変換の列(相1 = 前フレーム、相2 = 今フレーム)。
// 箱の無いメッシュ(古い cook・DAG なし)・箱なしのクラスタ・スキン(球はインスタンス球で代用)・インポスタ・影のビューは false(球の結果のまま)。
// 風の植生は箱を変位の上界(球に足すのと同じローカルの量)だけ広げる。
bool IsOccludedByClusterBox(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, uint meshletIndex, float4 boundsLocal,
    float3 c0, float3 c1, float3 c2, float3 c3)
{
    if (gMeshletCull.occlusionClusterBox == 0 || gMeshletCull.occlusionEnabled == 0 || gMeshletCull.occlusionOrtho != 0
        || instance.cullInfoOffsetBytes == 0
        || (instance.flags & (kMeshletInstanceFlagSkinned | kMeshletInstanceFlagImpostor)) != 0)
    {
        return false;
    }
    const uint headerOffset = instance.cullInfoOffsetBytes + instance.totalMeshletCount * kMeshletCullInfoStrideBytes;
    if ((meshletData.Load(headerOffset + 12) & kStreamHeaderFlagClusterBoxes) == 0)
    {
        return false;
    }
    const uint2 packed = meshletData.Load2(headerOffset + 16 + meshletIndex * 8);
    const ClusterBox box = DecodeClusterBox(boundsLocal, packed, FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound));
    return IsOccludedBySetupReverseZ(ComputeHzbProbeFromClusterBox(box, c0, c1, c2, c3, gMeshletCull.prevViewProj,
        gMeshletCull.occlusionEnabled, gMeshletCull.hzbWidth, gMeshletCull.hzbHeight, gMeshletCull.hzbMipCount,
        gMeshletCull.occlusionMinHzbTexels));
}

// 診断の分類の bit(occlusionClassUav の 1 語目。bit 16..23 = 三角形数)。
static const uint kClsOccSphere = 1u << 0;       // 今の判定(球・今の flags)で隠れている
static const uint kClsOccSphereFine = 1u << 1;   // 球・細かい mip(32 × 32 テクセルまで)
static const uint kClsOccVertex = 1u << 2;       // 頂点の矩形・今の mip の選び方
static const uint kClsOccVertexFine = 1u << 3;   // 頂点の矩形・細かい mip
static const uint kClsOccAabb = 1u << 4;         // 頂点から作ったローカルの AABB の 8 隅(cook で持てる箱)・今の mip
static const uint kClsNotTested = 1u << 5;       // 球の判定をしなかった(near・画面外・粗い mip)
static const uint kClsMasked = 1u << 6;          // マスク(アルファテスト)のスロット
static const uint kClsNoVertex = 1u << 7;        // 頂点の判定が使えない(スキン・風・インポスタ)= 頂点・AABB の bit は球と同じ
static const uint kClsInstOccSphere = 1u << 8;   // インスタンスの球で隠れている
static const uint kClsInstOccBox = 1u << 9;      // インスタンスの AABB で隠れている
static const uint kClsAllBackfacing = 1u << 10;  // 全部の三角形が裏向き(カメラから。両面のスロットは立てない)= ラスタが 1 画素も描かない
static const uint kClsNoPixelCenter = 1u << 11;  // 頂点の矩形が画素中心を 1 つも含まない = ラスタが 1 画素も描かない
static const uint kClsTwoSided = 1u << 12;       // 両面のスロット
static const uint kClsOccSphereP4 = 1u << 13;    // 球・1 辺 4 テクセル以内の最も細かい mip(ProbeTexels 4)
static const uint kClsOccAabbP4 = 1u << 14;      // 頂点から作ったローカルの AABB・ProbeTexels 4
static const uint kClsOccVertexP4 = 1u << 15;    // 頂点の矩形・ProbeTexels 4
static const uint kClsJudged = 1u << 30;         // 遮蔽の判定まで来た(視錐台・LOD・法錐を通った = 遮蔽なしで描く)
static const uint kClsHasPixel = 1u << 31;       // 遮蔽なしの VisBuffer に画素を持つ(CsOcclusionClassifyMark)
// 遮蔽の集計のバッファ(occlusionProbeUav。4 KiB)の中の位置。
static const uint kClsHistoBase = 256;           // 256 区分 × {数, 三角形}(区分 = bit 0..6 + 画素 << 7)
static const uint kClsInstanceHistoBase = 2304;  // 64 区分 × 数(区分 = インスタンスの OR の bit 1..6)
static const uint kClsMiscBase = 2560;           // [0] 頂点の判定が使えないクラスタ [4] その三角形 [8] 画素ありで全部裏向き [12] 画素ありで画素中心なし
// 残る無駄(今の判定で残る・画素なし)のうち、球・頂点・細かい mip のどれでも落ちないもの: 16 区分 × {数, 三角形}
// (区分 = bit0 全部裏向き / bit1 画素中心なし / bit2 マスク / bit3 両面)。
static const uint kClsResidualBase = 2576;
// ProbeTexels 4 の組み合わせで残る数 {数, 三角形} × 4: [0] 球 + 球 P4 / [1] 球 + 球 P4 + AABB P4 / [2] 球 + 球 P4 + 頂点 P4 / [3] AABB P4 だけ
static const uint kClsComboBase = 2720;

// 診断: 遮蔽の判定まで来たスロットの分類の bit を書く(occlusionDebug かつ occlusionClassify のときだけ呼ぶ)。
void WriteOcclusionClass(uint slot, uint instanceIndex, MeshletInstanceRecord instance, MeshletPrevTransform prevXf,
    ByteAddressBuffer meshletData, uint4 header, float3 centerPrevWorld, float radiusPrevWorld, bool occluded, uint reason)
{
    const uint flags = gMeshletCull.occlusionMinHzbTexels;
    const uint fine = WithProbeSpan(flags, 32u);
    const uint p4 = WithProbeSpan(flags, 4u);
    uint bits = kClsJudged | (MeshletTriangleCount(header) << 16);
    if (occluded) { bits |= kClsOccSphere; }
    if (reason != 0) { bits |= kClsNotTested; }
    if (MeshletAnySlotIsMasked(gMeshletCull.slotsSrv, meshletData, instance, header, gMeshletCull.hasMaskedBuckets)) { bits |= kClsMasked; }
    if (IsSphereOccludedWithFlags(centerPrevWorld, radiusPrevWorld, fine)) { bits |= kClsOccSphereFine; }
    if (IsSphereOccludedWithFlags(centerPrevWorld, radiusPrevWorld, p4)) { bits |= kClsOccSphereP4; }
    const float3 c0 = prevXf.column0.xyz;
    const float3 c1 = prevXf.column1.xyz;
    const float3 c2 = prevXf.column2.xyz;
    const float3 c3 = prevXf.column3.xyz;
    if (VertexBoundsUsable(instance))
    {
        float3 localMin, localMax;
        const ProjectedPointBounds b = ClusterVertexBounds(instance, meshletData, header, c0, c1, c2, c3,
            gMeshletCull.prevViewProj, localMin, localMax);
        if (IsOccludedByPointBounds(b, flags)) { bits |= kClsOccVertex; }
        if (IsOccludedByPointBounds(b, fine)) { bits |= kClsOccVertexFine; }
        const ProjectedPointBounds box = BoxPointBounds(0.5 * (localMin + localMax), 0.5 * (localMax - localMin), c0, c1, c2, c3,
            gMeshletCull.prevViewProj);
        if (IsOccludedByPointBounds(box, flags)) { bits |= kClsOccAabb; }
        if (IsOccludedByPointBounds(box, p4)) { bits |= kClsOccAabbP4; }
        if (IsOccludedByPointBounds(b, p4)) { bits |= kClsOccVertexP4; }
        // 画素中心を含まない矩形(画素の座標 = (ndc.x · 0.5 + 0.5) · 幅、y は反転。中心 = 整数 + 0.5)。
        if (b.valid && gMeshletCull.visBufferWidth != 0)
        {
            const float2 size = float2(gMeshletCull.visBufferWidth, gMeshletCull.visBufferHeight);
            const float2 pMin = float2(b.ndcMin.x * 0.5 + 0.5, -b.ndcMax.y * 0.5 + 0.5) * size;
            const float2 pMax = float2(b.ndcMax.x * 0.5 + 0.5, -b.ndcMin.y * 0.5 + 0.5) * size;
            if (any(floor(pMax - 0.5) < ceil(pMin - 0.5))) { bits |= kClsNoPixelCenter; }
        }
        // 全部の三角形が裏向きか(前フレームの変換・今のカメラ位置。静止カメラの診断用)。両面のスロットは描くので数えない。
        const bool twoSided = MeshletAnySlotIsTwoSided(gMeshletCull.slotsSrv, meshletData, instance, header, gMeshletCull.hasTwoSidedBuckets);
        if (twoSided) { bits |= kClsTwoSided; }
        else
        {
            const bool mirrored = (instance.flags & kMeshletInstanceFlagMirrored) != 0;
            ByteAddressBuffer vertices = instance.Vertices();
            bool anyFront = false;
            const uint triangleCount = MeshletTriangleCount(header);
            for (uint t = 0; t < triangleCount && !anyFront; ++t)
            {
                const uint3 tri = LoadMeshletTriangle(meshletData, instance.trianglesOffsetBytes, header, t, mirrored);
                float3 p[3];
                [unroll]
                for (int k = 0; k < 3; ++k)
                {
                    const uint gv = LoadMeshletGlobalVertex(meshletData, instance.verticesOffsetBytes, header, tri[k]);
                    const float3 q = LoadMeshVertexPosition(vertices, gv * kMeshVertexStrideBytes);
                    p[k] = c0 * q.x + c1 * q.y + c2 * q.z + c3;
                }
                // 反時計回り(鏡映は添字の入れ替えで補正済み)が表: 法線 = (p1 − p0) × (p2 − p0) がカメラの側を向く。
                anyFront = dot(cross(p[1] - p[0], p[2] - p[0]), gMeshletCull.cameraPos - p[0]) > 0.0;
            }
            if (!anyFront) { bits |= kClsAllBackfacing; }
        }
    }
    else
    {
        bits |= kClsNoVertex;
        if (occluded) { bits |= kClsOccVertex | kClsOccAabb; }
        if ((bits & kClsOccSphereFine) != 0) { bits |= kClsOccVertexFine; }
        if ((bits & kClsOccSphereP4) != 0) { bits |= kClsOccVertexP4 | kClsOccAabbP4; }
    }
    // インスタンスの判定(インスタンスの境界。前フレームの変換)。
    const float3 instanceCenter = TransformPointPrev(prevXf, instance.boundsCenterRadius.xyz);
    const float instanceRadius = (instance.boundsCenterRadius.w + FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound))
        * prevXf.maxScale;
    if (IsSphereOccludedWithFlags(instanceCenter, instanceRadius, flags)) { bits |= kClsInstOccSphere; }
    if (VertexBoundsUsable(instance)
        && IsOccludedByPointBounds(BoxPointBounds(instance.aabbCenter, instance.aabbExtent, c0, c1, c2, c3, gMeshletCull.prevViewProj), flags))
    {
        bits |= kClsInstOccBox;
    }
    RWByteAddressBuffer cls = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionClassUav;
    cls.Store2(slot * 8, uint2(bits, instanceIndex));
}

// occlusion 判定の集計(occlusionDebug のみ)。固定 256B バッファへアトミック蓄積。
void AccumulateOcclusionProbe(HzbProbe probe, bool occluded)
{
    if (gMeshletCull.occlusionProbeUav == 0)
    {
        return;
    }
    RWByteAddressBuffer buf = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionProbeUav;
    uint dummy;
    if (probe.reason == 1) { buf.InterlockedAdd(8, 1u, dummy); return; }
    if (probe.reason == 3) { buf.InterlockedAdd(12, 1u, dummy); return; }
    if (probe.reason == 4) { buf.InterlockedAdd(16, 1u, dummy); return; }
    if (probe.reason == 5) { buf.InterlockedAdd(88, 1u, dummy); return; } // coarse-mip skip
    // reason == 0: 実際に HZB テストを走らせた。
    buf.InterlockedAdd(4, 1u, dummy);
    buf.InterlockedMin(24, asuint(probe.farthest), dummy);
    buf.InterlockedMax(28, asuint(probe.farthest), dummy);
    buf.InterlockedMin(32, asuint(probe.nearestDepth), dummy);
    buf.InterlockedMax(36, asuint(probe.nearestDepth), dummy);
    if (occluded)
    {
        buf.InterlockedAdd(0, 1u, dummy);
        const uint mipClamped = min(probe.mip, 11u);
        buf.InterlockedAdd(40 + mipClamped * 4, 1u, dummy);
        uint s;
        buf.InterlockedAdd(20, 1u, s); // sample counter
        if (s < 4)
        {
            const uint rbase = 96 + s * 32;
            buf.Store(rbase + 0, probe.reason);
            buf.Store(rbase + 4, probe.mip);
            buf.Store(rbase + 8, asuint(probe.nearestDepth));
            buf.Store(rbase + 12, asuint(probe.farthest));
            buf.Store(rbase + 16, asuint(probe.uvMin.x));
            buf.Store(rbase + 20, asuint(probe.uvMin.y));
            buf.Store(rbase + 24, asuint(probe.uvMax.x));
            buf.Store(rbase + 28, asuint(probe.uvMax.y));
        }
    }
}

// 可視リストを **空きマーカー {0, kEmptyMeshlet}** でクリアする。**occlusionDebug の経路だけ**が使う(詰めずに疎リストを直に
// ラスタするので全域が要る。遮蔽フラグと集計の初期化もここ)。通常の経路は全域クリアをしない: 判定パスが予約スロットの全部へ
// 必ず書き(落ちたら空きマーカー)、詰めの走査が密リストの起動端数だけ空きマーカーで埋める(MeshletRevision.md B1-a)。
//
// **マーカーを meshletIndex 側に置く**のが重要: instanceIndex 側の形式を変えると、**cook 済みマテリアルの
// resolve DXIL(古い規約のまま)がインスタンスをズラして読む**(= 形状は正しいのに法線/UV が壊れ、
// 範囲外インスタンスで GPU クラッシュ)。リゾルブは payload のある画素 = 非空きスロットしか読まないので、
// meshletIndex 側のマーカーはリゾルブから見えない = 契約を壊さない。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletVisibleListClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 2D タイル化 dispatch(65535 上限対策)のフラット index。
    uint3 dtid = uint3(FlatTiledGroupIndex(groupId) * 64 + gtid.x, 0, 0);
    if (dtid.x >= gMeshletCull.visibleMeshletCapacity)
    {
        return;
    }
    RWByteAddressBuffer visibleList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleListUav;
    visibleList.Store2(dtid.x * 8, uint2(0, kEmptyMeshlet));
    if (gMeshletCull.deferredEnabled != 0) // 二相 render-once: 退避リストも空きでクリア
    {
        RWByteAddressBuffer deferred = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredListUav;
        deferred.Store2(dtid.x * 8, uint2(0, kEmptyMeshlet));
    }
    if (gMeshletCull.occlusionDebug != 0)
    {
        RWByteAddressBuffer occludedFlags = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occludedFlagsUav;
        occludedFlags.Store(dtid.x * 4, 0u);
        // occlusion 集計(固定 4 KiB。先頭 256B が集計・残りは診断の分類)は先頭スレッドだけが初期化する(カウンタ 0・min は 0xFFFFFFFF)。
        if (dtid.x == 0 && gMeshletCull.occlusionProbeUav != 0)
        {
            RWByteAddressBuffer buf = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionProbeUav;
            for (uint i = 0; i < 1024; ++i) { buf.Store(i * 4, 0u); } // 4 KiB クリア
            buf.Store(24, 0xFFFFFFFFu); // minFarthest
            buf.Store(32, 0xFFFFFFFFu); // minNearest
        }
        // 診断(r.VisBuffer.OcclusionDebug 2): スロットの分類とインスタンスの OR を 0 に。
        if (gMeshletCull.occlusionClassify != 0)
        {
            RWByteAddressBuffer cls = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionClassUav;
            cls.Store2(dtid.x * 8, uint2(0u, 0u));
            RWByteAddressBuffer instanceFlags = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionInstanceFlagsUav;
            for (uint i = dtid.x; i < gMeshletCull.instanceCount; i += gMeshletCull.visibleMeshletCapacity)
            {
                instanceFlags.Store(i * 4, 0u);
            }
        }
    }
}

// 診断(r.VisBuffer.OcclusionDebug 2)1/3: 遮蔽なしで描いた VisBuffer の画素を持つスロットに印(kClsHasPixel)を付ける。1 スレッド = 1 画素。
[numthreads(8, 8, 1)]
[shader("compute")]
void CsOcclusionClassifyMark(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gMeshletCull.visBufferWidth || dtid.y >= gMeshletCull.visBufferHeight)
    {
        return;
    }
    Texture2D<uint> visBuffer = (DescriptorHandle<Texture2D<uint>>)gMeshletCull.visBufferSrv;
    const uint payload = visBuffer.Load(int3(dtid.xy, 0));
    if (payload == 0)
    {
        return;
    }
    const uint slot = (payload - 1) >> 7;
    if (slot >= gMeshletCull.visibleMeshletCapacity)
    {
        return;
    }
    RWByteAddressBuffer cls = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionClassUav;
    uint unused;
    cls.InterlockedOr(slot * 8, kClsHasPixel, unused);
}

// 診断 2/3: スロットの分類の度数(数と三角形)と、インスタンスごとの OR。1 スレッド = 1 スロット。
// インスタンスの OR の bit: 1 = 判定まで来たクラスタがある / 2 = 今の判定で残る / 4 = 画素を持つ / 8 = 頂点の矩形・細かい mip で残る /
// 16 = インスタンスの球で隠れている / 32 = インスタンスの AABB で隠れている / 64 = 頂点の矩形・今の mip で残る。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsOcclusionClassifyHisto(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint slot = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (slot >= gMeshletCull.visibleMeshletCapacity)
    {
        return;
    }
    RWByteAddressBuffer cls = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionClassUav;
    const uint2 entry = cls.Load2(slot * 8);
    if ((entry.x & kClsJudged) == 0)
    {
        return;
    }
    const uint triangles = (entry.x >> 16) & 0xFFu;
    const bool hasPixel = (entry.x & kClsHasPixel) != 0;
    const uint bin = (entry.x & 0x7Fu) | (hasPixel ? 0x80u : 0u);
    RWByteAddressBuffer probe = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionProbeUav;
    uint unused;
    probe.InterlockedAdd(kClsHistoBase + bin * 8, 1u, unused);
    probe.InterlockedAdd(kClsHistoBase + bin * 8 + 4, triangles, unused);
    if ((entry.x & kClsNoVertex) != 0)
    {
        probe.InterlockedAdd(kClsMiscBase + 0, 1u, unused);
        probe.InterlockedAdd(kClsMiscBase + 4, triangles, unused);
    }
    // ProbeTexels 4 の組み合わせ(区分には入れない bit)。
    {
        const bool s0 = (entry.x & (kClsOccSphere | kClsOccSphereP4)) == 0;
        const bool survive[4] = { s0, s0 && (entry.x & kClsOccAabbP4) == 0, s0 && (entry.x & kClsOccVertexP4) == 0,
            (entry.x & kClsOccAabbP4) == 0 };
        [unroll]
        for (uint c = 0; c < 4; ++c)
        {
            if (survive[c])
            {
                probe.InterlockedAdd(kClsComboBase + c * 8, 1u, unused);
                probe.InterlockedAdd(kClsComboBase + c * 8 + 4, triangles, unused);
            }
        }
    }
    // 確かめ: 画素を持つのに「全部裏向き」「画素中心なし」と判定したクラスタ(どちらも 0 のはず。向きの符号・矩形の検算)。
    if (hasPixel && (entry.x & kClsAllBackfacing) != 0) { probe.InterlockedAdd(kClsMiscBase + 8, 1u, unused); }
    if (hasPixel && (entry.x & kClsNoPixelCenter) != 0) { probe.InterlockedAdd(kClsMiscBase + 12, 1u, unused); }
    if (!hasPixel && (entry.x & (kClsOccSphere | kClsOccSphereFine | kClsOccVertex | kClsOccVertexFine | kClsNotTested)) == 0)
    {
        const uint residual = ((entry.x & kClsAllBackfacing) != 0 ? 1u : 0u) | ((entry.x & kClsNoPixelCenter) != 0 ? 2u : 0u)
            | ((entry.x & kClsMasked) != 0 ? 4u : 0u) | ((entry.x & kClsTwoSided) != 0 ? 8u : 0u);
        probe.InterlockedAdd(kClsResidualBase + residual * 8, 1u, unused);
        probe.InterlockedAdd(kClsResidualBase + residual * 8 + 4, triangles, unused);
    }
    uint instanceBits = 1u;
    if ((entry.x & kClsOccSphere) == 0) { instanceBits |= 2u; }
    if (hasPixel) { instanceBits |= 4u; }
    if ((entry.x & kClsOccVertexFine) == 0) { instanceBits |= 8u; }
    if ((entry.x & kClsInstOccSphere) != 0) { instanceBits |= 16u; }
    if ((entry.x & kClsInstOccBox) != 0) { instanceBits |= 32u; }
    if ((entry.x & kClsOccVertex) == 0) { instanceBits |= 64u; }
    if (entry.y < gMeshletCull.instanceCount)
    {
        RWByteAddressBuffer instanceFlags = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionInstanceFlagsUav;
        instanceFlags.InterlockedOr(entry.y * 4, instanceBits, unused);
    }
}

// 診断 3/3: インスタンスの OR の度数。1 スレッド = 1 インスタンス。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsOcclusionClassifyInstances(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint instanceIndex = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (instanceIndex >= gMeshletCull.instanceCount)
    {
        return;
    }
    RWByteAddressBuffer instanceFlags = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionInstanceFlagsUav;
    const uint bits = instanceFlags.Load(instanceIndex * 4);
    if ((bits & 1u) == 0)
    {
        return;
    }
    RWByteAddressBuffer probe = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occlusionProbeUav;
    uint unused;
    probe.InterlockedAdd(kClsInstanceHistoBase + ((bits >> 1) & 0x3Fu) * 4, 1u, unused);
}

// インスタンス 1 個の判定と予約範囲(LOD の範囲か DAG の全クラスタ)。不可視なら予約数 0。
void ReserveInstanceSlots(uint instanceIndex, out uint reserveOffset, out uint reserveCount)
{
    const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, instanceIndex);
    // **空きスロットガード**: 永続 GPU シーンの穴(解放済み)は全ゼロレコード。totalMeshletCount==0 で
    // 最初に弾く(ゼロ SRV index を meshletData として読む前に = garbage 予約数の防止)。
    if (instance.totalMeshletCount == 0)
    {
        reserveOffset = 0; reserveCount = 0; // lodCount==0 = 不可視マーカー
        return;
    }
    ByteAddressBuffer meshletData = instance.MeshletData();
    // 除外フラグ(シャドウビューの hasMasked 等)。該当インスタンスはこのビューでは描かない
    // (レガシー経路が対で描く契約。ラスタステートが吸収していた条件をカリングが先に落とさない、の逆:
    //  ここは「経路ごと描き手を替える」ための明示除外)。
    if ((instance.flags & gMeshletCull.excludeFlagsMask) != 0)
    {
        reserveOffset = 0; reserveCount = 0;
        return;
    }
    // 影のキャッシュの層(静的 / 動的。Docs/Design/ShadowCache.md §4.1)。ハンドルは定数 = 一様。
    if (gMeshletCull.layerSelect != 0)
    {
        ByteAddressBuffer layerBits = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.layerBitsSrv;
        const bool isStatic = ((layerBits.Load((instanceIndex >> 5) * 4) >> (instanceIndex & 31)) & 1u) != 0;
        if (isStatic != (gMeshletCull.layerSelect == 1))
        {
            reserveOffset = 0; reserveCount = 0;
            return;
        }
    }
    // 判定は安い順に並べ、落ちたらそこで抜ける: 視錐台(今フレームの変換だけ)→ 遮蔽(前フレームの変換 + Hi-Z)
    // → ページ化か(別バッファのストリーミングヘッダ読み。遮蔽で落とすときだけ要る)。
    const float3 centerWorld = TransformPoint(instance, instance.boundsCenterRadius.xyz);
    // 植生の風は頂点を動かす = 球を最大変位ぶん膨らませる(メッシュレット単位の判定と同じ契約。全判定で同じ膨張を使う)。
    const float windSlack = FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound);
    const float radiusWorld = (instance.boundsCenterRadius.w + windSlack) * instance.maxScale;
    if (!SphereInFrustum(centerWorld, radiusWorld))
    {
        reserveOffset = 0; reserveCount = 0; // lodCount==0 = 不可視マーカー(粗い早期棄却)
        return;
    }
    // 寄与カリング(インスタンス全体が小さい = どのクラスタも小さい)。クラスタの予約と判定を丸ごと省く。
    if (BelowMinContribution(radiusWorld))
    {
        reserveOffset = 0; reserveCount = 0;
        return;
    }
    // occlusion は debug/二相(deferred)ではインスタンス単位で落とさない(下流の meshlet cull で判定/記録/退避する)。
    // 二相で落とすと meshlet が deferred に載らず disocclusion 不可。
    // occlusion は**前フレーム空間**(prev transform × prevViewProj × prev HZB)で判定する(動体対応)。
    if (gMeshletCull.occlusionDebug == 0 && gMeshletCull.deferredEnabled == 0)
    {
        const MeshletPrevTransform prevXf = LoadMeshletPrevTransform(gMeshletCull.prevInstancesSrv, instanceIndex);
        // 今フレームの HZB(受光面の再投影)なら今フレームの球(前フレームの位置だと、動いて受光面の手前に来た物の影が消える)。
        const bool currentFrame = gMeshletCull.occlusionCurrentFrame != 0;
        const float3 centerPrevWorld = currentFrame ? centerWorld : TransformPointPrev(prevXf, instance.boundsCenterRadius.xyz);
        const float radiusPrevWorld = currentFrame ? radiusWorld : (instance.boundsCenterRadius.w + windSlack) * prevXf.maxScale;
        HzbProbe instanceProbe;
        // ページ化メッシュはインスタンス単位の遮蔽で落とさない(クラスタ単位の要求は遮蔽の前に出す契約。MeshStreaming.md §5.4)。
        // インスタンスはスレッドごとに違う = ハンドルは wave 内で一様でない(nonuniform 必須)。
        if (IsOccludedByHzb(centerPrevWorld, radiusPrevWorld, instanceProbe)
            && !IsPagedMesh(meshletData, instance))
        {
            reserveOffset = 0; reserveCount = 0;
            return;
        }
    }

    // **クラスタ LOD DAG(v3)**: 全クラスタ [0, totalMeshletCount) を予約し、per-cluster cut は
    // CsMeshletCull が行う(離散 LOD 選択は無し)。cut 外のクラスタは空きスロットのまま残る。
    // ページ化メッシュは LOD0 固定(clusterLodEnabled=0)でも DAG の経路(LOD0 の範囲を丸ごと描くと未常駐のクラスタを読む)。
    // ヘッダ読みは clusterLodEnabled=0(切り分け用)のときだけ。
    if (instance.cullInfoOffsetBytes != 0 && (gMeshletCull.clusterLodEnabled != 0
        || IsPagedMesh(meshletData, instance)))
    {
        reserveOffset = 0;
        reserveCount = instance.totalMeshletCount;
    }
    else
    {
        // v2(DAG 無し): 従来の離散 LOD 選択。粗い側から「投影誤差が閾値以下」の最初の段。meshletData は関数冒頭の 1 回のキャスト。
        uint selectedLod = 0;
        const float lodThreshold = LodPixelThresholdOf(instance);
        if (gMeshletCull.clusterLodEnabled != 0 && lodThreshold > 0.0)
        {
            for (uint lod = instance.lodCount; lod-- > 1;)
            {
                const float errorLocal = asfloat(meshletData.Load(instance.lodsOffsetBytes + lod * kMeshletLodStrideBytes + 8));
                const float errorWorld = errorLocal * instance.maxScale;
                const float errorPixels = gMeshletCull.orthoLod != 0
                    ? ProjectClusterErrorOrthoPx(ResolveLodScale(), errorWorld)
                    : ProjectClusterErrorPx(gMeshletCull.cameraPos, gMeshletCull.viewForward, ResolveLodScale(),
                        centerWorld, radiusWorld, errorWorld);
                if (errorPixels <= lodThreshold)
                {
                    selectedLod = lod;
                    break;
                }
            }
        }
        const uint2 lodRange = meshletData.Load2(instance.lodsOffsetBytes + selectedLod * kMeshletLodStrideBytes);
        reserveOffset = lodRange.x;
        reserveCount = lodRange.y;
    }

    // インスタンス index 直書きのテーブル(アトミック追記なし)。スロット割り当ての決定性の要:
    // 追記順(ワープスケジューリング依存=毎フレーム変わる)を持ち込まない。base は Scan が埋める。
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsInstanceCull(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 主ビューの部分 SW 処理の印を既存 dispatch に同居させる。インスタンスが 1 件でも先頭 group は 64 レーンあり、
    // 画面が大きい場合は stride で全語を初期化する。後段の cluster cull とは RG の UAV 依存で同期する。
    if (FlatTiledGroupIndex(groupId) == 0 && gMeshletCull.swTileWidth != 0 && gMeshletCull.swTileHeight != 0
        && gMeshletCull.swTileMarksUav != 0xFFFFFFFFu)
    {
        const uint tilesX = (gMeshletCull.swTileWidth + 31u) / 32u;
        const uint tilesY = (gMeshletCull.swTileHeight + 31u) / 32u;
        const uint wordCount = (tilesX * tilesY + 31u) / 32u;
        RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swTileMarksUav;
        for (uint word = gtid.x; word < wordCount; word += 64u)
        {
            marks.Store(word * 4u, 0u);
        }
    }
    // 2D タイル化 dispatch(65535 上限対策)のフラット index。順序なしの確保は wave 演算を全レーンで通すので早期に return しない。
    const uint instanceIndex = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    const bool inRange = instanceIndex < gMeshletCull.instanceCount;
    uint reserveOffset = 0;
    uint reserveCount = 0;
    if (inRange)
    {
        ReserveInstanceSlots(instanceIndex, reserveOffset, reserveCount);
    }
    // 順序なし(深度だけのビュー): wave でまとめて 1 回のアトミックで先頭スロットを確保する(スキャンの代わり)。
    // 順序あり: base は CsMeshletCullScan がインスタンス順のプレフィックス和で書く(スロットの決定性 = 主ビューの深度タイの決定性)。
    uint base = 0;
    if (gMeshletCull.unorderedSlots != 0)
    {
        const uint waveTotal = WaveActiveSum(reserveCount);
        const uint waveVisible = WaveActiveCountBits(reserveCount != 0);
        const uint prefix = WavePrefixSum(reserveCount);
        uint first = 0;
        if (WaveIsFirstLane() && waveTotal != 0)
        {
            RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.countersUav;
            counters.InterlockedAdd(4, waveTotal, first); // [byte4] = 予約総数
            uint unused;
            counters.InterlockedAdd(0, waveVisible, unused); // [byte0] = 可視インスタンス数
        }
        base = WaveReadLaneFirst(first) + prefix;
    }
    if (inRange)
    {
        // インスタンス index 直書きのテーブル(順序ありはアトミック追記なし = 決定性の要)。
        RWByteAddressBuffer visibleInstances = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleInstancesUav;
        visibleInstances.Store4(instanceIndex * 16, uint4(reserveOffset, reserveCount, base, 0));
    }
}

// 1 グループ並列プレフィックス和(CsMeshletCullScan / CsMeshletCompactScan 共用)。dispatch は (1,1,1) の
// まま、要素列を kScanThreads 個の**連続チャンク**に割り、チャンク内は直列・チャンク間はグループ走査で繋ぐ。
// 整数加算だけなので結果は直列版とビット一致 = スロット割り当ての決定性はそのまま。
// (旧: 1 スレッド直列。380 インスタンスで 0.045ms = 反復ごとのロード遅延が線形に積もる)
static const uint kScanThreads = 1024;
groupshared uint gScanSums[kScanThreads];
groupshared uint gScanVisible;

// 要素 [0, count) をスレッドへ割ったときの、このスレッドの担当範囲。
uint2 ScanChunkRange(uint tid, uint count)
{
    const uint perThread = (count + kScanThreads - 1) / kScanThreads;
    const uint begin = min(tid * perThread, count);
    return uint2(begin, min(begin + perThread, count));
}

// グループ内の排他プレフィックス和(Hillis-Steele)。value = このスレッドのチャンク合計。
// 戻り値 = 前のスレッド群の合計、total = 全スレッドの合計。全スレッドが呼ぶこと(バリアを含む)。
uint GroupExclusiveScan(uint tid, uint value, out uint total)
{
    gScanSums[tid] = value;
    GroupMemoryBarrierWithGroupSync();
    for (uint offset = 1; offset < kScanThreads; offset <<= 1)
    {
        const uint add = tid >= offset ? gScanSums[tid - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        gScanSums[tid] += add;
        GroupMemoryBarrierWithGroupSync();
    }
    total = gScanSums[kScanThreads - 1];
    return gScanSums[tid] - value;
}

// インスタンス順のプレフィックス和(1 グループ並列)。
// 各可視インスタンスの決定的な base スロットと、合計スロット数(= DrawIndirect count)を確定する。
// 深度タイ(同一平面の重複ジオメトリ)の勝者が描画順=スロット順で決まるため、スロットの決定性が
// そのまま絵の決定性になる(アトミック追記だとフレーム毎に勝者が入れ替わり、ちらつく)。
[numthreads(kScanThreads, 1, 1)]
[shader("compute")]
void CsMeshletCullScan(uint3 gtid : SV_GroupThreadID)
{
    const uint tid = gtid.x;
    RWByteAddressBuffer visibleInstances = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleInstancesUav;
    const uint2 range = ScanChunkRange(tid, gMeshletCull.instanceCount);
    if (tid == 0)
    {
        gScanVisible = 0;
    }
    uint localSlots = 0;
    uint localVisible = 0;
    for (uint i = range.x; i < range.y; ++i)
    {
        const uint lodCount = visibleInstances.Load(i * 16 + 4);
        localSlots += lodCount;
        localVisible += lodCount != 0 ? 1u : 0u;
    }
    uint totalSlots;
    uint base = GroupExclusiveScan(tid, localSlots, totalSlots); // 内部バリアが gScanVisible の初期化も公開する
    uint unused;
    InterlockedAdd(gScanVisible, localVisible, unused);
    for (uint i = range.x; i < range.y; ++i)
    {
        // baseOffset は**不可視(lodCount=0)にも書く**(走査中の prefix 値)。base が単調非減少になり、
        // CsMeshletCull がスロット → インスタンスを二分探索で引ける(count=0 行はどのスロットも所有しない)。
        visibleInstances.Store(i * 16 + 8, base);
        base += visibleInstances.Load(i * 16 + 4);
    }
    GroupMemoryBarrierWithGroupSync();
    if (tid != 0)
    {
        return;
    }
    const uint visibleCount = gScanVisible;
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.countersUav;
    // [byte0]=可視インスタンス数 [byte4]=合計スロット数(スロット領域の上限。メッシュレット単位で
    // カリングされたスロットは可視リストが空きのまま残る)。
    counters.Store4(0, uint4(visibleCount, totalSlots, 0, 0));

    // CsMeshletCull(スロット中心)の dispatch 引数: グループ数 = ceil(totalSlots/64) の 2D タイル。
    // 「1 グループ = 1 インスタンス」はインスタンス毎のメッシュレット数格差でワークバランスが崩れる
    // ため、1 スレッド = 1 スロットの完全均等割りにする。
    // 出典: REAC 2025 Capcom スライド 23(クラスタカリングをインスタンス16分割の wave 分配にして
    // 0.543ms → 0.051ms = 10.6 倍。同スライド 48 はさらにリングバッファ型ジョブ分配)。Zen は決定的
    // スロット割り当てを維持したまま同じ格差是正を得る「1 スレッド = 1 スロット + 二分探索」変種。
    // 判定するのは容量までのスロットだけ(容量の外は可視リストに書けない = 判定しても捨てるだけで、slotClass 等は容量ぶんしか無い)。
    RWByteAddressBuffer cullArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.cullDispatchArgsUav;
    const uint cullGroups = (min(totalSlots, gMeshletCull.visibleMeshletCapacity) + 63) / 64;
    cullArgs.Store3(0, uint3(min(cullGroups, kDispatchTileWidth),
        (cullGroups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1));

    // **描画は 1 コマンドの DispatchMeshIndirect**(D3D12_DISPATCH_MESH_ARGUMENTS = グループ数 xyz)。
    // 1 グループ = 1 スロット(= 可視メッシュレット 1 個)。グループ数は各次元 <64K の制約があるため
    // 2D にタイル化する(スロット = groupId.y * kDispatchTileWidth + groupId.x。端数グループは
    // slot >= capacity ガードで空回り)。空きスロットのグループは MS が即終了する。
    RWByteAddressBuffer dispatchArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.meshDispatchArgsUav;
    dispatchArgs.Store3(0, TiledDispatchMeshArgs(totalSlots)); // DispatchMesh の総数上限で頭打ち
}

// ---- 順序なしのスロット確保(深度だけのビュー。Docs/Design/MeshletUnorderedSlotAlloc.md)。 ----
// CsInstanceCull の前: counters(32 B)を 0 にする(CsInstanceCull がアトミックで足す)。
[numthreads(1, 1, 1)]
[shader("compute")]
void CsMeshletCountersClear()
{
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.countersUav;
    counters.Store4(0, uint4(0, 0, 0, 0));
    counters.Store4(16, uint4(0, 0, 0, 0));
}

// 1 グループ = 1 インスタンス: 予約したスロットの slotInstance を埋める(capacity まで)。グループ 0 のスレッド 0 が
// CsMeshletCull と DispatchMesh の起動引数を書く(CsMeshletCullScan の代わり。インスタンスのカリングは全部終わっている)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletSlotFill(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint instanceIndex = FlatTiledGroupIndex(groupId);
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    const uint processed = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    if (instanceIndex == 0 && gtid.x == 0)
    {
        RWByteAddressBuffer cullArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.cullDispatchArgsUav;
        const uint cullGroups = (processed + 63) / 64;
        cullArgs.Store3(0, uint3(min(cullGroups, kDispatchTileWidth),
            (cullGroups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1));
        RWByteAddressBuffer dispatchArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.meshDispatchArgsUav;
        dispatchArgs.Store3(0, TiledDispatchMeshArgs(processed));
    }
    if (instanceIndex >= gMeshletCull.instanceCount)
    {
        return;
    }
    ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
    const uint3 reservation = visibleInstances.Load3(instanceIndex * 16); // {lodOffset, 予約数, 先頭スロット}
    RWByteAddressBuffer slotInstance = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.slotInstanceUav;
    for (uint k = gtid.x; k < reservation.y; k += 64)
    {
        const uint slot = reservation.z + k;
        if (slot >= processed)
        {
            break; // 容量を超えた予約は捨てる(MeshletScene が警告する異常系)
        }
        slotInstance.Store(slot * 4, instanceIndex);
    }
}

// ブロック = 64 スロット(CsMeshletCull / CsDeferredCull / CsMeshletCompactScatter のグループと 1:1)。
// 値 = そのスロットのクラスタのラスタ担当(0 = 生存していない)。詰めは担当ごとに順位を取る。
groupshared uint gCompactFlags[64];
static const uint kCompactKindNone = 0;
static const uint kCompactKindHw = 1;
static const uint kCompactKindSw = 2;

// 予約スロット 1 個の判定。通ったら visibleEntry({instanceIndex, meshletIndex})、二相で遮蔽されたものは deferredEntry へ入れる。
// 落ちたら何も入れない(呼び出し側の初期値 = 空きマーカーが書かれる)。slot < 合計スロット数 が前提。
// rasterKind = 通ったクラスタのラスタ担当(kCompactKindHw / kCompactKindSw。hybrid の分類が無ければ常に HW)。
void CullSlot(uint slot, inout uint2 visibleEntry, inout uint2 deferredEntry, inout uint rasterKind)
{
    // スロット → 所有インスタンスの二分探索。scan が baseOffset を**不可視行にも**書く(走査 prefix)ので
    // base は単調非減少。「base <= slot の最後の行」が所有者(count=0 行は次行と同じ base を持ち、
    // 所有行はその後ろに来るため必ず可視行に着地する)。コスト = log2(instanceCount) 回の 4B ロード。
    ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
    uint instanceIndex;
    if (gMeshletCull.unorderedSlots != 0)
    {
        // 順序なし: CsMeshletSlotFill が埋めた表で引く(base は単調でない。呼び出し側が slot < min(予約総数, capacity) を保証)。
        ByteAddressBuffer slotInstance = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.slotInstanceSrv;
        instanceIndex = slotInstance.Load(slot * 4);
    }
    else
    {
        uint lo = 0;
        uint hi = gMeshletCull.instanceCount;
        while (lo < hi)
        {
            const uint mid = (lo + hi) / 2;
            if (visibleInstances.Load(mid * 16 + 8) <= slot) { lo = mid + 1; }
            else { hi = mid; }
        }
        instanceIndex = lo - 1; // base[0]=0 <= slot なので lo >= 1
    }
    CullResolvedSlot(slot, instanceIndex, visibleEntry, deferredEntry, rasterKind);
}

// インスタンスが分かったスロット 1 個の判定(CullSlot と階層カリングの仕事の一覧 CsMeshletCullWork が共有)。
// 元の頂点を再フェッチせず、ローカル球を包む箱の 8 隅から SW の書き込み範囲を保守的に求める。
// 箱を実インスタンス行列で変換するので、非一様スケール・鏡映・せん断にも maxScale の近似を使わない。
void MarkSwClusterTiles(MeshletInstanceRecord instance, float4 boundsLocal)
{
    if (gMeshletCull.swTileWidth == 0 || gMeshletCull.swTileHeight == 0 || gMeshletCull.swTileMarksUav == 0xFFFFFFFFu)
    {
        return;
    }
    const uint tilesX = (gMeshletCull.swTileWidth + 31u) / 32u;
    const uint tilesY = (gMeshletCull.swTileHeight + 31u) / 32u;
    const float2 screenSize = float2(gMeshletCull.swTileWidth, gMeshletCull.swTileHeight);
    // cook の球を現在の頂点へ適用できない種類は全画面。風の有無による分岐やスキンの変形上界に依存しない。
    bool fullScreen = (instance.flags & (kMeshletInstanceFlagSkinned | kMeshletInstanceFlagFoliageWind
        | kMeshletInstanceFlagImpostor)) != 0 || !all(isfinite(boundsLocal)) || boundsLocal.w < 0.0;
    int2 fpMin = int2(2147483647, 2147483647);
    int2 fpMax = int2(-2147483647, -2147483647);
    if (!fullScreen)
    {
        [unroll]
        for (uint corner = 0; corner < 8u; ++corner)
        {
            const float3 sign = float3((corner & 1u) != 0 ? 1.0 : -1.0,
                (corner & 2u) != 0 ? 1.0 : -1.0, (corner & 4u) != 0 ? 1.0 : -1.0);
            const float3 positionLocal = boundsLocal.xyz + boundsLocal.w * sign;
            const float4 clip = mul(gMeshletCull.swTileViewProj, float4(TransformPoint(instance, positionLocal), 1.0));
            // 正の w の凸箱なら透視除算後の極値は隅にある。near の切断点が生じる箱は全画面へ倒す。
            if (!all(isfinite(clip)) || clip.w <= 0.0 || (clip.w - clip.z) < 0.0)
            {
                fullScreen = true;
            }
            else
            {
                const int2 fp = ProjectClip(clip, screenSize).fp;
                fpMin = min(fpMin, fp);
                fpMax = max(fpMax, fp);
            }
        }
    }
    RWByteAddressBuffer marks = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swTileMarksUav;
    if (fullScreen)
    {
        const uint tileCount = tilesX * tilesY;
        const uint wordCount = (tileCount + 31u) / 32u;
        for (uint word = 0; word < wordCount; ++word)
        {
            const uint bits = min(tileCount - word * 32u, 32u);
            marks.InterlockedOr(word * 4u, 0xFFFFFFFFu >> (32u - bits));
        }
        return;
    }
    // SW と同じ固定小数点の画素中心規則。別 entry の投影算術の丸め差には 1px の余白を取る。
    // 片側だけ clamp し、画面から離れた箱を端のタイルへ潰さない。空判定は余白の後。
    int2 bbMin = max((fpMin - 128 + 255) >> 8, int2(0, 0));
    int2 bbMax = min((fpMax - 128) >> 8, int2(screenSize) - 1);
    bbMin = max(bbMin - 1, int2(0, 0));
    bbMax = min(bbMax + 1, int2(screenSize) - 1);
    if (any(bbMin > bbMax))
    {
        return;
    }
    const uint2 tileMin = uint2(bbMin) / 32u;
    const uint2 tileMax = uint2(bbMax) / 32u;
    // 1 タイルごとでなく各行の語ごとに OR し、同じ語へのアトミック回数を抑える。
    for (uint y = tileMin.y; y <= tileMax.y; ++y)
    {
        const uint first = y * tilesX + tileMin.x;
        const uint last = y * tilesX + tileMax.x;
        for (uint word = first / 32u; word <= last / 32u; ++word)
        {
            const uint lo = word == first / 32u ? first % 32u : 0u;
            const uint hi = word == last / 32u ? last % 32u : 31u;
            const uint mask = (0xFFFFFFFFu << lo) & (0xFFFFFFFFu >> (31u - hi));
            marks.InterlockedOr(word * 4u, mask);
        }
    }
}

// 統計: CullResolvedSlot / KeepHierarchyNode が落とした理由(スレッドごと。直前の呼び出しの結果)。描画には使わない。
static const uint kCullReasonNone = 0;
static const uint kCullReasonFrustum = 1;
static const uint kCullReasonLod = 2;          // クラスタ: LOD の切り口の外(ページ化は描かない段も)
static const uint kCullReasonContribution = 3;
static const uint kCullReasonOccluded = 4;     // 遮蔽(相 1 は退避、単相は捨てる)
static const uint kCullReasonBackface = 5;
static const uint kCullReasonFine = 6;         // ノード: 細かすぎ(下に切り口が無い)
static const uint kCullReasonCoarse = 7;       // ノード: 粗すぎ
static uint gCullReason = 0;

void CullResolvedSlot(uint slot, uint instanceIndex, inout uint2 visibleEntry, inout uint2 deferredEntry, inout uint rasterKind)
{
    gCullReason = kCullReasonNone;
    ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
    const uint4 visible = visibleInstances.Load4(instanceIndex * 16); // {lodOffset, lodCount, baseOffset, 0}
    const uint m = slot - visible.z;
    if (visible.y == 0 || m >= visible.y)
    {
        return; // 保険(単調 base + slot < totalSlots なら来ないはず)
    }

    const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, instanceIndex);
    const MeshletPrevTransform prevXf = LoadMeshletPrevTransform(gMeshletCull.prevInstancesSrv, instanceIndex); // occlusion 用(前フレーム空間)
    ByteAddressBuffer meshletData = instance.MeshletData();

    {
        const uint meshletIndex = visible.x + m;
        // スキン(変形)は cooked meshlet 球が嘘 → per-meshlet 判定をインスタンス球(swept・毎フレーム
        // 更新)で代用する(誤カリングゼロを最優先。将来: 影響ジョイント表で per-meshlet 復活)。
        const bool skinned = (instance.flags & kMeshletInstanceFlagSkinned) != 0;
        const float4 boundsLocal = skinned
            ? instance.boundsCenterRadius : LoadMeshletBoundsLocal(meshletData, meshletIndex);
        const uint4 header = LoadMeshletHeader(meshletData, meshletIndex); // {coneAxisCutoff, vertexOffset, triangleOffset, counts}

        const float3 centerWorld = TransformPoint(instance, boundsLocal.xyz);
        // 植生の風は頂点を動かす = 球を最大変位ぶん膨らませる(相2 と同じ契約)。
        const float radiusWorld = (boundsLocal.w + FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound))
            * instance.maxScale;
        if (!SphereInFrustum(centerWorld, radiusWorld))
        {
            gCullReason = kCullReasonFrustum;
            return; // frustum 外は常にカリング(空きマーカーが書かれる)
        }

        // **クラスタ LOD DAG cut**: 自グループは十分細かい(投影誤差 <= T)が親グループは粗すぎる
        // (投影誤差 > T)クラスタだけを描く = DAG を貫く 1 本の切り口。境界は共有グループ球で一致 → 亀裂なし。
        // T=lodPixelThreshold。root(parentError=FLT_MAX)は「親は常に粗すぎる」で自誤差だけで判定される。
        const bool paged = IsPagedMesh(meshletData, instance);
        if (instance.cullInfoOffsetBytes != 0 && (gMeshletCull.clusterLodEnabled != 0 || paged))
        {
            const ClusterCullInfo cull = LoadClusterCullInfo(meshletData, instance.cullInfoOffsetBytes, meshletIndex);
            // 旧ページ化 cook(LOD0 印なし)だけは閾値 0 の近似へ落ちる。新形式は下の明示 cut で LOD0 を選ぶ。
            const float threshold = gMeshletCull.clusterLodEnabled != 0 ? max(LodPixelThresholdOf(instance), 0.0) : 0.0;
            const float selfError = ProjectedClusterError(instance, cull.lodCenter, cull.lodRadius, cull.lodError);
            const bool isRoot = cull.parentError > 1e30; // 親無し = 常に粗すぎる
            const float parentError = isRoot ? 0.0 : ProjectedClusterError(instance, cull.parentCenter, cull.parentRadius, cull.parentError);
            if (paged)
            {
                // 常駐を考慮した切り口(MeshletCullMath の純関数。CPU テスト済み)。
                const uint4 streamHeader = LoadStreamHeader(meshletData, instance);
                const bool selfResident = IsPageResident(streamHeader.x, cull.selfPage);
                const bool childResident = IsPageResident(streamHeader.x, cull.childPage);
                const bool forceFinest = gMeshletCull.clusterLodEnabled == 0 && (streamHeader.w & kStreamHeaderFlagLeafMarker) != 0;
                const bool leaf = cull.childPage == kStreamingNoChild;
                // 誤差 0 の祖先でも葉まで降りる。未常駐の細部は要求し、その間は常駐している最細の切り口を描く。
                const uint cut = forceFinest
                    ? (selfResident && (leaf || !childResident) ? kClusterCutDraw : 0u)
                    : EvaluateClusterCut(selfError, parentError, isRoot, threshold, selfResident, childResident);
                // 要求・使用の印は遮蔽の判定より前に出す(粗い代用が自分の細部を遮蔽して要求が止まるのを避ける。§5.4)。
                // 目標の切り口にある(未常駐なら要求 / 常駐なら使用)か、実際に描く(使用)クラスタのページ。優先度 = 親の粗さ(px)。
                const bool ideal = forceFinest ? leaf : selfError <= threshold && (isRoot || parentError > threshold);
                if (ideal || (cut & kClusterCutDraw) != 0)
                {
                    EmitStreamingFeedback(streamHeader, cull.selfPage, selfResident, isRoot ? selfError : parentError);
                }
                if ((cut & kClusterCutDraw) == 0)
                {
                    gCullReason = kCullReasonLod;
                    return; // 描かない(未常駐 / 別の段が描く)
                }
            }
            else
            {
                const bool parentTooCoarse = isRoot || parentError > threshold;
                if (!(selfError <= threshold && parentTooCoarse))
                {
                    gCullReason = kCullReasonLod;
                    return; // この LOD レベルは cut の外(別レベルのクラスタが描く)
                }
            }
        }

        // 寄与カリング(クラスタが小さい)。LOD の切り口とストリーミングの印の後に置く(切り口の判定は変えない)。
        if (BelowMinContribution(radiusWorld))
        {
            gCullReason = kCullReasonContribution;
            return;
        }

        // occlusion は**前フレーム空間**で判定する(prev transform × prevViewProj × prev HZB)。
        // 静的シーンでは現 transform と一致するが、動体は前フレーム位置で prev HZB に写っている。
        // 今フレームの HZB(受光面の再投影。occlusionCurrentFrame)なら今フレームの球(視錐台と同じ centerWorld / radiusWorld)。
        const bool currentFrame = gMeshletCull.occlusionCurrentFrame != 0;
        const float3 centerPrevWorld = currentFrame ? centerWorld : TransformPointPrev(prevXf, boundsLocal.xyz);
        const float radiusPrevWorld = currentFrame ? radiusWorld
            : (boundsLocal.w + FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound)) * prevXf.maxScale; // 植生の風の膨張(視錐台・相2 と同じ契約)
        HzbProbe probe;
        bool occluded = IsOccludedByHzb(centerPrevWorld, radiusPrevWorld, probe);
        // 球で隠れていなければ細かい mip で判定し直す(r.VisBuffer.Occlusion.ProbeTexels。既定 4。debug は球の判定のまま)。
        // 頂点の矩形(VertexRefine)は呼び出し側のカーネルが、生き残りをグループで協調して判定する(ApplyVertexRefinePhase1)。
        if (!occluded && gMeshletCull.occlusionDebug == 0)
        {
            occluded = IsOccludedByRefinement(centerPrevWorld, radiusPrevWorld);
            // まだ隠れていなければ cook のクラスタの箱で(r.VisBuffer.Occlusion.ClusterBox)。変換は球と同じ時刻(currentFrame は今フレーム)。
            if (!occluded && gMeshletCull.occlusionClusterBox != 0)
            {
                occluded = currentFrame
                    ? IsOccludedByClusterBox(instance, meshletData, meshletIndex, boundsLocal,
                        instance.column0.xyz, instance.column1.xyz, instance.column2.xyz, instance.column3.xyz)
                    : IsOccludedByClusterBox(instance, meshletData, meshletIndex, boundsLocal,
                        prevXf.column0.xyz, prevXf.column1.xyz, prevXf.column2.xyz, prevXf.column3.xyz);
            }
        }
        // 単相(deferred 無し・非 debug): occluded は即カリング。二相/debug は下で振り分け(deferred/赤塗り)。
        if (occluded && gMeshletCull.occlusionDebug == 0 && gMeshletCull.deferredEnabled == 0)
        {
            gCullReason = kCullReasonOccluded;
            return;
        }

        // backface cone(meshoptimizer 規約の判定)。s8=127 は「常に可視」、非一様スケール(bit0)は軸が
        // 歪み、ミラー=負スケール(bit1)は面の向きが反転するので、どちらも省略(保守的に可視)。
        // 風で動く植生も省略する: 葉は重心まわりに回り幹は倒れるので、静止時のコーンで裏向きでも実際は表を向きうる
        // (無風なら有効のまま)。
        {
            const int axisX = (int(header.x << 24)) >> 24;
            const int axisY = (int(header.x << 16)) >> 24;
            const int axisZ = (int(header.x << 8)) >> 24;
            const int cutoff = (int(header.x)) >> 24;
            const bool windDeformed = (instance.flags & kMeshletInstanceFlagFoliageWind) != 0
                && gMeshletCull.foliageWindBound > 0.0;
            if (cutoff < 127 && gMeshletCull.coneCullEnabled != 0 && !windDeformed
                && (instance.flags & (kMeshletInstanceFlagNonUniformScale | kMeshletInstanceFlagMirrored
                    | kMeshletInstanceFlagSkinned)) == 0)
            {
                const float3 axisLocal = float3(axisX, axisY, axisZ) / 127.0;
                const float3 axisWorld = normalize(TransformDirection(instance, axisLocal));
                bool backfacing;
                if (gMeshletCull.orthoLod != 0)
                {
                    // 平行投影: 視線は全クラスタで一定(meshoptimizer の ortho 形 dot(view, axis) >= cutoff)。
                    backfacing = dot(gMeshletCull.viewForward, axisWorld) >= float(cutoff) / 127.0;
                }
                else
                {
                    const float3 toCenter = centerWorld - gMeshletCull.cameraPos;
                    backfacing = dot(toCenter, axisWorld) >= (float(cutoff) / 127.0) * length(toCenter) + radiusWorld;
                }
                // TwoSided スロット(Foliage.md M1)は裏向きでも描く(ラスタは cull None の別 dispatch)。
                // 判定は裏向きのクラスタだけ = スロットの追加ロードは裏向き かつ TwoSided がシーンにあるときだけ。
                // 多材質クラスタは「いずれかの範囲が TwoSided」で残す(保守的。MeshletMultiMaterialClusters.md R6)。
                if (backfacing && !MeshletAnySlotIsTwoSided(
                        gMeshletCull.slotsSrv, meshletData, instance, header, gMeshletCull.hasTwoSidedBuckets))
                {
                    gCullReason = kCullReasonBackface;
                    return;
                }
            }
        }

        // 決定的スロット: base + LOD 内 index(Σ選択LODメッシュレット数 ≤ ΣLOD0 = capacity で溢れない)。
        // 形式は {instanceIndex, meshletIndex} で固定(cook 済み resolve DXIL と共有する契約)。
        // 二相 render-once: cone を通った occluded は deferredList へ退避(相2 が hzb1 で再判定 = disocclusion)。
        // それ以外(可視・または debug で occluded を赤描画)は visibleList へ。
        if (occluded && gMeshletCull.deferredEnabled != 0 && gMeshletCull.occlusionDebug == 0)
        {
            gCullReason = kCullReasonOccluded;
            deferredEntry = uint2(instanceIndex, meshletIndex);
        }
        else
        {
            visibleEntry = uint2(instanceIndex, meshletIndex);
            rasterKind = kCompactKindHw;

            // ハイブリッド分類(SW/HW)は**ここで1回だけ**判定する。HW/SW ラスタが同じ式を別コンパイル単位で
            // 再計算すると、FMA 契約の差で閾値ちょうどのクラスタが「両方スキップ(穴)/両方描画」になりうる。
            // 出典: [Karis 2021] Nanite もクラスタカリング段で SW/HW ラスタのビンへ分類する(ラスタ側での
            // 再判定はしない)。判定箇所を 1 つにするのが二重描画/取りこぼしを構造的に防ぐ要。
            if (gMeshletCull.swPixelThreshold > 0.0)
            {
                // 平行投影は距離不変(radius × lodScale)。透視の式を流用すると遠景ほど「小さい」と誤分類され
                // 巨大クラスタが SW ラスタへ回る(ガードバンドで被覆が歪む+激重)。
                const float distance = gMeshletCull.orthoLod != 0
                    ? 1.0 : max(length(centerWorld - gMeshletCull.cameraPos) - radiusWorld, 1e-3);
                const float projectedRadius = radiusWorld * ResolveLodScale() / distance;
                // Masked スロットは常に HW(マスク評価はラスタ PS で行う契約。SW/CS では discard 不可)。
                // 多材質クラスタは「いずれかの範囲が Masked → クラスタごと HW」(SW と HW に分担しない = 可視リストは 1 クラスタ 1 スロット。R6)。
                const bool masked = MeshletAnySlotIsMasked(
                    gMeshletCull.slotsSrv, meshletData, instance, header, gMeshletCull.hasMaskedBuckets);
                const bool sw = !masked && projectedRadius < gMeshletCull.swPixelThreshold;
                // 疎の slotClass(スロット並列)は平らな経路の呼び出し側(CsMeshletCull)が書く。木の経路は担当を生存の一覧に持つ。
                rasterKind = sw ? kCompactKindSw : kCompactKindHw;
                if (sw)
                {
                    MarkSwClusterTiles(instance, boundsLocal);
                }
            }
        }
        if (gMeshletCull.occlusionDebug != 0)
        {
            // debug: このスロットの occlusion 判定を記録(DebugView 13 が赤で塗る)。
            RWByteAddressBuffer occludedFlags = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.occludedFlagsUav;
            occludedFlags.Store(slot * 4, occluded ? 1u : 0u);

            // debug: occlusion 判定の**集計**(固定 256B)。CPU が readback して 1 行ログ。
            // レイアウト(byte): 0=occludedCount 4=testedCount 8=reason1 12=reason3 16=reason4
            //   20=sampleCount 24=minFarthest 28=maxFarthest 32=minNearest 36=maxNearest
            //   40..87=mip histogram[0..11](occluded のみ) 96..=sample record×4(各32B)
            AccumulateOcclusionProbe(probe, occluded);
            // 診断(r.VisBuffer.OcclusionDebug 2): 代わりの判定の結果も書く(透視の主ビューだけ)。
            if (gMeshletCull.occlusionClassify != 0 && gMeshletCull.orthoLod == 0 && gMeshletCull.occlusionOrtho == 0)
            {
                WriteOcclusionClass(slot, instanceIndex, instance, prevXf, meshletData, header,
                    centerPrevWorld, radiusPrevWorld, occluded, probe.reason);
            }
        }
    }
}

// 相 1 の生き残りを頂点の矩形で判定し直す(r.VisBuffer.Occlusion.VertexRefine。グループの全スレッドが呼ぶ)。隠れていれば、二相は退避へ移し
// (相 2 が今フレームの Hi-Z で判定し直す)、単相は落とす。debug は判定を記録するだけなので触らない。
void ApplyVertexRefinePhase1(inout uint2 visibleEntry, inout uint2 deferredEntry, inout uint rasterKind, uint threadInGroup)
{
    const bool pending = visibleEntry.y != kEmptyMeshlet && gMeshletCull.occlusionDebug == 0;
    if (IsOccludedByVertexRefineGroup(pending, visibleEntry, gMeshletCull.occlusionCurrentFrame == 0, threadInGroup))
    {
        if (gMeshletCull.deferredEnabled != 0)
        {
            deferredEntry = visibleEntry;
        }
        visibleEntry = uint2(0, kEmptyMeshlet);
        rasterKind = kCompactKindNone;
    }
}

// ブロック(= グループ)の生存数 {HW 担当の数, SW 担当の数} を blockSumsUav(8B / ブロック)へ書く。各スレッドが自分の担当
// (kCompactKind*)を groupshared へ置き、同期の後にスレッド 0 が数える。
// **グループ内の全スレッドが呼ぶこと**(中で GroupMemoryBarrierWithGroupSync を通る = 手前でスレッドごとの早期 return をしない)。
void StoreBlockLiveCount(uint block, uint threadInGroup, uint kind)
{
    gCompactFlags[threadInGroup] = kind;
    GroupMemoryBarrierWithGroupSync();
    if (threadInGroup == 0 && block < (gMeshletCull.visibleMeshletCapacity + 63) / 64)
    {
        uint2 sums = uint2(0, 0);
        for (uint i = 0; i < 64; ++i)
        {
            sums.x += gCompactFlags[i] == kCompactKindHw ? 1u : 0u;
            sums.y += gCompactFlags[i] == kCompactKindSw ? 1u : 0u;
        }
        RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
        blockSums.Store2(block * 8, sums);
    }
}

[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletCull(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // dispatch は 2D タイル化(65535 上限対策)。**1 スレッド = 1 スロット**の完全均等割り(グループ数 = ceil(合計スロット数 / 64)。
    // scan が cullDispatchArgs へ書く = DispatchIndirect)。「1 グループ = 1 インスタンス」はメッシュレット数の
    // インスタンス間格差でワークバランスが崩れる(RE ENGINE 実測 10 倍差)ため廃止。
    // スロット = base + LOD 内 index の決定的割り当ては不変(処理の分配が変わるだけで書き先は同じ)。
    //
    // **予約スロットの全部へ必ず書く**(通った = エントリ / 落ちた・ブロックの端数 = 空きマーカー)。先に全域をクリアするパスが
    // 要らない。同じグループでブロックの生存数も数える(詰めの計数パスを兼ねる)。詰めの走査・散布と相2 は予約スロットの範囲
    // (counters[4])だけを読むので、その外は未初期化のままでよい。
    const uint block = FlatTiledGroupIndex(groupId);
    const uint slot = block * 64 + gtid.x;
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    // 判定するのは容量までのスロットだけ: 予約が容量を超えても、容量の外は可視リストへ書けず(判定しても捨てるだけ)、
    // slotClass・occludedFlags・slotInstance(順序なし)も容量ぶんしか無い。
    const uint totalSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    uint2 visibleEntry = uint2(0, kEmptyMeshlet);
    uint2 deferredEntry = uint2(0, kEmptyMeshlet);
    uint rasterKind = kCompactKindNone;
    if (slot < totalSlots)
    {
        CullSlot(slot, visibleEntry, deferredEntry, rasterKind);
    }
    ApplyVertexRefinePhase1(visibleEntry, deferredEntry, rasterKind, gtid.x); // グループの全スレッド(分岐の外)
    if (slot < gMeshletCull.visibleMeshletCapacity)
    {
        RWByteAddressBuffer visibleList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleListUav;
        visibleList.Store2(slot * 8, visibleEntry);
        if (gMeshletCull.swPixelThreshold > 0.0 && visibleEntry.y != kEmptyMeshlet)
        {
            // ハイブリッド分類の疎の表(詰めの散布が読む)。判定は CullResolvedSlot の 1 か所。
            RWByteAddressBuffer slotClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.slotClassUav;
            slotClass.Store(slot * 4, rasterKind == kCompactKindSw ? 1u : 0u);
        }
        if (gMeshletCull.deferredEnabled != 0)
        {
            RWByteAddressBuffer deferred = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredListUav;
            deferred.Store2(slot * 8, deferredEntry);
        }
    }
    if (gMeshletCull.countLiveInCull != 0) // 定数 = グループ内で一様
    {
        // 2 区画に詰めない構成では全部 HW 担当として数える(並びは今までどおり予約スロット順の 1 本)。
        const uint kind = visibleEntry.y == kEmptyMeshlet ? kCompactKindNone
            : (gMeshletCull.partitionByRasterClass != 0 ? rasterKind : kCompactKindHw);
        StoreBlockLiveCount(block, gtid.x, kind);
    }
}

// 二相 render-once の相2 の 1 スロット: 相1 の退避リストのエントリを **今フレーム Hi-Z(hzb1)** で再判定する。
// まだ隠れている = 空きマーカー。今フレームで見える(disoccluded)= エントリを返す(復活)。
bool RecheckDeferredEntry(uint2 entry)
{
    const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, entry.x);
    ByteAddressBuffer meshletData = instance.MeshletData();
    // 相1(CsMeshletCull)と同じバウンズ契約であること: スキンは cooked meshlet 球が嘘なので
    // インスタンス球(swept)で代用する。相1 と違う球で再判定すると、変形後ジオメトリを含まない
    // 球が「まだ隠れている」と誤判定し、disocclusion フレームでスキンメッシュに穴が開く。
    const bool skinned = (instance.flags & kMeshletInstanceFlagSkinned) != 0;
    const float4 boundsLocal = skinned
        ? instance.boundsCenterRadius : LoadMeshletBoundsLocal(meshletData, entry.y);
    const float3 centerWorld = TransformPoint(instance, boundsLocal.xyz);
    const float radiusWorld = (boundsLocal.w + FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound))
        * instance.maxScale;

    HzbProbe probe;
    bool stillOccluded = IsOccludedByHzb(centerWorld, radiusWorld, probe); // hzb1(定数)で再判定
    // 相1 と同じ判定の段(細かい mip)を今フレームの球で(相1 で落とした物を、従来の球で全部復活させない)。頂点の矩形は呼び出し側の
    // カーネルがグループで協調して判定する。
    if (!stillOccluded)
    {
        stillOccluded = IsOccludedByRefinement(centerWorld, radiusWorld);
    }
    // 相1 と同じ段の箱の判定を今フレームの変換で(r.VisBuffer.Occlusion.ClusterBox)。
    if (!stillOccluded && gMeshletCull.occlusionClusterBox != 0)
    {
        stillOccluded = IsOccludedByClusterBox(instance, meshletData, entry.y, boundsLocal,
            instance.column0.xyz, instance.column1.xyz, instance.column2.xyz, instance.column3.xyz);
    }
    return !stillOccluded;
}

// 疎の退避リスト(平らな経路)の 1 スロット。
uint2 RecheckDeferredSlot(uint slot)
{
    ByteAddressBuffer deferred = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.deferredListSrv;
    const uint2 entry = deferred.Load2(slot * 8); // {instanceIndex, meshletIndex}
    if (entry.y == kEmptyMeshlet)
    {
        return uint2(0, kEmptyMeshlet); // 相1 で退避されなかったスロット
    }
    return RecheckDeferredEntry(entry) ? entry : uint2(0, kEmptyMeshlet);
}

// 二相 render-once の相2: 相1 の deferredList(相1 で occluded だったクラスタ)を再判定し、生き残りを visibleList2 へ書く。
// 復活分は**相2 の追記詰め(compactAppendMode)**が相1の密リスト末尾へ載せる(リゾルブ/ラスタは密リストだけを読む)。
// 1 スレッド = 1 スロット。hzb1/現フレーム行列は定数(gMeshletCull.hzbSrv/prevViewProj)で与える。
// 読むのは相1 が書いた予約スロットの範囲(counters[4])だけ。同じグループでブロックの復活数も数える(詰めの計数を兼ねる)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsDeferredCull(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    // 2D タイル化 dispatch(65535 上限対策)のフラット index。
    const uint block = FlatTiledGroupIndex(groupId);
    const uint slot = block * 64 + gtid.x;
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    const uint reservedSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    if (block * 64 >= reservedSlots)
    {
        return; // 予約の外のブロック(グループ一様条件なので barrier 前の return が安全)
    }
    uint2 result = uint2(0, kEmptyMeshlet);
    if (slot < reservedSlots)
    {
        result = RecheckDeferredSlot(slot);
    }
    // 復活した物を頂点の矩形で判定し直す(今フレームの変換。グループの全スレッド)。
    if (IsOccludedByVertexRefineGroup(result.y != kEmptyMeshlet, result, false, gtid.x))
    {
        result = uint2(0, kEmptyMeshlet);
    }
    if (slot < gMeshletCull.visibleMeshletCapacity)
    {
        RWByteAddressBuffer visibleList2 = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleList2Uav;
        visibleList2.Store2(slot * 8, result);
    }
    StoreBlockLiveCount(block, gtid.x, result.y != kEmptyMeshlet ? kCompactKindHw : kCompactKindNone); // 復活分は全部 HW 担当
}

// ============================================================================
// スロット詰め(compaction)3 パス。**決定的 2-pass プレフィックス和**でカリング通過分だけを密な
// リストへ詰め、ラスタのグループ数を「予約スロット総数(DAG は可視インスタンスの全クラスタ =
// 実描画の数倍)」から「実際に描くクラスタ数」へ縮める。
//
// **アトミック追記は使わない**(追記順=ワープスケジューリング依存で payload 順が毎フレーム変わり、
// 深度タイの勝者が入れ替わってちらつく — 過去に踏んで決定的スロットへ根治した経緯)。プレフィックス和は
// **単調写像 = 生存クラスタの相対順序を厳密に保存**するため、詰め後も深度タイの勝者は安定する。
// 密リストの形式は {instanceIndex, meshletIndex} のまま(cook 済み resolve DXIL と共有する凍結契約)。
// occlusionDebug は疎 index 前提のフラグがあるため詰めずに従来経路を使う。
//
// **密リストは全域クリアしない**。読み手(HW / SW ラスタ・影・velocity)は「起動したグループのうち生存数を超える位置は
// 空きマーカー」を前提にしている。起動グループ数は 2D タイル化で 4,096 の倍数へ切り上がるので、走査パスが
// 生存数の直後から切り上げ位置までだけ空きマーカーで埋める(最大 4,095 エントリ)。payload の slot から読む経路
// (リゾルブ・ピッキング等)は必ず生存スロットを読む。
// ============================================================================

// パス1(計数)は無い: ブロック(64 スロット)毎の生存数は判定パス(CsMeshletCull / CsDeferredCull)が blockSums へ書く。

// 詰めの仕上げ(CsMeshletCompactScan / CsMeshletBitScan 共用): 密リストの起動端数の空きマーカー、ラスタの起動引数、counters。
// 全スレッドが呼ぶ(端数の埋めをスレッドで分担する)。
void FinishCompaction(uint tid, uint totalHw, uint totalSw, RWByteAddressBuffer counters)
{
    // 密リストの並び = [HW 担当 totalHw 個][SW 担当 totalSw 個](2 区画に詰めない構成では totalSw = 0)。
    const uint total = totalHw + totalSw;
    // 密リストの起動端数を空きマーカーで埋める。読み手は生存数ぶんのグループを 2D タイル(幅 kDispatchTileWidth)で起動する:
    // 数 <= 幅 ならちょうどその数、超えると幅の倍数へ切り上がる。全数を回す読み手(velocity など)は [0, 切り上げ(total))、
    // SW ラスタは totalHw から [totalHw, totalHw + 切り上げ(totalSw)) を読むので、total から先の両方の端数を埋める
    // (どちらも total から始まり長さは幅 - 1 以下 = 1 スレッド 4 エントリ × kScanThreads で足りる)。
    // HW ラスタの端数 [totalHw, 切り上げ(totalHw)) には SW 担当のエントリが見える。HW ラスタは分類を見て読み飛ばす。
    // 相2(追記)の密リスト上の位置は相1 の生存数(counters[8])から始まる。
    {
        const uint launchedAll = total <= kDispatchTileWidth
            ? total : (total + kDispatchTileWidth - 1) / kDispatchTileWidth * kDispatchTileWidth;
        const uint launchedSw = totalSw <= kDispatchTileWidth
            ? totalSw : (totalSw + kDispatchTileWidth - 1) / kDispatchTileWidth * kDispatchTileWidth;
        const uint launched = max(launchedAll, totalHw + launchedSw);
        const uint listBase = gMeshletCull.compactAppendMode != 0 ? counters.Load(8) : 0;
        RWByteAddressBuffer compacted = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedListUav;
        for (uint k = 0; k < 4; ++k)
        {
            const uint local = total + tid * 4 + k;
            const uint index = listBase + local;
            if (local < launched && index < gMeshletCull.visibleMeshletCapacity)
            {
                compacted.Store2(index * 8, uint2(0, kEmptyMeshlet));
            }
        }
    }
    if (tid != 0)
    {
        return;
    }
    // ラスタ(HW DispatchMesh / SW DispatchIndirect)のグループ数 = 生存クラスタ数(2D タイル化)。
    // 相1: CsMeshletCullScan が書いた「予約スロット総数」を上書きする。相2(append)は相2専用 args。
    RWByteAddressBuffer dispatchArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.meshDispatchArgsUav;
    dispatchArgs.Store3(0, TiledDispatchMeshArgs(total)); // DispatchMesh の総数上限で頭打ち
    if (gMeshletCull.partitionByRasterClass != 0)
    {
        // 区画ごとの起動引数(HW ラスタ = [0, totalHw)、SW ラスタ = [totalHw, total))。
        RWByteAddressBuffer hwArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwDispatchArgsUav;
        hwArgs.Store3(0, TiledDispatchMeshArgs(totalHw)); // HW ラスタ = DispatchMesh
        RWByteAddressBuffer swArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swDispatchArgsUav;
        const uint swPerGroup = max(gMeshletCull.swClustersPerGroup, 1u);
        const uint swGroups = (totalSw + swPerGroup - 1) / swPerGroup;
        swArgs.Store3(0, uint3(min(swGroups, kDispatchTileWidth),
            (swGroups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1));
        if (gMeshletCull.compactAppendMode == 0 && gMeshletCull.swTileWidth != 0 && gMeshletCull.swTileHeight != 0
            && gMeshletCull.swTileArgsUav != 0xFFFFFFFFu)
        {
            // 部分クリアと合成の引数も、最終 SW 件数が確定した同じパスで作る。
            // SW が空なら dispatch.x / instanceCount = 0。別パスで counters を読み直す必要はない。
            const uint tileCount = ((gMeshletCull.swTileWidth + 31u) / 32u) * ((gMeshletCull.swTileHeight + 31u) / 32u);
            const uint groups = totalSw != 0 ? tileCount : 0u;
            RWByteAddressBuffer tileArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swTileArgsUav;
            tileArgs.Store3(0, uint3(min(groups, kDispatchTileWidth), max((groups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1u), 1));
            tileArgs.Store(12, 0u); // 未使用の詰め物も初期化し、readback の全 32 B を決定的にする。
            tileArgs.Store4(16, uint4(6, groups, 0, 0));
        }
    }
    if (gMeshletCull.compactAppendMode != 0)
    {
        // 相2(追記詰め): counters[8] は相1の生存数のまま**保持**(散布の追記ベース+相2ラスタの
        // slotBase として読まれる)。復活数は byte12 へ(デバッグ/readback 用)。
        counters.Store(12, total);
    }
    else
    {
        // 相1/単相: counters[byte8] = 生存クラスタ数(相2の追記ベース+デバッグ/readback 用)。
        // counters[byte16] = HW 担当の数(= SW 区画の先頭。散布と SW ラスタが読む。2 区画に詰めない構成では生存数と同じ)。
        counters.Store(8, total);
        counters.Store(16, totalHw);
    }
}

// パス2: ブロック生存数の排他プレフィックス和(in-place)+ **ラスタ dispatch 引数を生存数で上書き**。
// 1 グループ並列(CsMeshletCullScan と同型)。ブロック数 = ceil(capacity/64)(capacity 2^22 で 65536)。
[numthreads(kScanThreads, 1, 1)]
[shader("compute")]
void CsMeshletCompactScan(uint3 gtid : SV_GroupThreadID)
{
    const uint tid = gtid.x;
    RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.countersUav;
    // 判定パスが生存数を書いたのは予約スロットの範囲のブロックだけ(その外は未初期化)。
    const uint reservedSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    const uint2 range = ScanChunkRange(tid, (reservedSlots + 63) / 64);
    uint2 localSum = uint2(0, 0); // {HW 担当, SW 担当}
    for (uint b = range.x; b < range.y; ++b)
    {
        localSum += blockSums.Load2(b * 8);
    }
    // 担当ごとに排他プレフィックス和。GroupExclusiveScan は groupshared を使い回すので、1 本目の結果をローカルへ取り終えてから
    // 全スレッドで同期して 2 本目へ進む(同期が無いと、先に進んだ wave が 1 本目の合計を読む前の配列を上書きしうる)。
    uint totalHw;
    uint prefixHw = GroupExclusiveScan(tid, localSum.x, totalHw);
    GroupMemoryBarrierWithGroupSync();
    uint totalSw;
    uint prefixSw = GroupExclusiveScan(tid, localSum.y, totalSw);
    for (uint b = range.x; b < range.y; ++b)
    {
        const uint2 count = blockSums.Load2(b * 8);
        blockSums.Store2(b * 8, uint2(prefixHw, prefixSw)); // 排他プレフィックス(ブロックの詰め先ベース)。自チャンクだけを書く
        prefixHw += count.x;
        prefixSw += count.y;
    }
    FinishCompaction(tid, totalHw, totalSw, counters);
}

// パス3: 散布。詰め先 = ブロックのベース(パス2)+ ブロック内の排他プレフィックス(groupshared)。
// hybrid 時は slotClass も同じ index で詰める。詰め先はスロット順の単調写像 = 決定的・順序保存。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletCompactScatter(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint block = FlatTiledGroupIndex(groupId);
    // 候補リストと blockSums が有効なのは予約スロットの範囲だけ(判定パスが書いた範囲)。
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    const uint reservedSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    if (block * 64 >= reservedSlots)
    {
        return; // 予約の外・タイル化の端数グループ(グループ一様条件)
    }
    const uint slot = block * 64 + gtid.x;

    RWByteAddressBuffer candidates = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.visibleListUav;
    uint2 entry = uint2(0, kEmptyMeshlet);
    if (slot < reservedSlots)
    {
        entry = candidates.Load2(slot * 8);
    }
    // 担当(判定パスが数えたのと同じ規則): 2 区画に詰める構成だけ疎の分類を読む。それ以外は全部 HW 担当。
    uint kind = kCompactKindNone;
    if (entry.y != kEmptyMeshlet)
    {
        kind = kCompactKindHw;
        if (gMeshletCull.partitionByRasterClass != 0)
        {
            RWByteAddressBuffer sparseClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.slotClassUav;
            kind = sparseClass.Load(slot * 4) != 0 ? kCompactKindSw : kCompactKindHw;
        }
    }
    gCompactFlags[gtid.x] = kind;
    GroupMemoryBarrierWithGroupSync();

    if (entry.y == kEmptyMeshlet)
    {
        return;
    }
    uint localPrefix = 0; // ブロック内で、自分より前にある同じ担当の数
    for (uint i = 0; i < gtid.x; ++i)
    {
        localPrefix += gCompactFlags[i] == kind ? 1u : 0u;
    }
    RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
    const uint2 blockBase = blockSums.Load2(block * 8); // {HW 担当の先頭, SW 担当の先頭(SW 区画の中での位置)}
    // 密リスト = [HW 担当][SW 担当]。SW 区画は HW 担当の総数(counters[16])から始まる。区画の中は予約スロット順。
    uint outIndex = kind == kCompactKindSw ? counters.Load(16) + blockBase.y + localPrefix : blockBase.x + localPrefix;
    if (gMeshletCull.compactAppendMode != 0)
    {
        // 相2(追記詰め): 相1の密リスト末尾へ載せる(outIndex += 相1生存数)。n1+n2 <= 予約スロット総数
        // <= capacity(可視/退避は排他・復活⊆退避)なので溢れない。
        outIndex += counters.Load(8);
    }

    RWByteAddressBuffer compacted = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedListUav;
    compacted.Store2(outIndex * 8, entry);
    if (gMeshletCull.swPixelThreshold > 0.0 && gMeshletCull.compactAppendMode != 0)
    {
        // hybrid の二相の相2: 復活は全部 HW 担当(RenderPipeline.md §2-1-l)。疎の分類は退避のスロットに書かれていないので読まない。
        RWByteAddressBuffer compactedClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedClassUav;
        compactedClass.Store(outIndex * 4, 0u);
    }
    else if (gMeshletCull.swPixelThreshold > 0.0)
    {
        RWByteAddressBuffer slotClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.slotClassUav;
        RWByteAddressBuffer compactedClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedClassUav;
        compactedClass.Store(outIndex * 4, slotClass.Load(slot * 4));
    }
}

// ============================================================================
// 階層カリング = 段ごとの走査と bit の詰め(Docs/Design/MeshletHierarchyCull.md §8)。予約(スロット番号)は従来どおり。
//   seed(1 スレッド = 1 インスタンス: 段ごとの木の根を判定して積む / 木を使わないインスタンスは予約範囲の塊を積む)
//   → 段 k(1 スレッド = 一覧の 1 件: 塊・葉はクラスタを仕事の一覧へ、内部ノードは子を判定して次の段へ。DispatchIndirect)× 段数
//   → 判定(CsMeshletCullWork: 仕事 1 件 = 1 スレッド。結果はスロットの bit と生存 / 退避の一覧)
//   → BitScan(1 グループ: 語ごとの popcount の排他プレフィックス + 起動引数)→ BitScatter(生存 1 件 = 1 スレッド: 密リストへ)。
// 次の段の起動引数は段のカーネルの最後のグループが書く(完了数のアトミック)。カウンタの読みは全部アトミック。
// ============================================================================
// 一覧の種別ビット: 立っていれば木を使わないインスタンスの予約範囲の塊(下位 31 bit = 塊の番号)、立っていなければ木のノード番号。
// 塊の番号は容量(MeshletScene の上限 2^23 スロット)/ 64 < 2^17、ノード番号はクラスタ数未満 = どちらも 31 bit に収まる。
static const uint kHierarchyRangeLeafBit = 0x80000000u;
// 印だけの走査(ノードの遮蔽の相 2・ページ化メッシュ): 隠れたままのノードの下を判定せずに辿り、葉(= DAG の 1 グループ = 1 ページ)の
// 常駐ページに使用の印を付ける(隠れている間に追い出されない)。ノード番号はクラスタ数未満 < 2^30。
static const uint kHierarchyStampOnlyBit = 0x40000000u;
static const uint kHierarchyNodeStrideBytes = 48; // MeshletHierarchyNode(meshlet_hierarchy::kFormatVersion 4): {球 16, 誤差 8, firstChild, childCount, memberOffset, memberCount, pad 8}
static const uint kHierarchyFormatVersion = 4;    // meshlet_hierarchy::kFormatVersion(違う版の木は使わない = 予約範囲の塊で判定)
// 予約範囲を表す葉(木を使わないインスタンス)= 64 クラスタの塊 1 つ。
static const uint kHierarchyRangeChunk = 64;
// 段のカーネル: 8 レーン = 一覧の 1 件(レーン = 子。木の幅 = 8)。1 グループ 64 スレッド = 8 件。
static const uint kHierarchyLevelLanes = 8;
static const uint kHierarchyLevelItemsPerGroup = 64 / kHierarchyLevelLanes;
// 生存の一覧の担当ビット(インスタンス側の最上位。インスタンス数 < 2^31)。
static const uint kSurvivorSwBit = 0x80000000u;

// hierCounters(256 B)のレイアウト(byte)。C++ の kHierCounter* と一致。
static const uint kHierCounterLeaves = 0;     // メンバーを積んだ葉の数(統計)
static const uint kHierCounterWork = 4;       // 仕事(判定するクラスタ)の数
static const uint kHierCounterSurvivors = 8;  // 相 1 の生存(見えたもの)の数
static const uint kHierCounterDeferred = 12;  // 相 1 で退避した数
static const uint kHierCounterRevived = 16;   // 相 2 の復活(生存の一覧 2)の数
static const uint kHierCounterDeferredNodes = 20; // 相 1 で遮蔽により退避したノードの数(hierarchyNodeOcclusion)
// hierarchyNodeOcclusion の bit(C++ の kNodeOcclusion* と一致)。
static const uint kNodeOcclusionDefer = 1;
static const uint kNodeOcclusionPaged = 2;
static const uint kNodeOcclusionPhase2 = 4;
static const uint kHierCounterLevelBase = 32; // + 4 × 段: 段の一覧の件数(seed が書くのは段 0 の一覧)
static const uint kHierCounterDoneBase = 96;  // + 4 × 段: 段の完了グループ数(seed = 段 0)
static const uint kHierarchyMaxLevels = 16;   // 段の上限(木の深さ ≤ meshlet_hierarchy::kMaxDepth = 15 → 段数 ≤ 16)
// 統計(stats.MicroPoly / stats.Meshlet。描画には使わない。相 2 で消さない = 相 2 の後は相 1 + 相 2 の累計)。DoneBase + 4 × 段の後ろ。
static const uint kHierCounterNodeTests = 160;        // 判定したノードの数(根を含む。落ちた子も数える = 判定の手間。印だけの走査は数えない)
static const uint kHierCounterInstancesVisible = 164; // 相 1 で根が残ったインスタンス(LOD・視錐台・遮蔽を通った根が 1 本以上。木を使わないインスタンスも数える)
static const uint kHierCounterRootsRevived = 168;     // 相 2 で今フレームの Hi-Z で見えた根(= 相 1 で遮蔽により退避したインスタンス単位の復活)
static const uint kHierCounterNodeVisits = 172;       // 訪ねたノードの数 = 判定に残って処理されたノード(根を含む。葉も含む。表とログの NodeVisits は
                                                       // これから葉 kHierCounterLeaves を引いた内部ノード = UE の NaniteStats と同じ数え方。MeshletCookQuality.md §80.3)
// 落ちた理由(統計。相 2 で消さない = 累計)。ノード: 細かすぎ / 粗すぎ / 視錐台 / 寄与 / 遮蔽。クラスタ(判定 = Candidates): 視錐台 / LOD / 寄与 / 遮蔽 / 裏向き。
static const uint kHierCounterNodeReasonBase = 176;   // + 4 × {0 細かすぎ, 1 粗すぎ, 2 視錐台, 3 寄与, 4 遮蔽}
static const uint kHierCounterClusterReasonBase = 196; // + 4 × {0 視錐台, 1 LOD, 2 寄与, 3 遮蔽, 4 裏向き, 5 頂点の矩形, 6 判定しなかった}
                                                        // 相 1 の恒等式: kHierCounterWork = この 7 つの和 + kHierCounterSurvivors(MeshletCookQuality.md §86)
// 起動引数は 16 B のバッファを段ごと・判定・散布・相 2 で分ける(間接引数として読むバッファを同じディスパッチの中で UAV として書かない)。

// 投影誤差の下限(ノードの球の中のどのクラスタの投影誤差もこれ以上): 透視は最も遠い点の距離で割る。平行投影は距離を使わない。
float ProjectedClusterErrorLowerBound(MeshletInstanceRecord instance, float3 centerLocal, float radiusLocal, float errorLocal)
{
    if (gMeshletCull.orthoLod != 0)
    {
        return ProjectClusterErrorOrthoPx(ResolveLodScale(), errorLocal * instance.maxScale);
    }
    const float3 centerWorld = TransformPoint(instance, centerLocal);
    const float farthest = length(centerWorld - gMeshletCull.cameraPos) + radiusLocal * instance.maxScale;
    return errorLocal * instance.maxScale * gMeshletCull.lodScale / max(farthest, 1e-3);
}

// メッシュの木(メッシュレコードの byte 72 = メッシュレット SRV からの相対。0 = 木なし)。凍結契約の共有ローダは変えずに生で読む。
uint LoadHierarchyOffset(MeshletInstanceRecord instance)
{
    ByteAddressBuffer meshes = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.meshesSrv;
    return meshes.Load(instance.meshIndex * kMeshletMeshStrideBytes + 72);
}

// このインスタンスで木を使うか(クラスタ単位の切り口を判定しているときだけ)と、切り口の実効閾値(CullSlot と同じ)。
bool UsesHierarchy(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, out uint hierarchyOffset, out float threshold)
{
    hierarchyOffset = LoadHierarchyOffset(instance);
    const bool paged = IsPagedMesh(meshletData, instance);
    threshold = gMeshletCull.clusterLodEnabled != 0 ? max(LodPixelThresholdOf(instance), 0.0) : 0.0;
    return hierarchyOffset != 0 && instance.cullInfoOffsetBytes != 0 && (gMeshletCull.clusterLodEnabled != 0 || paged)
        && meshletData.Load(hierarchyOffset + 12) == kHierarchyFormatVersion;
}

// 木のノード列の先頭(byte)。
uint HierarchyNodesOffset(ByteAddressBuffer meshletData, uint hierarchyOffset)
{
    return hierarchyOffset + ((4u + meshletData.Load(hierarchyOffset + 0) + 1u + 3u) & ~3u) * 4u;
}

// インスタンスごとに決まる、ノードの判定の条件。
struct HierarchyPruneContext
{
    float threshold;      // 切り口の実効閾値
    bool prune;           // 枝を捨てるか(モード 2 = 捨てない)
    bool pruneFine;       // 明示 LOD0 固定では誤差 0 の祖先があっても葉を残す
    bool pruneCoarse;     // 「粗すぎ」で捨てるか(ページ化メッシュは捨てない = 粗いクラスタを代わりに描く)
    bool pruneBounds;     // 視錐台・寄与で捨てるか(スキンのインスタンスは捨てない = クラスタの判定がインスタンス球で代用する契約)
    bool pruneContribution; // 寄与で捨てるか(要求を出すビューは捨てない = 印は寄与の判定より前に出す契約。C++ が定数で決める)
    float windSlack;      // 風の膨張(局所。maxScale を掛ける前)
};

HierarchyPruneContext MakePruneContext(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, float threshold)
{
    HierarchyPruneContext ctx;
    ctx.threshold = threshold;
    ctx.prune = gMeshletCull.hierarchyPrune != 0;
    ctx.pruneFine = gMeshletCull.clusterLodEnabled != 0 || (LoadStreamHeader(meshletData, instance).w & kStreamHeaderFlagLeafMarker) == 0;
    ctx.pruneCoarse = !IsPagedMesh(meshletData, instance);
    ctx.pruneBounds = (instance.flags & kMeshletInstanceFlagSkinned) == 0;
    ctx.pruneContribution = gMeshletCull.hierarchyPruneContribution != 0;
    ctx.windSlack = FoliageWindBoundsSlack(instance, gMeshletCull.foliageWindBound);
    return ctx;
}

// ノード 1 つを残すか(§8.1)。球は下の全クラスタの LOD 球・親の球・描画の球を包む(形式の版 3)ので、どの条件も平らな判定より保守的。
bool KeepHierarchyNode(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, uint nodeBase, HierarchyPruneContext ctx)
{
    gCullReason = kCullReasonNone;
    if (!ctx.prune)
    {
        return true;
    }
    const float4 sphere = asfloat(meshletData.Load4(nodeBase));
    const uint2 errors = meshletData.Load2(nodeBase + 16); // {maxParentError, minSelfError}
    if (ctx.pruneFine && ProjectedClusterError(instance, sphere.xyz, sphere.w, asfloat(errors.x)) <= ctx.threshold)
    {
        gCullReason = kCullReasonFine;
        return false; // 細かすぎ: 下のどのグループの親の誤差も閾値以下 = 切り口にならない
    }
    if (ctx.pruneCoarse && ProjectedClusterErrorLowerBound(instance, sphere.xyz, sphere.w, asfloat(errors.y)) > ctx.threshold)
    {
        gCullReason = kCullReasonCoarse;
        return false; // 粗すぎ: 下のどのクラスタの自分の誤差も閾値より大きい
    }
    if (ctx.pruneBounds)
    {
        const float3 centerWorld = TransformPoint(instance, sphere.xyz);
        const float radiusWorld = (sphere.w + ctx.windSlack) * instance.maxScale;
        // FP の余裕: 実数では入れ子の球に単調でも、float の丸め(大きなワールド座標の内積)で境界が数 ulp ずれる。ノードの方を常に
        // 保守的にする(視錐台は半径を足し、寄与は半径を大きく見る)。
        const float margin = (length(centerWorld) + radiusWorld) * 4e-6;
        if (!SphereInFrustum(centerWorld, radiusWorld + margin))
        {
            gCullReason = kCullReasonFrustum;
            return false;
        }
        if (ctx.pruneContribution && BelowMinContribution(radiusWorld * (1.0 + 4e-6)))
        {
            gCullReason = kCullReasonContribution;
            return false;
        }
    }
    return true;
}

// ノードの遮蔽(hierarchyNodeOcclusion)。ノードの球は下の全クラスタの球を包む(形式の版 3)= ノードが Hi-Z に隠れるなら、下のどのクラスタの
// 球も同じ Hi-Z に隠れる(小さい矩形は同じか細かい mip = 最遠は同じか手前)。だから相 1 でノードを退避しても、相 1 / 相 2 で描く集合は
// クラスタで退避したときと変わらない(画は同じ)。相 1 は前フレームの空間(前の変換 × prevViewProj × 前の Hi-Z)、相 2 は今フレームの球と
// hzb1(prevViewProj に今の行列が入っている)。スキン(球を信用しない)と、既定ではページ化メッシュ(遮蔽の前に要求を出す契約)は判定しない。
bool HierarchyNodeOccluded(MeshletInstanceRecord instance, ByteAddressBuffer meshletData, uint instanceIndex, uint nodeBase,
    HierarchyPruneContext ctx)
{
    const uint mode = gMeshletCull.hierarchyNodeOcclusion;
    if (mode == 0 || gMeshletCull.hzbSrv == 0xFFFFFFFFu || gMeshletCull.occlusionEnabled == 0 || !ctx.pruneBounds)
    {
        return false;
    }
    if ((mode & kNodeOcclusionPaged) == 0 && IsPagedMesh(meshletData, instance))
    {
        return false;
    }
    const float4 sphere = asfloat(meshletData.Load4(nodeBase));
    float3 center;
    float radius;
    if ((mode & kNodeOcclusionPhase2) != 0)
    {
        center = TransformPoint(instance, sphere.xyz);
        radius = (sphere.w + ctx.windSlack) * instance.maxScale;
    }
    else
    {
        const MeshletPrevTransform prevXf = LoadMeshletPrevTransform(gMeshletCull.prevInstancesSrv, instanceIndex);
        center = TransformPointPrev(prevXf, sphere.xyz);
        radius = (sphere.w + ctx.windSlack) * prevXf.maxScale;
    }
    HzbProbe probe;
    return IsOccludedByHzb(center, radius, probe);
}

// 一覧へ 1 件追記する(wave でまとめて 1 回のアトミック。発散したループの中から呼んでよい = 今いるレーンでまとめる)。
// counterByte = hierCounters の件数の位置。容量を超えた分は落ちる(カウンタは真の値のまま = 統計で分かる。§8.3 の上界により起きない)。
void AppendHierarchyItem(RWByteAddressBuffer counters, uint counterByte, RWByteAddressBuffer list, bool emit, uint2 item)
{
    const uint waveCount = WaveActiveCountBits(emit);
    const uint prefix = WavePrefixCountBits(emit);
    uint first = 0;
    if (WaveIsFirstLane() && waveCount != 0)
    {
        counters.InterlockedAdd(counterByte, waveCount, first);
    }
    const uint index = WaveReadLaneFirst(first) + prefix;
    if (emit && index < gMeshletCull.hierarchyListCapacity)
    {
        list.Store2(index * 8, item);
    }
}

// 統計のカウンタに wave でまとめて足す(1 wave 1 回のアトミック)。発散したループの中から呼んでよい。
void CountHierarchyStat(RWByteAddressBuffer counters, uint counterByte, bool hit)
{
    const uint waveCount = WaveActiveCountBits(hit);
    if (WaveIsFirstLane() && waveCount != 0)
    {
        uint unused;
        counters.InterlockedAdd(counterByte, waveCount, unused);
    }
}

// 監査(主ビュー相 1 の木の歩き方。stats.Meshlet.DumpVisible のフレームだけ。MeshletHierarchyCull.md §13)。
// レイアウト(uint): 段ごと 8 個 × 16 段 {判定, 訪問, 細かすぎ, 粗すぎ, 視錐台, 寄与, 遮蔽, 0} の後に、インスタンスごと 8 個
// {判定したノード, 訪ねたノード, Candidates, 描いたクラスタ, 描いた三角形, 届いた深さ + 1, LOD で落ちたクラスタ, 遮蔽で落ちたクラスタ}。
static const uint kAuditLevelStride = 8;
static const uint kAuditLevelBytes = 16 * kAuditLevelStride * 4;
static const uint kAuditInstanceStride = 8;
bool AuditEnabled()
{
    return gMeshletCull.auditUavPlusOne != 0;
}
uint AuditInstanceByte(uint instanceIndex, uint field)
{
    return kAuditLevelBytes + (instanceIndex * kAuditInstanceStride + field) * 4;
}
void AuditAdd(uint byteOffset, uint value)
{
    if (value != 0)
    {
        RWByteAddressBuffer audit = (DescriptorHandle<RWByteAddressBuffer>)(gMeshletCull.auditUavPlusOne - 1);
        uint unused;
        audit.InterlockedAdd(byteOffset, value, unused);
    }
}
void AuditMax(uint byteOffset, uint value)
{
    RWByteAddressBuffer audit = (DescriptorHandle<RWByteAddressBuffer>)(gMeshletCull.auditUavPlusOne - 1);
    uint unused;
    audit.InterlockedMax(byteOffset, value, unused);
}

// アトミックな読み(通常の Load は同じキャッシュ行の古い値を返しうる。書き手は全部アトミック)。
uint AtomicLoad(RWByteAddressBuffer buffer, uint byteOffset)
{
    uint value;
    buffer.InterlockedAdd(byteOffset, 0u, value);
    return value;
}

// 2D タイル化で起動したグループ数(x × y。端数のグループも含む)。C++ の DispatchTiled2D と同じ式。
uint TiledGroupsLaunched(uint groups)
{
    return min(groups, kDispatchTileWidth) * max((groups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1u);
}

uint3 TiledDispatchArgs(uint groups)
{
    return uint3(min(groups, kDispatchTileWidth), (groups + kDispatchTileWidth - 1) / kDispatchTileWidth, 1);
}

// 残ったノードを積む: 葉(memberCount > 0)はその場でメンバーを仕事の一覧へ(葉のノードを段の一覧に積まない = 段が 1 つ減る)、
// 内部ノードは次の段の一覧へ。発散したループの中から呼んでよい。
void EmitHierarchyNode(RWByteAddressBuffer hierCounters, RWByteAddressBuffer nodeListOut, RWByteAddressBuffer workList,
    ByteAddressBuffer meshletData, uint nodesOffset, uint nodeCount, uint instanceIndex, uint node, uint levelCounterByte, bool keep)
{
    const uint2 members = keep ? meshletData.Load2(nodesOffset + node * kHierarchyNodeStrideBytes + 32) : uint2(0, 0); // {memberOffset, memberCount}
    const bool leaf = keep && members.y != 0;
    AppendHierarchyItem(hierCounters, levelCounterByte, nodeListOut, keep && !leaf, uint2(instanceIndex, node));
    if (leaf)
    {
        const uint membersOffset = nodesOffset + nodeCount * kHierarchyNodeStrideBytes + members.x * 4;
        for (uint k = 0; k < members.y; ++k)
        {
            const uint cluster = meshletData.Load(membersOffset + k * 4);
            AppendHierarchyItem(hierCounters, kHierCounterWork, workList, true, uint2(instanceIndex, cluster));
        }
        uint unused;
        hierCounters.InterlockedAdd(kHierCounterLeaves, 1u, unused);
    }
}

// 印だけの走査で残ったノード: 葉ならそのグループのページ(メンバーの先頭の selfPage。グループ = ページ)が常駐していれば使用の印を付け、
// 内部ノードなら印だけの印を付けて次の段の一覧へ。要求は出さない(隠れている = 今は描かない)。発散したループの中から呼んでよい。
bool StampsHiddenPages(MeshletInstanceRecord instance, ByteAddressBuffer meshletData)
{
    return gMeshletCull.useListUav != 0xFFFFFFFFu && (gMeshletCull.hierarchyNodeOcclusion & kNodeOcclusionPaged) != 0
        && IsPagedMesh(meshletData, instance) && instance.cullInfoOffsetBytes != 0;
}

void EmitStampOnlyNode(RWByteAddressBuffer hierCounters, RWByteAddressBuffer nodeListOut, MeshletInstanceRecord instance,
    ByteAddressBuffer meshletData, uint nodesOffset, uint nodeCount, uint instanceIndex, uint node, uint levelCounterByte, bool keep,
    HierarchyPruneContext ctx)
{
    // 印は理想の切り口のページだけ(クラスタの判定の ideal と同じ: 粗すぎの枝は捨てる)。ページ化メッシュは描くときの代用のために粗すぎの
    // 枝を残す(pruneCoarse = false)が、印だけの走査は描かないので捨ててよい = 粗い祖先のページで少ないプールを埋めない。
    if (keep && ctx.prune)
    {
        const float4 sphere = asfloat(meshletData.Load4(nodesOffset + node * kHierarchyNodeStrideBytes));
        const float minSelfError = asfloat(meshletData.Load(nodesOffset + node * kHierarchyNodeStrideBytes + 20));
        keep = ProjectedClusterErrorLowerBound(instance, sphere.xyz, sphere.w, minSelfError) <= ctx.threshold;
    }
    const uint2 members = keep ? meshletData.Load2(nodesOffset + node * kHierarchyNodeStrideBytes + 32) : uint2(0, 0);
    const bool leaf = keep && members.y != 0;
    AppendHierarchyItem(hierCounters, levelCounterByte, nodeListOut, keep && !leaf, uint2(instanceIndex, node | kHierarchyStampOnlyBit));
    if (leaf)
    {
        const uint membersOffset = nodesOffset + nodeCount * kHierarchyNodeStrideBytes + members.x * 4;
        const uint cluster = meshletData.Load(membersOffset);
        const ClusterCullInfo cull = LoadClusterCullInfo(meshletData, instance.cullInfoOffsetBytes, cluster);
        const uint4 streamHeader = LoadStreamHeader(meshletData, instance);
        if (IsPageResident(streamHeader.x, cull.selfPage))
        {
            EmitStreamingFeedback(streamHeader, cull.selfPage, true, 0.0);
        }
    }
}

// EmitHierarchyNode の前にノードの遮蔽を判定する(hierarchyNodeOcclusion が 0 なら EmitHierarchyNode と同じ)。相 1 は隠れたノードを
// 退避のノードの一覧へ(相 2 が今フレームの Hi-Z で判定し直す)、相 2 は捨てる。発散したループの中から呼んでよい。
// 返り値 = ノードが残った(LOD・視錐台・寄与・遮蔽を通った)。
bool EmitOrDeferHierarchyNode(RWByteAddressBuffer hierCounters, RWByteAddressBuffer nodeListOut, RWByteAddressBuffer workList,
    MeshletInstanceRecord instance, ByteAddressBuffer meshletData, uint nodesOffset, uint nodeCount, uint instanceIndex, uint node,
    uint levelCounterByte, bool keep, HierarchyPruneContext ctx)
{
    const uint keepReason = gCullReason; // 直前の KeepHierarchyNode の理由(呼び手が keep を渡す直前に呼ぶ。相 2 の判定し直しは none)
    const bool occluded = keep && HierarchyNodeOccluded(instance, meshletData, instanceIndex, nodesOffset + node * kHierarchyNodeStrideBytes, ctx);
    CountHierarchyStat(hierCounters, kHierCounterNodeReasonBase + 0, !keep && keepReason == kCullReasonFine);
    CountHierarchyStat(hierCounters, kHierCounterNodeReasonBase + 4, !keep && keepReason == kCullReasonCoarse);
    CountHierarchyStat(hierCounters, kHierCounterNodeReasonBase + 8, !keep && keepReason == kCullReasonFrustum);
    CountHierarchyStat(hierCounters, kHierCounterNodeReasonBase + 12, !keep && keepReason == kCullReasonContribution);
    CountHierarchyStat(hierCounters, kHierCounterNodeReasonBase + 16, occluded);
    if (AuditEnabled())
    {
        // 段 = 呼び手の一覧の件数の位置(seed = 段 0、段のカーネル = その段)。相 2 の判定し直しは監査しない(定数が 0)。
        const uint level = min((levelCounterByte - kHierCounterLevelBase) / 4, 15u);
        const bool nodeVisible = keep && !occluded;
        const uint levelByte = level * kAuditLevelStride * 4;
        AuditAdd(levelByte + 0, 1u);
        AuditAdd(levelByte + 4, nodeVisible ? 1u : 0u);
        AuditAdd(levelByte + 8, (!keep && keepReason == kCullReasonFine) ? 1u : 0u);
        AuditAdd(levelByte + 12, (!keep && keepReason == kCullReasonCoarse) ? 1u : 0u);
        AuditAdd(levelByte + 16, (!keep && keepReason == kCullReasonFrustum) ? 1u : 0u);
        AuditAdd(levelByte + 20, (!keep && keepReason == kCullReasonContribution) ? 1u : 0u);
        AuditAdd(levelByte + 24, occluded ? 1u : 0u);
        AuditAdd(AuditInstanceByte(instanceIndex, 0), 1u);
        AuditAdd(AuditInstanceByte(instanceIndex, 1), nodeVisible ? 1u : 0u);
        if (nodeVisible)
        {
            AuditMax(AuditInstanceByte(instanceIndex, 5), level + 1);
        }
    }
    EmitHierarchyNode(hierCounters, nodeListOut, workList, meshletData, nodesOffset, nodeCount, instanceIndex, node, levelCounterByte,
        keep && !occluded);
    // 相 2 で隠れたままのページ化メッシュのノードは捨てずに、印だけの走査へ(ページの使用の印を付け続ける)。
    if ((gMeshletCull.hierarchyNodeOcclusion & kNodeOcclusionPhase2) != 0 && StampsHiddenPages(instance, meshletData))
    {
        EmitStampOnlyNode(hierCounters, nodeListOut, instance, meshletData, nodesOffset, nodeCount, instanceIndex, node, levelCounterByte, occluded, ctx);
    }
    if ((gMeshletCull.hierarchyNodeOcclusion & kNodeOcclusionDefer) != 0 && (gMeshletCull.hierarchyNodeOcclusion & kNodeOcclusionPhase2) == 0)
    {
        RWByteAddressBuffer deferredNodes = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredNodeListUav;
        AppendHierarchyItem(hierCounters, kHierCounterDeferredNodes, deferredNodes, occluded, uint2(instanceIndex, node));
    }
    return keep && !occluded;
}

// 段のカーネルの最後のグループ: 次の段(level + 1)と判定の起動引数を書く(全スレッドが呼ぶ。中でグループ同期)。
// 判定の引数は全部の段が上書きで書く(途中の段が空になると後の段も空 = 仕事はもう増えない。直前の段の値が最終値)。
void FinishHierarchyLevel(uint level, uint launchedGroups, uint threadInGroup)
{
    DeviceMemoryBarrierWithGroupSync(); // このグループの追記(アトミック + 一覧の Store)を完了数より前に
    if (threadInGroup != 0)
    {
        return;
    }
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    uint done;
    counters.InterlockedAdd(kHierCounterDoneBase + level * 4, 1u, done);
    if (done + 1 != launchedGroups)
    {
        return;
    }
    if (gMeshletCull.nextLevelArgsUav != 0xFFFFFFFFu && level + 1 < kHierarchyMaxLevels)
    {
        // 空の段でも 1 グループは起動する(その段の最後のグループがさらに次の段と判定の引数を書く = 連鎖が途切れない。
        // 途切れると後の段が前のフレームの引数を読む)。起動数の式は CsMeshletHierarchyLevel の launchedGroups と同じ。
        const uint next = min(AtomicLoad(counters, kHierCounterLevelBase + level * 4), gMeshletCull.hierarchyListCapacity);
        RWByteAddressBuffer nextArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.nextLevelArgsUav;
        nextArgs.Store3(0, TiledDispatchArgs(max((next + kHierarchyLevelItemsPerGroup - 1) / kHierarchyLevelItemsPerGroup, 1u)));
    }
    const uint work = min(AtomicLoad(counters, kHierCounterWork), gMeshletCull.hierarchyListCapacity);
    RWByteAddressBuffer judgeArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.judgeArgsUav;
    judgeArgs.Store3(0, TiledDispatchArgs((work + 63) / 64));
}

// 走査の前: hierCounters(256 B。hierarchyLevel == 0 のときだけ = 相 1)と HW / SW の bitset(capacity ぶん)を 0 にする。1 スレッド = 1 語。
// 相 2 は hierarchyLevel = 1 で呼び、相 1 のカウンタ(退避の数)を残して相 2 の bitset だけを 0 にする。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletHierarchyClear(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint word = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (word < 64 && gMeshletCull.hierarchyLevel == 0)
    {
        RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
        counters.Store(word * 4, 0u);
    }
    if (AuditEnabled() && gMeshletCull.hierarchyLevel == 0 && word < kAuditLevelBytes / 4 + gMeshletCull.instanceCount * kAuditInstanceStride)
    {
        RWByteAddressBuffer audit = (DescriptorHandle<RWByteAddressBuffer>)(gMeshletCull.auditUavPlusOne - 1);
        audit.Store(word * 4, 0u);
    }
    // 相 2 でノードを判定し直す(hierarchyNodeOcclusion の相 2): 仕事の数と段の件数・完了数を 0 に(相 2 の走査が使い直す)。
    // 葉の数・生存・退避・復活・退避ノードの数は残す。
    if (gMeshletCull.hierarchyLevel == 1 && (gMeshletCull.hierarchyNodeOcclusion & kNodeOcclusionPhase2) != 0
        && (word == kHierCounterWork / 4 || (word >= kHierCounterLevelBase / 4 && word < (kHierCounterDoneBase / 4 + kHierarchyMaxLevels))))
    {
        RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
        counters.Store(word * 4, 0u);
    }
    // bitset は今フレームに予約した枠の範囲だけを消す(countersSrv = カリングの counters[byte4]。読み手 = 判定・詰めも同じ範囲だけを見るので、
    // 範囲の外に前のフレームの bit が残っても読まれない。MeshletHierarchyCull.md §12)。counters が無い呼び手は容量ぶん。
    uint clearWords = (gMeshletCull.visibleMeshletCapacity + 31) / 32;
    if (gMeshletCull.countersSrv != 0xFFFFFFFFu)
    {
        ByteAddressBuffer cullCounters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
        clearWords = (min(cullCounters.Load(4), gMeshletCull.visibleMeshletCapacity) + 31) / 32;
    }
    if (word < clearWords)
    {
        RWByteAddressBuffer hwBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwBitsUav;
        hwBits.Store(word * 4, 0u);
        if (gMeshletCull.swBitsUav != 0xFFFFFFFFu)
        {
            RWByteAddressBuffer swBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swBitsUav;
            swBits.Store(word * 4, 0u);
        }
    }
}

// 段 0(seed): 1 スレッド = 1 インスタンス。予約があり木を使うインスタンスは段ごとの木の根(≤ 32)を判定して段 0 の一覧へ、
// 木を使わないインスタンスは予約範囲の 64 クラスタの塊を積む。最後のグループが段 1 と判定の起動引数を書く。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletHierarchySeed(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint instanceIndex = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    RWByteAddressBuffer nodeList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.nodeListOutUav;
    RWByteAddressBuffer workList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.workListUav;
    ByteAddressBuffer cullCounters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    const uint processed = min(cullCounters.Load(4), gMeshletCull.visibleMeshletCapacity);
    // 早期の return をしない(wave 演算と最後のグループ同期を全レーンが通る)。
    uint2 reservation = uint2(0, 0); // {予約数, 先頭スロット}
    if (instanceIndex < gMeshletCull.instanceCount)
    {
        ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
        reservation = visibleInstances.Load2(instanceIndex * 16 + 4);
    }
    const bool reserved = reservation.x != 0 && reservation.y < processed;
    bool instanceVisible = false; // 統計: 根が 1 本以上残った(木を使わないインスタンスは遮蔽を見ないので残る扱い)
    if (reserved)
    {
        const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, instanceIndex);
        ByteAddressBuffer meshletData = instance.MeshletData(); // スレッドごとに違うインスタンス
        uint hierarchyOffset = 0;
        float threshold = 0.0;
        const bool useTree = UsesHierarchy(instance, meshletData, hierarchyOffset, threshold) && reservation.y + reservation.x <= processed;
        if (!useTree)
        {
            // 予約範囲のうち判定する範囲に入る分だけを塊に分けて積む(容量の境目をまたぐインスタンスは範囲の外の塊を積まない)。
            const uint judged = min(reservation.x, processed - reservation.y);
            const uint chunks = (judged + kHierarchyRangeChunk - 1) / kHierarchyRangeChunk;
            for (uint chunk = 0; chunk < chunks; ++chunk) // 発散するループ(wave 演算は今いるレーンでまとめる)
            {
                AppendHierarchyItem(hierCounters, kHierCounterLevelBase, nodeList, true, uint2(instanceIndex, kHierarchyRangeLeafBit | chunk));
            }
            instanceVisible = true;
        }
        else
        {
            const uint treeCount = min(meshletData.Load(hierarchyOffset + 0), 32u); // ロード時の検証が木の数 ≤ 32 を保証(cook は 1 本)
            const uint nodeCount = meshletData.Load(hierarchyOffset + 4);
            const uint nodesOffset = HierarchyNodesOffset(meshletData, hierarchyOffset);
            const HierarchyPruneContext ctx = MakePruneContext(instance, meshletData, threshold);
            for (uint tree = 0; tree < treeCount; ++tree)
            {
                const uint root = meshletData.Load(hierarchyOffset + (4u + tree) * 4u);
                const bool keep = KeepHierarchyNode(instance, meshletData, nodesOffset + root * kHierarchyNodeStrideBytes, ctx);
                // 根の遮蔽 = インスタンス単位の遮蔽(根の球 ⊇ インスタンスの描画の球。hierarchyNodeOcclusion のときだけ)。
                const bool rootVisible = EmitOrDeferHierarchyNode(hierCounters, nodeList, workList, instance, meshletData, nodesOffset, nodeCount,
                    instanceIndex, root, kHierCounterLevelBase, keep, ctx);
                instanceVisible = instanceVisible || rootVisible;
                CountHierarchyStat(hierCounters, kHierCounterNodeTests, true);
                CountHierarchyStat(hierCounters, kHierCounterNodeVisits, rootVisible);
            }
        }
    }
    CountHierarchyStat(hierCounters, kHierCounterInstancesVisible, reserved && instanceVisible);
    FinishHierarchyLevel(0, TiledGroupsLaunched((gMeshletCull.instanceCount + 63) / 64), gtid.x);
}

// 段 k ≥ 1: **8 レーン = 段 k − 1 の一覧の 1 件**(レーン = 子。子は [firstChild, firstChild + childCount) に連続 = レーンが直接読む)。
// 塊 → クラスタを仕事の一覧へ(レーンで分担)。内部ノードの子を判定し、葉ならメンバーを仕事の一覧へ、内部なら段 k の一覧へ。
// 最後のグループが段 k + 1 と判定の起動引数を書く。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletHierarchyLevel(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint level = gMeshletCull.hierarchyLevel; // ≥ 1
    const uint item = FlatTiledGroupIndex(groupId) * kHierarchyLevelItemsPerGroup + gtid.x / kHierarchyLevelLanes;
    const uint lane = gtid.x % kHierarchyLevelLanes;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    RWByteAddressBuffer nodeListOut = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.nodeListOutUav;
    RWByteAddressBuffer workList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.workListUav;
    // 起動したグループ数 = 前の段の最後のグループが起動引数に書いたのと同じ式(件数は確定済み = 同じ値を読む)。間接引数のバッファは読まない
    // (このディスパッチの引数として読まれている最中)。空の段も 1 グループ。
    const uint inCount = min(AtomicLoad(hierCounters, kHierCounterLevelBase + (level - 1) * 4), gMeshletCull.hierarchyListCapacity);
    const uint launchedGroups = TiledGroupsLaunched(max((inCount + kHierarchyLevelItemsPerGroup - 1) / kHierarchyLevelItemsPerGroup, 1u));
    const bool valid = item < inCount;
    uint2 entry = uint2(0, 0);
    if (valid)
    {
        ByteAddressBuffer nodeListIn = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.nodeListInSrv;
        entry = nodeListIn.Load2(item * 8); // {インスタンス, ノード | 塊}
    }
    if (valid)
    {
        const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, entry.x);
        ByteAddressBuffer meshletData = instance.MeshletData(); // 件ごとに違うインスタンス(8 レーンは同じ)
        if ((entry.y & kHierarchyRangeLeafBit) != 0)
        {
            // 予約範囲の塊: スロットが判定する範囲に入るクラスタだけ(レーンで分担)。
            ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
            const uint3 reservation = visibleInstances.Load3(entry.x * 16); // {予約の先頭のクラスタ, 予約数, 先頭スロット}
            ByteAddressBuffer cullCounters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
            const uint processed = min(cullCounters.Load(4), gMeshletCull.visibleMeshletCapacity);
            const uint first = reservation.x + (entry.y & ~kHierarchyRangeLeafBit) * kHierarchyRangeChunk;
            const uint end = reservation.x + reservation.y;
            const uint count = min(kHierarchyRangeChunk, end - min(first, end));
            for (uint k = lane; k < count; k += kHierarchyLevelLanes)
            {
                const uint cluster = first + k;
                const bool emit = reservation.z + (cluster - reservation.x) < processed;
                AppendHierarchyItem(hierCounters, kHierCounterWork, workList, emit, uint2(entry.x, cluster));
            }
        }
        else
        {
            // 段の一覧に積まれるのは内部ノードだけ(葉は親の段で展開する)。レーン = 子。
            const uint hierarchyOffset = LoadHierarchyOffset(instance);
            const uint nodeCount = meshletData.Load(hierarchyOffset + 4);
            const uint nodesOffset = HierarchyNodesOffset(meshletData, hierarchyOffset);
            const bool stampOnly = (entry.y & kHierarchyStampOnlyBit) != 0;
            const uint node = entry.y & ~kHierarchyStampOnlyBit;
            const uint2 children = meshletData.Load2(nodesOffset + node * kHierarchyNodeStrideBytes + 24); // {firstChild, childCount}
            if (lane < children.y)
            {
                float threshold = 0.0;
                uint unusedOffset = 0;
                UsesHierarchy(instance, meshletData, unusedOffset, threshold); // 閾値だけ(木を使う条件は seed が見た)
                const HierarchyPruneContext ctx = MakePruneContext(instance, meshletData, threshold);
                const uint child = children.x + lane;
                const bool keep = KeepHierarchyNode(instance, meshletData, nodesOffset + child * kHierarchyNodeStrideBytes, ctx);
                if (stampOnly)
                {
                    // 印だけの走査: LOD・視錐台で残る子を辿り、葉のページに使用の印(遮蔽は見ない = 隠れた枝の中)。
                    EmitStampOnlyNode(hierCounters, nodeListOut, instance, meshletData, nodesOffset, nodeCount, entry.x, child,
                        kHierCounterLevelBase + level * 4, keep, ctx);
                }
                bool visible = false;
                if (!stampOnly)
                {
                    visible = EmitOrDeferHierarchyNode(hierCounters, nodeListOut, workList, instance, meshletData, nodesOffset, nodeCount, entry.x,
                        child, kHierCounterLevelBase + level * 4, keep, ctx);
                }
                CountHierarchyStat(hierCounters, kHierCounterNodeTests, !stampOnly);
                CountHierarchyStat(hierCounters, kHierCounterNodeVisits, !stampOnly && visible);
            }
        }
    }
    FinishHierarchyLevel(level, launchedGroups, gtid.x);
}

// 相 2 の入口(hierarchyNodeOcclusion): 相 1 で遮蔽により退避したノードの一覧の 1 件 = 1 スレッド。今フレームの Hi-Z(hzb1)で判定し直し、
// 見えるものは段 0 の一覧(内部ノード)か仕事の一覧(葉のメンバー)へ。LOD・視錐台・寄与は相 1 で通っている(同じフレーム = 結果は同じ)。
// 最後のグループが段 1 と判定の起動引数を書く(起動数は相 1 の BitScan が書いた引数と同じ式)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletHierarchyRetestNodes(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint item = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    RWByteAddressBuffer nodeListOut = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.nodeListOutUav;
    RWByteAddressBuffer workList = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.workListUav;
    const uint count = min(AtomicLoad(hierCounters, kHierCounterDeferredNodes), gMeshletCull.hierarchyListCapacity);
    if (item < count)
    {
        ByteAddressBuffer deferredNodes = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.deferredNodeListSrv;
        const uint2 entry = deferredNodes.Load2(item * 8); // {インスタンス, ノード}
        const MeshletInstanceRecord instance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, entry.x);
        ByteAddressBuffer meshletData = instance.MeshletData(); // スレッドごとに違うインスタンス
        uint hierarchyOffset = 0;
        float threshold = 0.0;
        UsesHierarchy(instance, meshletData, hierarchyOffset, threshold); // 相 1 で木を使ったインスタンスだけが載っている
        const uint nodeCount = meshletData.Load(hierarchyOffset + 4);
        const uint nodesOffset = HierarchyNodesOffset(meshletData, hierarchyOffset);
        const HierarchyPruneContext ctx = MakePruneContext(instance, meshletData, threshold);
        gCullReason = kCullReasonNone; // keep = true で呼ぶ(LOD・視錐台は相 1 で通っている)
        const bool visible = EmitOrDeferHierarchyNode(hierCounters, nodeListOut, workList, instance, meshletData, nodesOffset, nodeCount,
            entry.x, entry.y, kHierCounterLevelBase, true, ctx);
        // 統計: 退避した根が今フレームで見えた = インスタンス単位の復活(木の根の番号と比べる。木は ≤ 32 本)。
        bool isRoot = false;
        const uint treeCount = min(meshletData.Load(hierarchyOffset + 0), 32u);
        for (uint tree = 0; tree < treeCount; ++tree)
        {
            isRoot = isRoot || meshletData.Load(hierarchyOffset + (4u + tree) * 4u) == entry.y;
        }
        CountHierarchyStat(hierCounters, kHierCounterNodeTests, true);
        CountHierarchyStat(hierCounters, kHierCounterNodeVisits, visible);
        CountHierarchyStat(hierCounters, kHierCounterRootsRevived, visible && isRoot);
    }
    FinishHierarchyLevel(0, TiledGroupsLaunched(max((count + 63) / 64, 1u)), gtid.x);
}

// 判定: 仕事の一覧の 1 件 = 1 スロット。結果はスロットの bit(担当の bitset)と生存の一覧へ、二相の相 1 で遮蔽されたものは退避の一覧へ。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletCullWork(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint item = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    const uint workCount = min(AtomicLoad(hierCounters, kHierCounterWork), gMeshletCull.hierarchyListCapacity);
    const bool valid = item < workCount;
    uint2 work = uint2(0, 0);
    uint slot = 0;
    uint2 visibleEntry = uint2(0, kEmptyMeshlet);
    uint2 deferredEntry = uint2(0, kEmptyMeshlet);
    uint rasterKind = kCompactKindNone;
    if (valid)
    {
        ByteAddressBuffer workList = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.workListSrv;
        work = workList.Load2(item * 8); // {インスタンス, クラスタ番号}
        ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
        const uint3 reservation = visibleInstances.Load3(work.x * 16);
        slot = reservation.z + (work.y - reservation.x);
        CullResolvedSlot(slot, work.x, visibleEntry, deferredEntry, rasterKind);
    }
    const uint clusterReason = valid ? gCullReason : kCullReasonNone;
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 0, clusterReason == kCullReasonFrustum);
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 4, clusterReason == kCullReasonLod);
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 8, clusterReason == kCullReasonContribution);
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 12, clusterReason == kCullReasonOccluded);
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 16, clusterReason == kCullReasonBackface);
    const bool passedJudge = visibleEntry.y != kEmptyMeshlet; // 頂点の矩形の前
    ApplyVertexRefinePhase1(visibleEntry, deferredEntry, rasterKind, gtid.x); // グループの全スレッド(分岐の外)
    // 担当(平らな判定と同じ規則): 2 区画に詰める構成だけ分類どおり、それ以外は全部 HW。
    const bool visible = visibleEntry.y != kEmptyMeshlet;
    // 理由の残り 2 つ(Candidates = 理由の和 + 生存 にする): 判定は通ったが頂点の矩形で隠れた(退避 / 落とした)と、
    // 判定しなかった(CullResolvedSlot の保険の早期 return = 予約の外。理由も印も出さない)。
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 20, passedJudge && !visible);
    CountHierarchyStat(hierCounters, kHierCounterClusterReasonBase + 24, valid && clusterReason == kCullReasonNone && !passedJudge);
    const bool sw = visible && gMeshletCull.partitionByRasterClass != 0 && rasterKind == kCompactKindSw;
    if (valid && AuditEnabled())
    {
        AuditAdd(AuditInstanceByte(work.x, 2), 1u);
        AuditAdd(AuditInstanceByte(work.x, 6), clusterReason == kCullReasonLod ? 1u : 0u);
        AuditAdd(AuditInstanceByte(work.x, 7), clusterReason == kCullReasonOccluded ? 1u : 0u);
        if (visible)
        {
            const MeshletInstanceRecord auditInstance = LoadMeshletInstance(gMeshletCull.instancesSrv, gMeshletCull.meshesSrv, work.x);
            AuditAdd(AuditInstanceByte(work.x, 3), 1u);
            AuditAdd(AuditInstanceByte(work.x, 4), MeshletTriangleCount(LoadMeshletHeader(auditInstance.MeshletData(), work.y)));
        }
    }
    if (visible)
    {
        // スロットの bit(担当ごとの bitset。語ごとの popcount が詰めの順位になる = 密リストの並びはスロット順のまま)。
        // 分岐で別々のハンドルを使う(スレッドごとに選ぶ = wave 内で一様でない)。どちらも定数バッファの値。
        if (sw)
        {
            RWByteAddressBuffer swBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swBitsUav;
            uint unused;
            swBits.InterlockedOr((slot / 32) * 4, 1u << (slot & 31), unused);
        }
        else
        {
            RWByteAddressBuffer hwBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwBitsUav;
            uint unused;
            hwBits.InterlockedOr((slot / 32) * 4, 1u << (slot & 31), unused);
        }
    }
    RWByteAddressBuffer survivors = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.survivorListUav;
    // 相 2 の判定(compactAppendMode。退避したノードの下のクラスタ)は復活の一覧へ(相 2 の詰めが読む件数)。
    AppendHierarchyItem(hierCounters, gMeshletCull.compactAppendMode != 0 ? kHierCounterRevived : kHierCounterSurvivors, survivors, visible,
        uint2(work.x | (sw ? kSurvivorSwBit : 0u), work.y));
    if (gMeshletCull.deferredEnabled != 0)
    {
        RWByteAddressBuffer deferred = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredListUav;
        AppendHierarchyItem(hierCounters, kHierCounterDeferred, deferred, deferredEntry.y != kEmptyMeshlet, work);
    }
}

// 二相の相 2(相 1 が木の経路): 退避の一覧の 1 件 = 1 スレッド。今フレームの Hi-Z(hzb1)で再判定し、復活は相 2 の bitset(全部 HW 担当)と
// 生存の一覧(kHierCounterRevived)へ。LOD・寄与・分類・ストリーミングの印は出さない(相 1 が出した)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsDeferredCullList(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint item = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    const uint deferredCount = min(AtomicLoad(hierCounters, kHierCounterDeferred), gMeshletCull.hierarchyListCapacity);
    bool revived = false;
    uint2 entry = uint2(0, 0);
    uint slot = 0;
    if (item < deferredCount)
    {
        ByteAddressBuffer deferred = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.deferredListSrv;
        entry = deferred.Load2(item * 8); // {インスタンス, クラスタ番号}
        ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
        const uint3 reservation = visibleInstances.Load3(entry.x * 16);
        slot = reservation.z + (entry.y - reservation.x);
        revived = RecheckDeferredEntry(entry);
    }
    // 復活した物を頂点の矩形で判定し直す(今フレームの変換。グループの全スレッド)。
    if (IsOccludedByVertexRefineGroup(revived, entry, false, gtid.x))
    {
        revived = false;
    }
    if (revived)
    {
        RWByteAddressBuffer hwBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwBitsUav;
        uint unused;
        hwBits.InterlockedOr((slot / 32) * 4, 1u << (slot & 31), unused);
    }
    RWByteAddressBuffer survivors = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.survivorListUav;
    AppendHierarchyItem(hierCounters, kHierCounterRevived, survivors, revived, entry);
}

// bit の詰めの走査 1(ブロック並列): ブロック = 1024 語(= 1 グループ・1 スレッド 1 語)。語ごとの popcount の排他プレフィックス(ブロックの中)を
// bitPrefix へ、ブロックの合計を blockSums へ。起動数は容量ぶん(ceil(ceil(capacity / 32) / 1024))。範囲の外の語は 0。
static const uint kBitBlockWords = 1024;
[numthreads(kBitBlockWords, 1, 1)]
[shader("compute")]
void CsMeshletBitBlockScan(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint tid = gtid.x;
    const uint block = FlatTiledGroupIndex(groupId);
    const uint word = block * kBitBlockWords + tid;
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    const uint reservedSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    const uint words = (reservedSlots + 31) / 32;
    if (block != 0 && block >= (words + kBitBlockWords - 1) / kBitBlockWords)
    {
        return; // 予約した枠の範囲の外のブロック(グループごとに一様)。走査 2 も範囲の中のブロックだけを読む
    }
    uint2 value = uint2(0, 0);
    if (word < words)
    {
        RWByteAddressBuffer hwBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwBitsUav;
        value.x = countbits(hwBits.Load(word * 4));
        if (gMeshletCull.swBitsUav != 0xFFFFFFFFu)
        {
            RWByteAddressBuffer swBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swBitsUav;
            value.y = countbits(swBits.Load(word * 4));
        }
    }
    uint totalHw;
    const uint prefixHw = GroupExclusiveScan(tid, value.x, totalHw);
    GroupMemoryBarrierWithGroupSync();
    uint totalSw;
    const uint prefixSw = GroupExclusiveScan(tid, value.y, totalSw);
    if (word < words)
    {
        RWByteAddressBuffer bitPrefix = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.bitPrefixUav;
        bitPrefix.Store2(word * 8, uint2(prefixHw, prefixSw));
    }
    if (tid == 0 && block < (words + kBitBlockWords - 1) / kBitBlockWords)
    {
        RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
        blockSums.Store2(block * 8, uint2(totalHw, totalSw));
    }
}

// bit の詰めの走査 2(1 グループ): ブロックの合計(≤ 容量 / 32 / 1024 = 256)を担当ごとに排他プレフィックス(in-place = ブロックの詰め先ベース)。
// 合計は CsMeshletCompactScan と同じ契約で起動引数・counters・密リストの端数を書く(相 2 = 追記)。散布(と相 2)の起動引数もここで書く。
[numthreads(kScanThreads, 1, 1)]
[shader("compute")]
void CsMeshletBitScan(uint3 gtid : SV_GroupThreadID)
{
    const uint tid = gtid.x;
    RWByteAddressBuffer counters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.countersUav;
    RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
    const uint reservedSlots = min(counters.Load(4), gMeshletCull.visibleMeshletCapacity);
    const uint blocks = ((reservedSlots + 31) / 32 + kBitBlockWords - 1) / kBitBlockWords;
    const uint2 range = ScanChunkRange(tid, blocks);
    uint2 localSum = uint2(0, 0); // {HW 担当, SW 担当}
    for (uint b = range.x; b < range.y; ++b)
    {
        localSum += blockSums.Load2(b * 8);
    }
    uint totalHw;
    uint prefixHw = GroupExclusiveScan(tid, localSum.x, totalHw);
    GroupMemoryBarrierWithGroupSync();
    uint totalSw;
    uint prefixSw = GroupExclusiveScan(tid, localSum.y, totalSw);
    for (uint b = range.x; b < range.y; ++b)
    {
        const uint2 count = blockSums.Load2(b * 8);
        blockSums.Store2(b * 8, uint2(prefixHw, prefixSw));
        prefixHw += count.x;
        prefixSw += count.y;
    }
    FinishCompaction(tid, totalHw, totalSw, counters);
    if (tid == 0)
    {
        // 散布の起動引数(生存の一覧の件数 / 64。相 2 は復活の一覧)。
        RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
        const uint survivors = min(AtomicLoad(hierCounters,
            gMeshletCull.compactAppendMode != 0 ? kHierCounterRevived : kHierCounterSurvivors), gMeshletCull.hierarchyListCapacity);
        RWByteAddressBuffer scatterArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.scatterArgsUav;
        scatterArgs.Store3(0, TiledDispatchArgs((survivors + 63) / 64));
        if (gMeshletCull.compactAppendMode == 0 && gMeshletCull.deferredArgsUav != 0xFFFFFFFFu)
        {
            // 相 2 の再判定(退避の一覧 / 64)。
            const uint deferred = min(AtomicLoad(hierCounters, kHierCounterDeferred), gMeshletCull.hierarchyListCapacity);
            RWByteAddressBuffer deferredArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredArgsUav;
            deferredArgs.Store3(0, TiledDispatchArgs((deferred + 63) / 64));
        }
        if (gMeshletCull.compactAppendMode == 0 && gMeshletCull.deferredNodeArgsUav != 0xFFFFFFFFu)
        {
            // 相 2 の退避ノードの再判定(CsMeshletHierarchyRetestNodes)。空でも 1 グループ(最後のグループが段 1 の引数を書く連鎖を切らない)。
            const uint nodes = min(AtomicLoad(hierCounters, kHierCounterDeferredNodes), gMeshletCull.hierarchyListCapacity);
            RWByteAddressBuffer nodeArgs = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.deferredNodeArgsUav;
            nodeArgs.Store3(0, TiledDispatchArgs(max((nodes + 63) / 64, 1u)));
        }
    }
}

// bit の散布: 生存の一覧の 1 件 = 1 スレッド。詰め先 = ブロックのベース + 語のプレフィックス + 語の中の下位 bit の数(+ SW 区画の先頭 / 相 2 の追記ベース)。
// 並びはスロット順(生存の一覧の追記順に依らない)。
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletBitScatter(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint item = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    RWByteAddressBuffer hierCounters = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hierCountersUav;
    const bool append = gMeshletCull.compactAppendMode != 0;
    const uint count = min(AtomicLoad(hierCounters, append ? kHierCounterRevived : kHierCounterSurvivors), gMeshletCull.hierarchyListCapacity);
    if (item >= count)
    {
        return;
    }
    ByteAddressBuffer survivors = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.survivorListSrv;
    const uint2 entry = survivors.Load2(item * 8);
    const bool sw = (entry.x & kSurvivorSwBit) != 0;
    const uint instanceIndex = entry.x & ~kSurvivorSwBit;
    ByteAddressBuffer visibleInstances = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.visibleInstancesSrv;
    const uint3 reservation = visibleInstances.Load3(instanceIndex * 16);
    const uint slot = reservation.z + (entry.y - reservation.x);
    const uint word = slot / 32;
    const uint mask = (1u << (slot & 31)) - 1u;
    // 詰め先 = ブロックのベース + ブロックの中の語のプレフィックス + 語の中の下位 bit の数。
    RWByteAddressBuffer bitPrefix = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.bitPrefixUav;
    RWByteAddressBuffer blockSums = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.blockSumsUav;
    const uint2 base = blockSums.Load2((word / kBitBlockWords) * 8) + bitPrefix.Load2(word * 8);
    ByteAddressBuffer counters = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.countersSrv;
    uint outIndex;
    if (sw)
    {
        RWByteAddressBuffer swBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.swBitsUav;
        outIndex = counters.Load(16) + base.y + countbits(swBits.Load(word * 4) & mask);
    }
    else
    {
        RWByteAddressBuffer hwBits = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.hwBitsUav;
        outIndex = base.x + countbits(hwBits.Load(word * 4) & mask);
    }
    if (append)
    {
        outIndex += counters.Load(8); // 相 2: 相 1 の密リストの末尾へ
    }
    if (outIndex >= gMeshletCull.visibleMeshletCapacity)
    {
        return;
    }
    RWByteAddressBuffer compacted = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedListUav;
    compacted.Store2(outIndex * 8, uint2(instanceIndex, entry.y));
    if (gMeshletCull.swPixelThreshold > 0.0)
    {
        RWByteAddressBuffer compactedClass = (DescriptorHandle<RWByteAddressBuffer>)gMeshletCull.compactedClassUav;
        compactedClass.Store(outIndex * 4, sw ? 1u : 0u);
    }
}

// メッシュごとの監査(stats.Meshlet.DumpVisible のフレームだけ。MeshletHierarchyCull.md §13)。1 スレッド = 1 メッシュレコード(instanceCount = レコード数)。
// 出力 22 uint / メッシュ: {全クラスタ, 全三角形, 根のクラスタ(= いちばん粗い段), 根の三角形, 木の数, ノード数, 葉, 最大の深さ(根 = 0), 内部ノード,
// 子の数の分布 1〜8(内部ノード)× 8, 葉のメンバーの合計, 旗(bit0 ページ化 / bit1 木あり / bit2 走査の積み上げが溢れた), 誤差 0 のクラスタ(= いちばん細かい段),
// 根のクラスタの誤差の最大(float のビット), その根の LOD 球の半径(float のビット)}。
static const uint kAuditMeshValues = 22;
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMeshletAuditMeshes(uint3 groupId : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint mesh = FlatTiledGroupIndex(groupId) * 64 + gtid.x;
    if (mesh >= gMeshletCull.instanceCount || !AuditEnabled())
    {
        return;
    }
    RWByteAddressBuffer audit = (DescriptorHandle<RWByteAddressBuffer>)(gMeshletCull.auditUavPlusOne - 1);
    ByteAddressBuffer meshes = (DescriptorHandle<ByteAddressBuffer>)gMeshletCull.meshesSrv;
    const uint recordBase = mesh * kMeshletMeshStrideBytes;
    const uint cullInfoOffset = meshes.Load(recordBase + 28);
    const uint totalMeshlets = meshes.Load(recordBase + 44);
    const uint meshletSrv = meshes.Load(recordBase + 52);
    const uint hierarchyOffset = meshes.Load(recordBase + 72);
    uint values[kAuditMeshValues];
    for (uint i = 0; i < kAuditMeshValues; ++i)
    {
        values[i] = 0;
    }
    if (totalMeshlets != 0 && meshletSrv != 0)
    {
        ByteAddressBuffer data = nonuniform((DescriptorHandle<ByteAddressBuffer>)meshletSrv); // スレッドごとに違うメッシュ
        values[0] = totalMeshlets;
        bool paged = false;
        if (cullInfoOffset != 0)
        {
            paged = (data.Load4(cullInfoOffset + totalMeshlets * kMeshletCullInfoStrideBytes).w & kStreamHeaderFlagPaged) != 0;
        }
        values[18] |= paged ? 1u : 0u;
        for (uint m = 0; m < totalMeshlets; ++m)
        {
            const uint triangles = MeshletTriangleCount(LoadMeshletHeader(data, m));
            values[1] += triangles;
            if (cullInfoOffset != 0)
            {
                const ClusterCullInfo cull = LoadClusterCullInfo(data, cullInfoOffset, m);
                if (cull.parentError > 1e30)
                {
                    values[2] += 1;
                    values[3] += triangles;
                    if (asuint(cull.lodError) >= values[20])
                    {
                        values[20] = asuint(cull.lodError); // 非負の float はビットの大小 = 値の大小
                        values[21] = asuint(cull.lodRadius);
                    }
                }
                values[19] += cull.lodError <= 0.0 ? 1u : 0u;
            }
        }
        if (hierarchyOffset != 0 && data.Load(hierarchyOffset + 12) == kHierarchyFormatVersion)
        {
            values[18] |= 2u;
            const uint treeCount = min(data.Load(hierarchyOffset + 0), 32u);
            const uint nodeCount = data.Load(hierarchyOffset + 4);
            const uint nodesOffset = HierarchyNodesOffset(data, hierarchyOffset);
            values[4] = treeCount;
            values[5] = nodeCount;
            uint2 stack[128]; // {ノード, 深さ}
            for (uint tree = 0; tree < treeCount; ++tree)
            {
                uint top = 0;
                stack[top++] = uint2(data.Load(hierarchyOffset + (4u + tree) * 4u), 0u);
                while (top > 0)
                {
                    const uint2 item = stack[--top];
                    const uint nodeBase = nodesOffset + item.x * kHierarchyNodeStrideBytes;
                    const uint2 children = data.Load2(nodeBase + 24); // {firstChild, childCount}
                    const uint2 members = data.Load2(nodeBase + 32);  // {memberOffset, memberCount}
                    values[7] = max(values[7], item.y);
                    if (members.y != 0)
                    {
                        values[6] += 1;
                        values[17] += members.y;
                        continue;
                    }
                    values[8] += 1;
                    values[9 + clamp(children.y, 1u, 8u) - 1] += 1;
                    for (uint c = 0; c < children.y; ++c)
                    {
                        if (top < 128)
                        {
                            stack[top++] = uint2(children.x + c, item.y + 1);
                        }
                        else
                        {
                            values[18] |= 4u;
                        }
                    }
                }
            }
        }
    }
    for (uint i = 0; i < kAuditMeshValues; ++i)
    {
        audit.Store((mesh * kAuditMeshValues + i) * 4, values[i]);
    }
}
