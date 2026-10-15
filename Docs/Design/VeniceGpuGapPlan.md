# Venice c01 の GPU 側 4 課題: 原因と修正設計

状態: 第 1 段(課題 A・D-P0 診断・計測基盤 #0)実装済・計測済(2026-10-12。結果は §8)。第 2 段以降(§5 #2〜#6)は未着手。
2026-10-12 起草。精査 `Saved/PerfAudit/nanite-gap-audit-2026-10-12.md` の GPU 側 4 課題を、コード・c01 の
`run0_rg.json` / `run0.log`・既存の実測で裏取りし、反証を通した上で修正の形を決めたもの。各課題の実装時は、それぞれの機能の
設計書(`RenderPipeline.md` §2-1-f / `MeshletHierarchyCull.md` / `MeshletRevision.md` / `MeshletCookQuality.md`)を更新し、本書は
計画と採否の記録として残す。課題 A の契約の真実は `RenderGraphQueueWaitPoints.md`。

## 0. 共通の前提

| 項目 | 内容 |
|---|---|
| c01 は CPU 律速 | Sim 9.6 + Render 18.2 ms > GPU 20.15 ms。GPU 側の利得は**フレーム時間に出ない**。見るのは GPU 壁時計(`RenderGraphProfiler::GetLatestGpuFrameMs`)とパスの和。**2026-10-13 の描画 CPU 第 1 段(RT の消費者ゲート・見積もりの並列化)の後は GPU 律速**(Render 4.92 ms < GPU 16.05 ms・RenderWait 10.86 ms。§9)= 以後は GPU 側の利得がフレーム時間に出る |
| 単発ダンプの床 | 0.37〜0.57 ms、任意のパスに +0.5 ms のスパイク。0.5 ms 級の差は単発では順位が付かない(精査 §1.3) |
| 計測の約束 | **交互 A/B(4 往復以上)・N フレーム中央値(n ≥ 96)・`stats.Meshlet 0`**。`stats.Meshlet 100` は MeshletStatsCount 0.08 ms × 6 ≈ 0.5 ms 混入する。数を取る run と時間を取る run を分ける。他の GPU アプリを閉じる。ビルド・cook・テストと同時に回さない |
| 交互化できている道具 | `E:/Temp/tb/hier_measure.py`(h1/h0 × 2)だけ。c01 の他のスクリプトは 1 構成 1 回・5 フレーム目の単発 → **先に交互化**(§5 #0) |
| 作業ツリー | 触るファイルの多くが未コミット(階層カリング v4・cook 品質・QEM・RenderGraphPool 等)。差分は混ざる。コミットはユーザーの指示があるときだけ |
| コメントの約束 | 「Nanite 22 ns 相当」などの製品比較は分析文書に留め、コードへ書かない |

## 1. 課題 A: async compute の待ちがバッチ先頭にある

### 原因(確定)

- RenderGraph はキュー間の待ちを**バッチ単位**でしか持たない。`BuildBatches`(`RenderCore/Private/RenderGraph/RenderGraph.cpp:908-927`)
  はキューが変わる所でだけバッチを切り、`AddWaitEdge(batchIndex, waitOnBatchIndex)`(同 :929-941)は passIndex を受けず
  `Batch::waitBatches` に積むだけ。呼び出し元 5 か所(:1025 / :1077 / :1087 / :1249 / :1271)は全部 `CompileBarriers` のパス走査の中。
- Execute フェーズ 3 はバッチ全区間を 1 回の `queue.Submit`(:1671)にまとめ、その直前で `queue.WaitGpu`(:1642)。D3D12 の WaitGpu は
  `ID3D12CommandQueue::Wait`(`Rhi/Private/D3D12/CommandQueueD3D12.cpp:151-155`)= キュー単位。
- c01: batch0 graphics 37 パス 3.92 ms → batch1 compute リゾルブ 6 パス 0.615 ms → batch2 graphics 88 パス 15.6 ms が**完全直列**。
  batch2 で batch1 の出力を最初に*宣言*して触るのは pos#48 `Passes.DecalPrepare`(VisBufferGBufferNormal)。その前の 48 パス ≈ 11.9 ms
  (SDSM・影 4 ビュー × 13 段・影ビン・ShadowCascade0〜3)はリゾルブと無関係なのに待っている。
- ただし **エイリアスの解放はヒープ単位**(`RenderGraphPool.cpp:157`、`ReleaseTexture` :218-223)なので、「最初の AddWaitEdge」を待ち点に
  すると c01 では pos#23 `ShadowCascade0`(T12。batch1 が解放した heap 0 の別範囲)に立つ。pos#0〜22 ≈ 1.71 ms の下にリゾルブ 0.615 ms は
  隠れるが、余裕は 2.8 倍でシーン次第で消える。範囲単位にすると pos#48 になる。
- 排他 `meshletShadowContext.asyncCompute = GCVarShadowMeshletAsync.Get() != 0 && !VisBufferResolveAsyncEnabled();`
  (`Renderer/Private/Pipeline/Nodes/CollectNode.cpp:234`)により、既定(ResolveAsync 1)では影のカリングは graphics 直列。
- `RenderPipeline.md` §2-1-g の Sponza −0.8〜0.97 ms は「重なり」の利得ではあり得ない(両構成とも直列)。正体は §8.5 で確定
  (compute キュー上の計測値が短い分 + c1 だけ ≤0.29 ms の重なり)。
  `AsyncComputeBenchmark.cpp:60-61` の reset は `r.Shadow.Meshlet.Async` を戻さず `r.VisBuffer.ResolveAsync 0` を書く(既定は 1)ので、
  「resolve async0」構成は影カリング 13 段が compute へ行く構成になっている。

### 採る修正

**バッチ内の「待ち点(WaitPoint)」で提出を分け、待ちを依存する最初のパスの直前に置く。**

1. `Batch` に `WaitPoint { uint16_t passOffset; uint16_t waitBatch; }` の列を足す(`waitBatches` はダンプ互換のため残す)。
   `AddWaitEdge` に passIndex を渡し(呼び出し元 5 か所)、同じ waitBatch への 2 回目以降は無視(= 最小 passOffset。`CompileBarriers` は
   パス昇順)。passOffset は `batch.passIndices` 内の位置(`RenderGraphPass` に `_batchOffset`)。
2. Execute フェーズ 1 の区間分割(:1455-1509)で待ち点の passOffset を必ず区間境界にし、区間に `waitBefore` を持たせる。フェーズ 3
   (:1633-1678)で「溜めた区間を Submit → WaitGpu → 続き」。空の提出は飛ばす。`batch.syncPoint` は最後の Submit の値。handoff・エピローグ・
   プールの releaseBatch は不変。
3. **エイリアス edge を範囲単位にする**: プールに「今グラフで解放した範囲 {heap, offset, size, queue, batch}」の一覧を持ち、`AcquireTexture`
   は割り当て範囲と重なる解放だけを releaseBatch として返す(`aliasingBefore` のヒープ単位の和集合は据え置き可)。
4. `ResolveSplitBarrierConflicts`(:747-804)に「begin < 待ち点 ≤ end の split ペアは降格」を足す。D3D12 Enhanced Barriers の仕様では
   ECL 跨ぎの split は許容されるので合法性の修正ではなく、GBV の実挙動(:749-754 の既存コメント)に合わせる保守策。c01 は split 0 件。
5. 従来挙動へ戻す CVar `r.RenderGraph.WaitAtDependency`(既定 1、0 = バッチ先頭)。同一ビルドで交互 A/B するため。
6. `rendergraph.dump` に `queueSyncs.batches[].waitPoints{waitBatch, beforePass, reason}`(資源 id か alias 範囲)と GPU 壁時計を出す
   (`RenderGraphExport.cpp:577-606`)。
7. 実装前の監査: batch1 が触る資源(T4/T10/B13 MeshletVisibleList/B6 MaterialSystemBuffer/B45-50/T6-T9 G-Buffer UAV)を pos#0〜47 のパス
   (特に MeshletCullMulti / HierarchyLevelMulti の出力、リゾルブが bindless で読む GpuScene 配列)が**未宣言で書いていない**こと。
   今は先頭の待ちが宣言漏れを偶然隠している。
8. 排他(CollectNode.cpp:234)は**今回は維持**。両立は compute の宣言順を graphics の消費順に揃える必要があり、§5 #0 の 3 構成の数字を見てから。
9. **待ち点を下げるのは graphics のバッチだけ**(実装時の反証で追加。`RenderGraphQueueWaitPoints.md` §2.1)。compute のバッチは従来どおり
   先頭で待つ。理由: フレームの合流は「graphics が compute を待つ」向きだけで、compute が前のフレームの graphics より後になる保証は、この
   グラフの graphics バッチへの待ち(旧実装では必ず先頭)を介した間接的なものしか無い。compute 側の待ち点を下げると、先頭のクリア
   (`VisBufferResolveBinClear` / 影カリング async なら `MeshletCountersClearMulti`)が前のフレームの graphics の末尾(影ビンが読む counters)と
   並走し、プールの使い回しで同じ割り当てを上書きしうる(GPU がフレーム遅れのときだけ出る競合)。c01 の利得(graphics batch2 の待ちを
   DecalPrepare まで下げる)には影響しない。compute 側も下げるなら「最初の compute バッチの先頭で直前の graphics バッチを必ず待つ」を足す。

### 変えるファイル

`RenderCore/Public/ZnRenderCore/RenderGraph/RenderGraph.h`(Batch。:380「1バッチ = 1サブミット」:385 のコメント更新)、
`RenderCore/Private/RenderGraph/RenderGraph.cpp`、`RenderGraphPass.h`(`_batchOffset`)、`RenderGraphPool.cpp/.h`(範囲単位の解放一覧)、
`RenderGraphExport.cpp`、`RenderGraphProfiler.cpp`、`RendererTests/Private/AsyncComputeBenchmark.cpp`(reset と :270 の古いコメント)、
`Docs/Design/RenderPipeline.md` §2-1-f / §2-1-g。

### テスト

- `RenderCoreTests/Private/RenderGraphCompileTest.cpp`(Compile のみ・D3D12・import 資源。Null RHI は Verify で走らないので使わない):
  - `AsyncComputeWaitIsPlacedBeforeFirstDependentPass`: graphics A → compute C → graphics B(独立)→ graphics D(C を読む)で
    `waitPoints == [{batch C, beforePass D}]`(B の前に戻すと落ちる)。
  - エイリアス 2 本: 「同一ヒープ・別範囲」は待ち点を立てない、「範囲が重なる」は取得パスの前に立てる。
  - 待ち点を跨ぐ split ペアが降格される。
- 既存 `AsyncComputeReadAfterGraphicsWriteAddsQueueWait` / `AliasAcrossQueuesAddsWaitEdge` / `AsyncComputeReadOfDepthExcludesDirectOnlyReadAccess`
  は `waitsOn` 互換で通す。RendererTests: `AsyncComputePipelineTest`(on/off 交互)、`MeshletVisBufferGbvTest.ComputeResolveBinsMixedQuadsAcrossTiles`。
  Execute の実順序は RendererTests に実資源で 1 本。

### 計測

- `AsyncComputeBenchmark` を 3 構成(全 off = ResolveAsync 0 + Shadow.Meshlet.Async 0 / resolve のみ / 影カリングのみ)にし、reset を実際の
  既定へ。各構成の最終フレームで rg.json を書きキュー別パス時間を出す(Sponza の −0.8 ms の正体)。
- c01: `r.RenderGraph.WaitAtDependency 0/1` を同一ビルドで交互、GPU 壁時計の中央値。PIX で batch1 が ShadowCascade* と時間軸上で重なることを 1 回目視。

### 見込み

c01 GPU 壁時計 **上限 −0.6 ms**(リゾルブ 0.615 + フェンス往復)。並走中はリゾルブ CS と影 MS ラスタが SM を分け合うので実利得はこれより小さい。
フレーム時間は変わらない(CPU 律速)。**実測(§8.2): c01 GPU 壁時計 −0.395 ms(`[GpuFrame]` 区間中央値、n 16)。**

## 2. 課題 B: 影 4 ビューのカリング起動固定費(52 起動 = 1.34 ms)

### 原因

- **確定**: 「13 段」はステージ数。影のチェーンは CountersClearMulti / InstanceCullMulti / HierarchyClearMulti / SeedMulti / LevelMulti × 5 /
  CullMulti / BitBlockScanMulti / BitScanMulti / BitScatterMulti の 13 パスで、木の段数は 5。各 Multi パスの execute が
  `for v: UploadPassConstants + Dispatch(Indirect)` をビュー数ぶん直列発行(`Renderer/Private/VisBuffer/MeshletCullPass.cpp:176 / :232 /
  :300 / :367 / :426 / :484 / :1473 / :1523 / :1761`)→ 13 × 4 = 52 起動。gpuTimings の和: 影 1.335 / 主 0.813 / 相 2 0.132 = 2.28 ms。
  段数 = `max(scene.MaxHierarchyDepth(), 1)`(:929、:1652-1654)で全ビュー共通、単調増加。
- **推定(未計測)**: 固定費の正体は「ほぼ空のディスパッチが依存した global 読みの連鎖(約 10 往復)を 1 本ずつ直列に通す時間」。
  LevelMulti 合計 0.557 ms(4 ビュー・葉 80k)対 主 Level 合計 0.240 ms(1 ビュー・葉 127k)= 仕事が少ないのに 2.3 倍 →
  同一パス内のバリア無し 4 ディスパッチをドライバが重ねていない示唆。**ディスパッチ単位の GPU 時間は取れていない**(タイムスタンプはパス単位)
  = 利得の全部を決める未知。occ2 でも影のチェーンは 1.31 ms で消えない。

### 採る修正

**影 4 ビューを段ごとに 1 ディスパッチへ(ビュー = `SV_GroupID.z`)。段階導入。**

- ビュー表は **cbuffer の構造体配列**(`MeshletCullConstants views[kMaxMultiViews]` + 入口で `static uint gView = groupId.z`、
  `gMeshletCull` を `gViews.views[gView]` へのマクロに)。共有の判定関数(ProjectedClusterError / SphereInFrustum / BelowMinContribution /
  ResolveLodScale / HZB プローブ)は書き換えない。z はグループ一様なので `DescriptorHandle` は一様のまま(nonuniform 不要)。
- **完了検出**: 段のカーネルは今 launchedGroups を自分のビューの件数から再計算して最後のグループを判定する(`MeshletCull.slang:1596-1597`、
  :1486)。z 統合で x × y がビュー最大になると小さいビューで早期成立 → 競合。段ごとの共有ワード(間接引数とは別バッファ)に各ビューの最後の
  グループが `InterlockedMax(件数のグループ数)` を書き、次の段はそこから launchedGroups を求める。完了数はビューごとのまま。
- **起動引数**: 2D タイル化(x ≤ 4096。`MeshletGpuScene.slang:36, 46-52`)があるので x と y を**別々に** InterlockedMax(min / ceil の
  単調性で x × y = TiledGroupsLaunched(max))。z = ビュー数は Clear が書く。judgeArgs / scatterArgs も同じ Max 形。
- **Clear の責務**: 引数が上書きから Max に変わるので、levelArgs[1..L] / judgeArgs / scatterArgs / 共有ワードを毎フレーム 0 に戻す書きと
  RG の Write 宣言を Clear パスに足す。
- 段階: **(0) 先に半日で未知を潰す** = RendererTests に `DISABLED_` 計測(`CreateBenchDevice()`・交互)で「同じ 4 ビューを 1 パス内 4 Dispatch
  vs Dispatch(x, y, 4) 1 回」を比べる。ドライバが既に重ねていれば P1 は不成立で P2(ステージ融合: Clear 統合 / 別エントリ `CsInstanceCullSeed` /
  BitBlockScan+BitScan)を先にする。(1) 遅延律速の Clear / Seed / Level / BitBlockScan / BitScan だけ統合(52 → ≈20 起動)して計測。
  (2) 仕事量律速の CullMulti / BitScatter(x = 最大で ≈2.2 倍のグループが空回り)は実測で決める。
- バッファはビュー別のまま(stats と影ビンがビューごとの counters / args を読む)。index だけ表に載せる。
- 保留: 空の段を起動しない(count 付き DispatchIndirect。RHI は count 引数化だけ)、幅 16(形式版 5 + 全再 cook。深さ 5 を決めるメッシュの特定が先)、
  主ビューとの Seed 統合(今の既定構成 = GPU フィット SDSM + AfterGBuffer では不可)。

### 変えるファイル・テスト

`MeshletCullPass.cpp`(AddHierarchyTraversal / AddBitCompaction / AddMultiViewPasses の execute、DispatchTiled2D の z 版)、`MeshletCull.slang`
(per-view 欄、Seed / Level / CullWork / FinishHierarchyLevel / Bit 系 / Clear)、`MeshletGpuScene.slang`(z の契約)、
`MeshletVisBufferTest.cpp`(:7407-7412 のマルチビュー比較を拡張)+ 新規 `DISABLED_` ベンチ、`MeshletHierarchyCull.md`(§8.3 を契約に置換。
**:3 の「既定オフ」は `PipelineCommon.cpp:41` の既定 1 と不整合 = 直す**)。
テスト: `HierarchyCullMatchesFlatCull` 全ケースがバイト一致。追加(比較条件は 3 つに分ける。hierCounters を丸ごと比べない):
(1) 意味上の件数(judged / visible / 段ごとの件数)が単一ビュー実行と一致、(2) 完了数は共有の x × y(統合で起動グループ数が変わるので
単一ビューの値とは一致しない)、(3) 密リストは順序ありビューは並びまで一致、順序なしビューは集合で一致(既存 `expectSame` の規則
`MeshletVisBufferTest.cpp:7345-7358`)。件数が 10 倍以上違う 4 ビュー + 全滅ビューの混在で、全滅ビューの meshDispatchArgs = 0。
Clear の 0 戻しは **同じバッファを使い回して「大 → 小 → 全滅 → 通常」の順**に実行し、間接引数・共有ワード・完了数を直接読んで確かめる
(「空 → 普通」だけでは Max 形の引数が増える方向しか試さず、クリア漏れを検出できない)。4096 境界を跨ぐ件数も含める。
2D タイル化の max 合成は CPU 側の単体テスト。RenderChecks(CSM Golden 不変・gpu-validation)。

### 見込み

−0.4〜−0.6 ms(**未検証**。段階 0 で「既に重なっている」と出れば不成立、その場合 P2 で −0.1〜0.2)。課題 A の排他解除まで入ると影カリングは
compute へ戻り、この連鎖は graphics の下に隠れて実効利得は縮む。

## 3. 課題 C: 主ビュー 1.10M 判定 → 46k 描画 / VisBufferRaster 1.68 ms

> 反証で最も大きく変わった課題。**「28.6 ns/クラスタ 対 Nanite 22 ns = ラスタの非効率」は成立しない。** MS ラスタの単価は影を含む全パスで
> 24〜27 ns/クラスタ(0.26〜0.30 ns/三角形。ShadowCascade3 4.316 ms / 183,567 = 23.5 ns、Cascade2 26.5 ns、noocc 主ビュー 25.9 ns)。
> 主ビューの 36 ns は 46k という小さい起動の固定費と TwoSided / Masked バケットの全数再起動分。描画時間を決めるのは三角形数 × クラスタ数 =
> cook の簡約の質で、「ポリゴン数が減らない」本題は課題 D に属する。

### C-1: 判定 1.10M → 描画 46k

- **確定**: 木がノードで捨てるのは「細かすぎ / 粗すぎ / 視錐台 / 寄与(影)」だけで**遮蔽は判定しない**(`MeshletCull.slang:1381-1414`)。
  二相(既定)ではインスタンス単位の遮蔽棄却も止まる(:512-531 の `deferredEnabled == 0` 条件)→ 視錐台内の全 DAG クラスタ 2.04M が予約される。
  「粗すぎ」の下限 `ProjectedClusterErrorLowerBound`(:1323)は透視で `(中心距離 + ノード半径)` 割り = 近くの大きなノードで実値の半分以下。
  理由別の内訳が取れない(hierCounters に理由カウンタが無く、stats は 8 B しか写さない)。
- **原因配分は未確定**: 「遮蔽をノードで捨てても最大 −24%」は過小(遮蔽された部分木には LOD 棄却分も含まれる)。影 1.4 倍との比較には
  ortho の厳密下限 / インスタンス遮蔽 / コーン無効の 3 つの差がある。
- **採る修正 = C1-a 診断**: (1) コード変更なしで `r.VisBuffer.Occlusion.TwoPhase 0/1` を交互に走らせ、`stats.Meshlet` の judged の差 =
  インスタンス単位の遮蔽が刈れる量を出す(**結果 §8.4: judged −5.4%**)。(2) `CullResolvedSlot` に `out uint reason`(視錐台 / LOD 細 / LOD 粗 / 寄与 / 遮蔽 / コーン / 可視)、
  `KeepHierarchyNode` にノード刈り込み理由を返させ、`valid` レーンだけ `WaveActiveCountBits` → 先頭レーン 1 回の InterlockedAdd を
  hierCounters の byte 160.. へ。`hierStatsEnabled`(stats.Meshlet > 0)で分岐を消す。`MeshletStats.cpp:217` の CopyBuffer と `kValuesPerSlot` を
  同時に広げる。カウンタ有効時の run は性能計測に使わない。
- **条件付き C1-b**(shrink 格納・版上げなし): ノードごとに実効の遠半径 `ρ = max_i(|c_i − C| − r_i)` を**全子孫クラスタの LOD 球**
  (切り口判定が使う球。子ノードの包含球ではない)から直接計算し、`shrink = radius − ρ ≥ 0` を `MeshletHierarchyNode::_pad[0]` に入れる。
  下限は `e_min × s × lodScale / max(D + s × ρ, 1e-3)`。根拠: 三角不等式 `dist(cam, c_i) − r_i ≤ D + |c_i − C| − r_i ≤ D + ρ` と、実値側
  (`MeshletCullMath.slang:14`)と同じ `max(·, 1e-3)` の単調性で、全ての子孫クラスタについて bound ≤ 実値。
  **子ノードの包含球から ρ を出してはならない**(包含球は子孫を包むだけで LOD 球ではなく、|C_child − C| − r_child が実際の最大値より小さく出て
  下限が実値を超える = 可視クラスタを「粗すぎ」で捨てる)。**生成と検証は同じ式**: どちらも全子孫クラスタの LOD 球に対する直接計算
  `ρ = max_i(|c_i − C| − r_i)` で、`ValidateMeshletHierarchy` は再計算した ρ(float の上向き丸め)に対して `記録した ρ ≥ 再計算の ρ`
  (= 記録した shrink ≤ 再計算の shrink)を検査する。子ノードの合成不等式 `ρ_parent ≥ max_child(|C_child − C_parent| + ρ_child)` は
  安全側の十分条件であって直接計算値が満たすとは限らない(例: 子中心 (±10, 0)・各子のメンバー LOD 球が中心 (±10, ±1) 半径 1 なら
  子の ρ = 0、親の直接計算 ≈ 9.05、合成は 10 以上を要求)ので、**検証に使わない**。検証の失敗はページ化の書き出し中止(`RenderMesh.cpp:651`)/
  ロード時の木の無効化(:1616)に落ちるため、生成式と検証式のずれは即「木なし」になる。版 4 の木は pad 0 = shrink 0 = ρ = radius = 今の式と
  一致するので再 cook なしで動き、再 cook した資産だけ締まる。着手は C1-a の「LOD 粗」カウンタが CullWork + Level の相当分を占めると
  出た場合。
- **保留 C1-c**(ノード遮蔽 + 相 2 で再走): 相 2 に段の連鎖が増え差し引き 0 近傍か負。ページ化メッシュは `MeshStreaming.md:234-238` の契約で除外必須。

### C-2: VisBufferRaster 1.68 ms

- **確定**: パス `VisBufferRaster` は 1 つの密リスト(46k グループ)に対して opaque + TwoSided + Masked バケット K 本の `DispatchMeshIndirect` を
  同じ args で全数再起動する(`VisBufferPass.cpp:207 / :214 / :225`、相 2 も :308-323)。対象外グループの MS は依存ロード 5 回の後
  `SetMeshOutputCounts(0,0)`(`VisBufferRaster.slang:101-127`、Masked :254-261)。
- **推定(未計測)**: 空グループ 1 個の単価は 1.4〜6 ns の幅(`ShadowOpaqueBins.md:10` の上限 ≤1.35 ns、MeshVelocity 差分 ≈5.8 ns だが別 MS)。
  K+1 = 4 でも 0.26〜1.1 ms。K はログに出ない。
- **採る修正 = C2-b**: TwoSided / Masked の起動を特殊クラスタの区画に絞る。既存の bit の詰め(HW/SW の 2 本の bitset と uint2 のプレフィックス)に
  **特殊 bitset を 3 本目**として相乗りし(`CsMeshletCullWork` で InterlockedOr、`CsMeshletBitBlockScan` / `CsMeshletBitScan` のプレフィックスを
  uint3 に、`CsMeshletBitScatter` で特殊クラスタの密 index を特殊区画へ**スロット順**に書く)、パスは増やさない。相 2 の追記詰めも同じ bitset。
  特殊 = 「Masked または TwoSided、かつ HW 担当」。特殊区画の起動端数は FinishCompaction と同じ契約で空きマーカー。MS は skipMasked /
  skipTwoSided の規則を残し一覧から密 index を引くだけ(payload 不変)。
  **「wave 集約 + アトミック追記(順序不定)」は不可**: 深度テスト Greater の同深度の勝者は描く順で決まり、スロット順の決定性は明示の契約
  (`MeshletCullPass.cpp:848`、`MeshletHierarchyCull.md` §8.2)。影のビンが順序不定でよいのは深度だけだから。
- **着手条件 = C2-a 実測**: `MeshletScene` の有効 Masked バケット数と HasTwoSidedBuckets を `stats.Meshlet` のログへ出し、PIX で VisBufferRaster 内の
  1 + 1 + K 本の DispatchMeshIndirect を個別に取る(中央値)。「絵が欠ける検証用 CVar」は作らない。
- 保留: MeshVelocity(植生の風で常に Moved。やるなら Moved bitset を 4 本目に)、宣言上限 128/128 の見直し、多マテリアルクラスタ(課題 D の後)。
- テスト: 既存 `MaskedRaster*` / `TwoSidedRastersBackFaces` / `MaskedRasterBeyond32Buckets` / `HybridPartitionsCompactedListByRasterClass` /
  `TwoPhaseAppendPadsDispatchRemainder` + 起動グループ数 = 特殊クラスタ数。**スロット順の検査は「従来の密リスト(相ごと)を特殊条件で
  フィルタした列と、特殊区画の列が完全一致する」**ことで行う(2 フレーム連続のバイト一致は逆順の実装でも通るので順序の保証にならない)。
  相 2 の追記分は相 1 の生存数を足した密 index で一致、4096 超の端数マーカー、同深度の衝突を含む入力で従来と画像一致。
  RenderChecks は既定値で通す(しきい値は触らない)。
- 見込み: −0.26〜−1.1 ms の幅(**未確認**。C2-a で確定してから書き直す)。

## 4. 課題 D: ポリゴン数が減らない(Zen 4.45M 対 UE 1.57M 三角形、46k 対 14k クラスタ)

### 原因(推定。支配要因は未確定 = 診断が無い)

- (a) 根の大きさは主ビューの主因ではない(c01 T=1 で根 908 クラスタ / 58k 三角形 = 1.3%)。ただし T=∞ でも 15,598 クラスタ = UE の T=1 総数より
  多い → 遠景・影・常駐には効く。
- (b) 段ごとの簡約率: 集計では段平均 0.503 だが、**持ち越し(`BuildMeshlets.cpp:1116-1123`、:1235-1239)は新クラスタを発行しないので総量比に
  現れない**。グループごとの固定率 × 達成簡約率の分布は**未計測**。
- (c) **同じ誤差での三角形数 = 簡約の質**が支配的と推定: UE は T=4(0.57M)でも参照との差が床、Zen は T=1(4.26M)で 44.6k。差の場所 = 細い形状・
  鋭い稜線。曲線を動かしたのは S1 尺度不変属性重み(−10〜15%)・Spatial(−28%、クラスタ +12%)・E7 継ぎ目 Protect 外し(良い側)・
  q12 自前 QEM(悪い側)。E1 / E5 / R1 / WG は動かさなかった。
- (d) LOD 判定の尺度は曲線を動かさない。参照自体が Zen 9.37M vs UE 5.65M(T=0.125 は LOD0 固定ではない)→ LOD0 の内容差か簡約の差か未確定。

### 採る修正

**P0 診断を前置(0.5〜1 日・cook 形式不変・既定 nullptr で費用ゼロ)→ P1 = Spatial(sp2 の形: 全段・min 112・fill 1.0)を既定にし、
埋まり低下の回復手を P0 の結果で選ぶ。**

- **P0(1)** `MeshletBuildDiagnostics` に段ごとの表: グループ数・入力/目標/通常簡約後/prune 後/sloppy 後の三角形・持ち越し数・一意位置のうち Lock の
  割合(サブメッシュ境界 / 継ぎ目 Protect / グループ境界を別に)・step error の内訳・発行クラスタの三角形数ヒストグラム・**クラスタの一意頂点数と
  葉の停止理由(三角形律速 / 頂点律速 = 頂点 ≥ 125 かつ三角形 < 112)**。`BuildDagLevel`(:983-1330)の各段階で足し込む。`DISABLED_` テストで
  上位 12 メッシュ + 全体に従来 / Spatial を並べる。これが Spatial の +12% の帰属(端数 / 頂点律速 / 接続性)を決める。
  加えて **LOD 球の肥大の診断**: 段ごとに「グループの LOD 球の半径 ÷ メンバー(子)の球の最大半径」と「LOD 球の半径 ÷ グループ三角形の
  幾何的な広がり(AABB の対角)」の分布を従来 / Spatial で並べる。投影誤差は `誤差 / max(距離 − 半径, ε)` の形なので、離れた形状を 1 つの
  グループにまとめて LOD 球が肥大すると、メンバーが小さくても粗い段へ切り替わりにくくなる。Spatial の「同じ三角形数で差分画素 −28%」が
  簡約の質ではなく LOD 球の縮小で効いている可能性を、この比で切り分ける(カリング用の球 = メッシュレットの bounds と、LOD 判定用の球 =
  グループ球は Zen でも別物で、親球は子球を包む単調性を保っている。球を小さくする変更は単調性を壊すので、ここでは測るだけ)。
- **P0(2)** 画像差の幾何 / 陰影分離: viewmode WorldNormal=3 / Depth=7 で T=1 と参照の差を最終色 / 深度 / 法線で別に数える
  (`viewport.viewmode N` が計測スクリプトの `--extra` に乗るかは**未確認** = 先に 1 回試す。床を各 viewmode で先に取る)。
- **P0(3)** LOD0 固定参照は **`r.VisBuffer.ClusterLod 0`**(`PipelineCommon.cpp:75`)で撮る(`LodPixelError 0` は LOD0 固定ではない)。
  ページ化メッシュは全ページ常駐を確認。UE 側の LOD0 強制手段は未確認(やらない。「LOD0 の内容差は未確認」のまま進む)。
- **P1 本体**: N=1024 ハイブリッド案は捨てる(粗い段が全部従来分割になり、−28% を測った形と違う)。sp2 全段を基準に、P0(1) の停止理由で分岐:
  頂点律速が主なら min_triangles / 併合では戻らないので (a) LOD0 だけ Spatial・粗い段は従来 (b) 粗い段だけ Spatial (c) 頂点上限側(MS・GPU 契約の
  変更 = 別案)を A/B。**P0(1) の結果(§8.6): 停止理由は端数(partial)が主で頂点律速はむしろ減る → 回復手は min_triangles / 併合側、(c) は不要。**
  **採用条件: 同等画質(同じ差分画素)で、交互 A/B の GPU 壁時計の中央値が悪化しないこと。** 三角形数・カリング時間は
  原因分析の指標であって採否の条件にしない(既存実測の VisBuffer −0.13 / cull +0.4〜0.5 ms は合計 +0.27〜0.37 ms の**悪化**で、
  単発ダンプの床を基準にするとこれを採用してしまう)。
  **P1 の結果(2026-10-13、`MeshletCookQuality.md` §14)**: min_triangles(64〜120)/ fill_weight(0.25〜1.0)ではクラスタ数は Greedy +16〜19% のまま
  (端数の主因は大きい入力の切り方と小さい部品。小さいサブメッシュではない)。(a)(b) を測ると利得は LOD0 と親の段の半々。同じ画質の交互 A/B で
  全段 Spatial は V3 比 **+1.0 ms = 不採用**。充填を考える Zen の分割(FillAware。クラスタ数 ≒ Greedy、同じ画質の主ビュー三角形 −14%)も +0.32 ms で
  条件を満たさない(opt-in で残す。影の時間が三角形と逆に増える理由が未確認)。
- 条件付き後続: **P3**(薄い部品を潰さない QEM)は P0(2) で深度差が主かつ残差上位が薄片のときだけ。**P5**(簡約後の法線再計算)は陰影差が主の
  ときだけ。法線を作り直すなら角度差 × 局所辺長を stepError に加えて「親 ≥ 子」の単調性は保つが、これは陰影差の**上界ではない**
  (投影誤差は照明・粗さを入力に持たない。`MeshletCookQuality.md` が属性誤差を経験的調整と明記しているとおり)。加算量は画質評価で採否を
  決める推定尺度として扱う。**P4**(継ぎ目 Protect)と **P2**(マテリアル横断)は、ユーザー決定(2026-10-12)で「段数制限」ではなく
  **継ぎ目とサブメッシュ境界を固定せず、属性誤差で値段づけする**設計に置き換えた。段階 1 = Protect を全段で外す、段階 2 = メッシュ全体で
  1 本の DAG(クラスタは 1 材質のまま)。設計の真実 = `MeshletBoundaryPricing.md`(契約 `VertexColorUv1.md` §2.5 / `MeshletRevision.md` A4 の
  書き換えを含む)。
- **P6 頂点を動かす簡約の A/B(`meshopt_simplifyWithUpdate`)**: Zen の既定は `meshopt_simplifyWithAttributes`(既存頂点から選び直すだけ)で、
  粗い段で選べる近似形状がその分制限される。自前 QEM(最適配置)は Venice で負けたが原因は未特定なので、同じライブラリの頂点更新で
  仮説を切り分ける。守ること: (a) **グループの頂点を新しいスロットへ複製してから更新する**(下位 LOD のクラスタが参照する共有頂点を
  上書きしない。自前 QEM の頂点追記の経路 `QuadricSimplify.cpp` を流用)、(b) 境界(固定)頂点は位置・属性とも動かさない、(c) 属性も更新対象に
  含め、法線は正規化し接線は直交化、(d) cook 形式は不変(頂点が増えるだけ)。採用条件は P1 と同じ(同等画質で GPU 壁時計が悪化しない)。
  P0(2) で幾何差が主と出た場合に P3 より先に試す(ライブラリ側の実装で、自前の配置計算より失敗確率が低い)。

### 変えるファイル・テスト・計測

`MeshCook/Private/BuildMeshlets.cpp`、`MeshCook/Public/ZnMeshCook/RenderMesh.h`(診断)、`RendererTests/Private/MeshletCookedAssetAuditTest.cpp`
(新規 `DISABLED_DagLevelStatistics*`)、`MeshletCookTest.cpp`、計測スクリプト(交互化・viewmode)、`MeshletCookQuality.md`(§12 診断・§10 既定変更)。
テスト: 既存 MeshletCookTest.* / FoliageMeshletTest.*(31 件不変)、外周一致群、診断の自己整合(合成メッシュで表の合計 = cook 結果)。
計測: cook し直し(E: の空きを先に確認)→ `DISABLED_CookedMeshStatistics` → t_sweep(T 0.5/1/2/4)交互 → 参照 T=0.125 を同じ cook で撮り
img_diff_align → RenderChecks(Golden が変わる → 差分画像を添えてユーザー承認)。
見込み: 確かなのは同じ差分画素で主ビュー三角形 −18%(4.45M → 3.65M、sp1 実測)。GPU は既存実測で VisBuffer −0.13 / cull +0.4〜0.5 =
合計 **+0.27〜0.37 ms の悪化**(単発ダンプ)。埋まりを戻せてクラスタ数を base5 ±3% に収めれば cull の増分が消え、影(occ2)は
`r.Shadow.Meshlet.LodPixelError` 次第で三角形比例の削減が出うる(未計測)。採否は上の条件(GPU 壁時計が悪化しない)で決める。

## 5. 実装の順序

ビルドと GPU 計測は 1 本ずつ。World 型索引(Engine モジュール)の作業と**ビルド窓を重ねない**。

| # | 作業 | 触るモジュール | 備考 |
|---|---|---|---|
| 0 | **計測基盤**: AsyncComputeBenchmark 3 構成 + reset 修正、rg.json に GPU 壁時計、c01 スクリプトを交互 ≥4 往復・中央値・`stats.Meshlet 0` に。コード変更なしの A/B 2 本(`r.VisBuffer.Occlusion.TwoPhase 0/1` の judged 差、`Shadow.Meshlet.Async 0/1`)、C2-a のバケット数ログ。GPU 壁時計のログ `[GpuFrame]`: `EngineLoop.cpp` の FramePhaseTimer に同居し、`stats.FramePhases N` のとき `[FramePhases]` 行の直後に `[GpuFrame] {N}f avg(max) ms: {avg:.3f}({max:.3f})` を出す(N = 回収できたフレーム数)。値は graphics キューの先頭→末尾のタイムスタンプ差を `UiRenderer::LatestGpuFrameMs()` 経由で取ったもので、MaxFramesInFlight ぶん遅れ、未回収のフレームは数えない | RendererTests / RenderCore(Export)/ Renderer(ログ)/ Entry(`[GpuFrame]`) | 全課題の採否がこれに乗る。**済**(2026-10-12。§8) |
| 1 | **A**(待ち点 + 範囲単位エイリアス + CVar + dump)と **D-P0 診断**を同じビルド窓で | RenderCore + RenderCoreTests / MeshCook + RendererTests | RenderGraph.h の変更は下流全部を再ビルド。**済**(2026-10-12。§8.1 / §8.2 / §8.6) |
| 2 | **D-P1**(sp2 全段 + 回復手)→ Venice 再 cook → t_sweep 交互 → 採否 → RenderChecks(Golden 差分で承認) | MeshCook | 本題。cook 形式不変 |
| 3 | **B 段階 0** ベンチ → 結果で **B-P1 段階 1** または **B-P2** | Renderer + Shaders + RendererTests | cook し直し後の数字で測る |
| 4 | **C2-a** 実測 → **C2-b** 特殊 bitset | Shaders + Renderer + RendererTests | #3 と同じ MeshletCull.slang の Bit 系 = 直列 |
| 5 | **C1-a** カウンタ → 数字で **C1-b** | Shaders + Renderer + MeshCook | C1-b の cook 変更は #2 の再 cook に相乗りしない(差分の切り分けを優先) |
| 6 | 保留分(B の count 付き DispatchIndirect・幅 16、A の排他解除、D の P2〜P5) | | 数字が出てから |

## 6. 決定(ユーザー不在時の既定。異なる判断があれば差し替える)

1. 未コミットの束はコミットしない(コミットは指示があるときだけ)。差分が混ざることは報告で明示する。
2. A: 範囲単位エイリアス(§1 修正 3)は**入れる**(入れないと c01 の待ち点は pos#23 でシーン次第で利得が消える)。
3. A: `r.Shadow.Meshlet.Async` の既定と排他の解除は #0 の 3 構成の数字が出てから。
4. B: 段階 0 のベンチで「ドライバが既に重ねている」と出たら P1 を捨てて P2 に切り替える。P1 は GPU フィット限定の近道ではなく一般形で書く。
5. B: 幅 16(形式版 5 + 全再 cook)は保留。
6. C: C1-c は保留。C1-b は C1-a の数字が出てから。
7. D: P1 の採用条件は「同等画質で、交互 A/B の GPU 壁時計の中央値が悪化しない」。三角形 −15% は目安であって条件ではない。RenderCheck Golden の更新は差分画像を添えて承認を得る(自動では変えない)。
8. D: P4(Protect の段数制限)は着手しない。代わりにユーザー決定(2026-10-12)で、継ぎ目とサブメッシュ境界を属性誤差で値段づけする
   設計(`MeshletBoundaryPricing.md` 段階 1・2)へ進む。
9. D: UE 側の LOD0 強制撮影はやらない。
10. 計測コスト(中央値 n ≥ 96 × 交互 ≥4 往復 × 構成数)は許容する。
11. A: `r.RenderGraph.WaitAtDependency` は**既定 1 を維持**(c01 GPU 壁時計 −0.395 ms、RenderChecks 5 シナリオ PASS。§8.2 / §8.1。2026-10-12)。
12. A: 排他(`CollectNode.cpp:234`)は**維持・既定据え置き**(影カリング async の A/B が差なし。§8.3)。3 の「数字が出てから」はこれで閉じ、
    両立(排他解除)は保留分(§5 #6)のまま。
13. 計測: `AsyncComputeBenchmark` の中央値は、定常化待ち(描き始め 3.5〜4.5 秒の遅い期間を外す)を入れた修正後は**採否に使ってよい**
    (§8.5。往復間の中央値が 10% 超ぶれると警告が出る。その run は使わない)。c01 は `[GpuFrame]` 区間中央値(交互 ≥4 往復)。

## 6.1 参考(今回は着手しない)

- **位置ストリームの圧縮(DGF 型の固定ブロック形式)**: メッシュレットの位置とトポロジを 128 B の固定ブロック(≤ 64 三角形・≤ 64 頂点、
  メッシュ共通の格子に量子化してブロックごとのアンカーとビット幅、ストリップ風の制御ビット)に詰める形式(HPG 2024 の DGF。エンコーダと
  参照デコーダは GPUOpen の DGF-SDK、MIT)。Zen のクラスタは 128 三角形・128 頂点で頂点 48 B(位置込み約 6 KB/クラスタ)なので、位置 +
  トポロジを 256 B 程度に落とせれば VisBuffer のラスタの頂点フェッチ帯域と常駐メモリ・ページのストリーミング量が減る。効かないもの:
  三角形数・クラスタ数(cook の簡約)、カリングの起動固定費、async の待ち。ハードウェア復号は AMD の将来世代向けで本機には無い。
  検討の条件: 常駐メモリかストリーミング予算が壁になる、ラスタ単価 24〜27 ns/クラスタのうち頂点フェッチが支配的と PIX で出る、
  AMD の DGF 対応ハードウェアを RT の対象にする、のどれか。cook 形式の変更(非可逆量子化の誤差予算を LOD 誤差と整合させる)と
  メッシュシェーダ側の復号で週単位。参考にする場合は `@thirdparty` の印と `.tps` を付ける。

## 7. 未確認

- B の「同一パス内の 4 ディスパッチをドライバが重ねているか」(段階 0 のベンチで確定)。
- C2 の空グループ単価(1.4〜6 ns)(C2-a の PIX で確定)。有効バケット数は c01 で出た(§8.4: live 7 / masked 1 / twoSided 1)。
- D の差の幾何 / 陰影の配分(P0(2))、LOD0 の内容差(P0(3))。Spatial の埋まり低下の帰属(P0(1))は §8.6 で確定(端数)。
- A の Sponza −0.8〜0.97 ms の正体 = **解決済み**(§8.5)。
- 追加(2026-10-12): 同じディスパッチの計測値が graphics キューと compute キューで 2〜4 倍違う理由(§8.5)。
- 追加(2026-10-12): PIX での重なりの目視(batch1 のリゾルブが ShadowCascade* と時間軸上で重なること)は未実施。
- 追加(2026-10-12): `AsyncComputeBenchmark` の中央値の矛盾 = **解決済み**(§8.5。描き始めの遅い期間を往復が拾っていた)。
  遅い期間の正体(一時ヒープがシステムメモリ側にあり OS が VRAM へ移す、という推定)は未確認。
- 全 4 課題の GPU 利得は c01 のフレーム時間には出ない(CPU 律速)。フレーム時間を動かすのは World 型索引(別作業)。

## 8. 第 1 段の結果(2026-10-12)

計測機 RTX 3070、ブランチ `auto/2026-09-30`(未コミット差分を含むビルド)。Debug 構成が主(AsyncComputeBenchmark だけ Profile も 1 回)。
生データ: c01 の A/B は `E:/Temp/UeSceneComparison/all/perf_zen_x/ab_waitpoint` / `ab_shadowasync` / `ab_twophase2`、RenderChecks は
`Saved/RenderCheck/20261012-172042`。cook 診断の全文(`step5_daglevel_largest.txt` / `step5_daglevel_all.txt`)は計測セッションの一時領域に
あり、恒久の置き場は未定。c01 の実行は `--play false`(Sim 0.039 ms)。数字は計測結果からそのまま写した(推定を数字にしていない)。

### 8.1 検証(RenderChecks・テスト・失敗検出)

| 項目 | 結果 |
|---|---|
| RenderChecks(Debug、5 シナリオ) | 全 PASS(`[Verify] OK` 17.8 分)。distant-shadows 75.1 s / gltf-feature-tests 584 s / gpu-validation 224.4 s(撮影 5 枚、D3D12 ERROR 0 件、NaN/Inf/負値 0、負例検出 OK)/ mesh-streaming 95.2 s / texture-streaming 79.8 s。しきい値・`allowedWarnings` は不変 |
| テスト | RenderCoreTests 73/73、RendererTests 646/647(1 SKIP = 既存の RiverFlowBake の opt-in)、RenderIntegrationTests 29/29、EngineTests 355/355、ShadingTests 11/11、XeSSTests 3/3 |
| 失敗検出の証明 | `RenderGraph.cpp:979` の待ち点の `passOffset` をわざと 1 つ前にすると待ち点テスト 3 本が落ち、戻すと 73/73 |
| 第 3 段後の再検証(2026-10-12 夜。Codex 実装レビューの修正 = FrameOrder の待ち点・前グラフ待ち・`ReadMeshAssetFile` の属性複製・ベンチの定常化待ちを含む) | RenderChecks 5 シナリオ全 PASS(`Saved/RenderCheck/20261012-200804`、18.0 分)。テスト = RenderCoreTests 78/78、RendererTests 648/649(1 SKIP 既存)、RenderIntegrationTests 29/29、EngineTests 355/355。c01 の待ち点 A/B はこの修正後は未再計測(`MeshletBoundaryPricing.md` §9.2 で取り直す) |

### 8.2 課題 A: 待ち点の A/B(c01)

条件: `r.RenderGraph.WaitAtDependency` 1(wp1 = 既定)/ 0(wp0)を同一ビルドで ABBA 4 往復、run あたり 700 フレーム。`[GpuFrame]` /
RenderWait / Render(CPU) は 100 フレーム平均の区間値で、ウォームアップ 2 区間を捨てた run あたり 4 区間 × 4 run = n 16(1600 フレーム)の
中央値(括弧は min..max)。rg の値は run ごとの単発ダンプ(n 4)。

| 指標 | wp1(既定 1) | wp0(0) | 差 |
|---|---|---|---|
| GPU 壁時計 `[GpuFrame]`(ms) | 20.093(20.007..20.343) | 20.488(20.423..20.621) | **−0.395**(範囲が重ならない) |
| RenderWait(ms) | 2.002(1.473..2.542) | 2.494(2.045..2.809) | −0.49 |
| Render(CPU)(ms) | 17.894(17.591..18.299) | 17.780(17.563..18.259) | 差なし |
| rg graphics パス和(ms、単発 n 4) | 19.636(19.529..19.707) | 19.290(19.159..19.512) | +0.35 |
| rg 全パス和(ms、単発 n 4) | 20.420(20.323..20.494) | 19.906(19.774..20.127) | +0.51 |
| rg `gpuFrameMs`(ms、単発 n 4) | 19.714 | 20.067 | −0.35 |
| batch2 の待ち点 | `Passes.DecalPrepare` pos#36(前段 12.9 ms) | `SdsmReduceInit` pos#0 | |

run ごとの GpuFrame 中央値: wp1 20.046 / 20.245 / 20.099 / 20.079、wp0 20.458 / 20.460 / 20.550 / 20.609(最悪の wp1 run が最良の wp0 run より速い)。
重なった区間では各パスが伸びる(compute リゾルブ 0.615 → 0.780、`MeshletHierarchyLevelMulti` 0.526 → 0.783、`VisBufferResolve` 0.505 → 0.603 ms)。
**パス和は +0.35〜0.5 ms 増えるが、壁時計は −0.40 ms = 正味の利得**。パス和で採否を判断すると逆の結論になる(採否は壁時計で)。
見込み(§1「上限 −0.6 ms」)に対して: 実利得 −0.40 ms は確定。PIX での重なりの目視は未実施。
再計測(2026-10-12 22:16〜22:21、第 3 段後の修正を含む 21:49 の Profile ビルド、cook A、ABBA 4 往復 n 16): wp1 23.071(21.902..23.501)/ wp0 23.767(23.417..24.147 → 24.137)ms = **−0.696 ms**(再現。run の中央値は重ならない)。絶対値は VRAM 逼迫で +3 ms 高い(`MeshletBoundaryPricing.md` §9.2 / §9.4)。

### 8.3 影カリング async の A/B(c01)

`r.Shadow.Meshlet.Async` 1(sa1)/ 0(sa0)、2 往復、n 8 区間。

| 指標 | sa1 | sa0 | 差 |
|---|---|---|---|
| GPU 壁時計 `[GpuFrame]`(ms) | 20.146(20.018..20.289) | 20.115(19.996..20.271) | +0.03(範囲が重なる = 差なし) |
| RenderWait(ms) | 2.014(1.408..2.375) | 2.225(1.633..2.415) | |

rg では両構成とも compute キューはリゾルブ 6 パスだけ(影カリングは graphics)= 排他(`CollectNode.cpp:234`)どおりで、既定(ResolveAsync 1)では
この CVar は何も変えない。

### 8.4 C1-a(1): 単相 / 二相の judged(c01)

`r.VisBuffer.Occlusion.TwoPhase` 1(二相 = 既定)/ 0(単相)、`stats.Meshlet 100`、1 往復、数だけ(時間は取らない)。本書の旧版の CVar 名
(`Occlusion` と `TwoPhase` の間の `.` が抜けた綴り)は「不明なコマンド/変数」で無効だった(1 回目の run は捨て、正しい名前で再実行 = `ab_twophase2`。
本書の誤記は 2026-10-12 に修正済み)。

| main.phase1 | 二相 | 単相 | 差 |
|---|---|---|---|
| instances | 11,191 | 5,230 | −53% |
| slots | 2,039,317 | 1,487,548 | −27% |
| judged | 1,099,994 | 1,040,420 | **−59,574(−5.4%)** |
| leaves | 126,862 | 115,217 | −9.2% |
| 可視 clusters(tris) | 46,084(4,446,171) | 46,071(4,444,938) | ほぼ同じ |
| Masked / root(tris) | 8,091 / 793(44,232) | 8,091 / 793(44,232) | 同じ |

二相の main.phase2: 414 clusters(32,942 tris)、root 12。cascade0..3(両構成同じ): judged 14,895 / 52,232 / 149,638 / 258,409、
clusters 11,296 / 41,206 / 118,898 / 183,567。buckets: live 7 / masked 1 / twoSided 1(C2-a のバケット数ログ)。
→ インスタンス単位の遮蔽棄却が刈れる judged は −5.4% だけ(instances −53% / slots −27% に対して小さい)。

### 8.5 AsyncComputeBenchmark 3 構成(Sponza 1080p)

`DISABLED_VisBufferResolveAsyncOnOffInterleaved`、24 バケット、4 往復 × 24 フレーム = n 96。c0 = 全 off(ResolveAsync 0 + Shadow.Meshlet.Async 0)/
c1 = resolve のみ / c2 = 影カリングのみ。

| 構成 | 96 サンプル中央値(ms)Debug#1 / Debug#2 / Profile#1 | 最終フレーム単発 Debug#1: GPU 壁時計 / パス和(graphics + compute) | 同 Debug#2 | 同 Profile#1 |
|---|---|---|---|---|
| c0 | 24.466 / 24.462 / 24.340 | 5.120 / 5.085(5.085 + 0) | 5.125 / 5.095 | 5.109 / 5.079 |
| c1 | 5.656 / 13.444 / 24.098 | 4.669 / 4.891(4.603 + 0.288) | 5.155 / 4.956 | 4.706 / 4.935(4.640 + 0.295) |
| c2 | 4.893 / 4.900 / 4.859 | 4.800 / 4.653(4.534 + 0.119) | 4.879 / 4.736 | 4.860 / 4.715(4.594 + 0.122) |

- **中央値と単発値の矛盾の原因(第 3 段で確定、2026-10-12)**: 回収ずれではない。構成ごとの全サンプルを採取順に出すと、**描き始めてから
  3.5〜4.5 秒(最初の 1〜2 往復)はどの構成も 24〜26 ms、その後は全構成 4.7〜5.1 ms** で、往復順(c0→c1→c2→c0→c1→…)のどこで切り替わるかで
  c0 だけ・c1 は run 次第・c2 は出ない、になっていた(各窓の中では ±2% で安定。パス合計 = 壁時計、CPU フレーム間隔も同じ値 = GPU 律速)。
  遅い期間に遅いのは特定のパスだけ: `SsrClassify` 0.067 → 17 ms(×250)、`SsrResolve` / `SsrTemporal` ×20、`Passes.DeferredLighting` ×8、
  `TaaResolve` ×3、`ShadowCascade3` ×3、他は ×1.0(`r.SSR 0` だと遅い期間は 7 ms に縮むが残る)。nvidia-smi では P0 / 1935 MHz のまま、
  切り替わりの瞬間に GPU メモリ使用量が +128 MiB・電力が 95 → 165 W(2 run とも)。= 一時テクスチャのヒープ(SSR 交点 / 履歴、TAA 履歴、
  cascade 3 など)が最初の数秒はシステムメモリ側に置かれ OS が VRAM へ移した時点で速くなる、が一番整合する(PCIe 越しの書き 16 MB ≈ 17 ms、
  読み ≈ 0.6 ms)。どのヒープがどこにあるかは直接は観測していない(未確認)。
  **修正**: 計測の前に「定常化待ち」(全構成を 24 フレーム窓で巡回し、GPU 壁時計の積算 ≥ 10 秒 かつ 全構成で連続 2 窓の中央値が 3% 以内。
  上限 90 秒で警告)。往復ごとの中央値と、往復間 10% 超の変動の警告、全サンプルの昇順リストも出す。
  **修正後(Debug、同条件、3 run)**: c0 5.070 / 5.088 / 5.086、c1 4.668 / 4.684 / 4.689、c2 4.808 / 4.825 / 4.825 ms(往復ごとの中央値は ±0.02)。
  最終フレーム単発(5.08 / 4.69〜5.24 / 4.83〜5.24)と整合(c1 の単発 5.09〜5.24 は分布の外れ側 = 単発は当たり外れがある。採否は中央値で)。
  c1 −0.40 / c2 −0.26 ms(vs c0)。
- 単発値(Debug#1): c1 −0.45 / c2 −0.32 ms(vs c0)。
- 待ち点: c1 の batch2 は pos#20 `SsaoPrefilterDepths` の直前(alias T15。前段 1.777 ms = ShadowCascade*)、c2 の batch2 は pos#0 `ShadowCascade0`
  (B47 依存)= 重なり無し。
- **同じディスパッチの計測値が graphics キューと compute キューで 2〜4 倍違う**(Debug#2 の rg.json): `VisBufferResolve` 0.425 → 0.189 ms、
  影カリング Multi 13 パス 0.498 → 0.118 ms。**何を含む計測か(コードから、2026-10-12)**: タイムスタンプは `RenderGraph::ExecutePass`
  (`RenderGraph.cpp:2004-2093`)で「パス先頭(split 終了・レイアウト遷移・グローバルバリアの**前**)」と「パス末尾(executor と split 開始の後)」。
  連続するパスは末尾→次の先頭の間に何も無いので、1 パスの値 = 前のパスの末尾印からこのパスの末尾印まで = **このパス先頭のバリア
  (直前までの作業の完了待ち・キャッシュフラッシュ・RTV→UAV のレイアウト遷移)+ 本体**。キュー間の待ち(`WaitGpu`)は Submit の境界にあり
  どのパスにも入らない(壁時計には入る)。graphics 版の `VisBufferResolve` は VisBuffer 4 枚の RTV→UavCompute 遷移 + ラスタの完了待ちを含み
  (`asyncbench_debug_c0.rg.json` の P33 のバリア)、compute 版は同じ遷移が受け渡し前に graphics 側で済むので UAV バリア 1 つ分しか含まない
  (c1 の P33 は `textures: []`)。影カリング 13 パスも同様に、graphics では各パスの先頭で直前の graphics 作業を待つ。差 = バリアの費用で、
  ディスパッチ本体の実行時間の差ではない(タイムスタンプがパイプラインのどの位置で書かれるかは HW 依存 = 未確認。ただし全パスがバリアで
  区切られているので、連続する区間の和は経過時間と一致する)。
- **`RenderPipeline.md` §2-1-g の「Sponza −0.8 ms」の正体**: 重なりの利得ではなく「compute キュー上の計測値が短い分(リゾルブ −0.25、影カリング −0.38)
  + c1 だけ ≤0.29 ms の重なり」。単発値では c1 −0.45 / c2 −0.32 ms。

### 8.6 D-P0(1): cook 診断(greedy vs Spatial)

`MeshletCookedAssetAudit.DISABLED_DagLevelStatistics*`(Debug exe。上位 12 は 68 秒、全体は 262 秒。ページ化メッシュは対象外)。
上位 12 = 同一形状の対 5 組 + 単独 2(LOD0 177,637 / 164,213×2 / 141,986×2 / 96,878×2 / 88,240×2 / 88,232×2 / 77,447 三角形)、全体 = 非ページ化 2,470 メッシュ
(うち 992 が UV1 / 頂点カラー持ち)。**訂正(同日)**: 最初の数字は `ReadMeshAssetFile(RenderMeshData&)` が追加の頂点属性を複製しておらず、UV1 の継ぎ目を
守らない条件で cook し直していた(Codex レビューの指摘で修正)。以下は修正後(LOD0 と L1 の LOD 球は同じ。粗い段の根・持ち越しが増えた。
詳細な表は `MeshletCookQuality.md` §12.5)。

| 項目 | 上位 12: greedy | 上位 12: spatial | 全 2,470: greedy | 全 2,470: spatial |
|---|---|---|---|---|
| clusters 合計(LOD0 / root) | 24,671(11,597 / 73) | 27,044 = +9.6%(12,445 +7.3% / 148 +103%) | 186,493(86,800 / 4,729) | 218,696 = +17.3%(100,933 +16.3% / 4,994 +5.6%) |
| 三角形 合計 / 段数 | 2.833M / 10 段 | 2.833M / 11 段 | 20.05M / 11 段 | 20.07M / 11 段 |
| 停止理由(全段)tri-bound / vert-bound / partial | 79.8 / 11.3 / 8.9% | 72.3 / 6.8 / 21.0% | 69.2 / 18.4 / 12.4% | 52.9 / 11.6 / 35.5%(LOD0 partial 3.4% → 26.0%、tri/cl 116.0 → 99.8) |
| 簡約率 simp/in | L1〜L4 50〜53%、L5〜L7 56〜68%、L8〜L10 77〜94% | 同左(両者ほぼ同じ) | L1〜L4 50〜55%、L5〜L7 61〜78%、L8+ 88〜100% | 同左 |
| 持ち越し(stall グループ数) | L4 2 / L5 6 / L6 4 / L7 4 / L9 4(28.6%)/ L10 5(36.7%) | L3 2 / L4 4 / L6 12 / L7 8 / L8 12(38%)/ L9 10(33.5%)/ L10 8(49.6%)/ L11 8(62.8%) | L5 144 / L6 157 / L7 101(30.1%)/ L8 71(37.2%)/ L9 74(59.0%)/ L10 58(70.3%)/ L11 39(85.1%) | L6 148 / L7 121(28.6%)/ L8 134(55.2%)/ L9 80(61.9%) |
| 固定の出どころ(一意位置 %) | submesh 0.5 → 19〜32%(L8〜L9)、group border 8〜10%(L1〜L4)→ 減、seam Protect 5% → 52%(L8)→ 54〜94%(L9〜L10) | 同傾向(seam L8 57% → L9〜L11 83〜95%) | seam 10%(L1)→ 32%(L5)→ 59%(L8)→ 66〜81%(L9〜L11)、submesh 最大 11%(L6)、group border 6〜7% → 5〜7%(L6〜L8)→ 10〜19%(L9〜L11) | 同傾向(seam L8 62% → 70〜90%) |
| stepErr の内訳 | L1〜L5 simplify 87〜100%、L6〜L8 edge-capped 25〜54%、prune 4〜56% | L6〜L8 edge-capped 34〜59% | edge-capped 4.6%(L1)→ 15.3%(L4)→ 19〜37%(L5〜L8)、prune 21%(L6)、31〜51%(L8〜L10) | 同傾向 |
| LOD 球 r/child ≥ 2 | L1 23.2%(平均 1.73)、L2 2.3%、L3+ ≤3.3% | L1 34.5%(平均 1.93)、L2 6.4%、L3+ ≤1.6% | L1 16.3%(平均 1.58)、L2 1.0%、L3+ ≈0 | L1 27.7%(平均 1.80)、L2 2.9%、L3+ ≤3.4% |
| LOD 球 r/extent ≥ 2 | L3〜L8 9〜28%(L1 は <1 が 75%) | L3〜L8 15〜37%(L1 は <1 が 60%) | L3〜L5 11〜14% | L3〜L5 17〜20% |

要点:
- Spatial の +クラスタ(+9.6% / +17.3%)は**端数(partial)の増加**で、頂点律速はむしろ減る(11.3 → 6.8% / 18.4 → 11.6%)→ P1 の回復手は
  min_triangles / 併合側。頂点上限側の案 (c) は不要。
- 簡約は L1〜L4 で目標 50% を達成し、L5 以降で止まり始める(L8+ 77〜100%)。両者ほぼ同じ = Spatial は簡約率を変えていない。
- **深い段で簡約を止めているのは継ぎ目 Protect**(L8+ で固定位置の 5〜9 割。UV1 の継ぎ目も守る修正後は stall が増えた)。submesh 境界は
  上位 12 の L8〜L9 で 2〜3 割、全体では最大 11%、group border は上位 12 では深い段で減る。
- **LOD 球は Spatial で縮まない**(L1〜L2 はむしろ肥大。L3+ は両者 ≤3.4%)= Spatial の差分画素 −28% は球の縮小ではない(LOD 球肥大仮説は不成立)。
  −28% の出どころは簡約の質 / クラスタの形(未特定)。

### 8.7 見込みに対して確定したこと・未確定のこと

| 課題 | 確定 | 未確定 |
|---|---|---|
| A | c01 GPU 壁時計 −0.395 ms(見込み上限 −0.6 に対して)。待ち点は `DecalPrepare` pos#36。RenderChecks PASS。排他下では影カリング async は差なし。Sponza −0.8 の正体(§8.5) | PIX での重なりの目視。graphics / compute キュー間の計測値差の理由 |
| B | (未着手) | 段階 0 のベンチ(ドライバが 4 ディスパッチを重ねているか)。見込み −0.4〜−0.6 は未検証のまま |
| C1 | インスタンス単位の遮蔽で刈れる judged は −5.4%(可視インスタンス内の遮蔽された部分木は含まない)。LOD 球肥大仮説は不成立 | ノード遮蔽(C1-c)の上限、LOD 粗 / 細の配分 = C1-a (2) の理由カウンタ(未実装) |
| C2 | c01 のバケット数: live 7 / masked 1 / twoSided 1 | 空グループ単価(1.4〜6 ns)= PIX で個別計測(未実施) |
| D | P0(1): Spatial の +クラスタは端数、頂点律速は減る。深い段の停止は継ぎ目 Protect。LOD 球は縮まない。簡約率は L1〜L4 50% / L5 以降で停滞 | P0(2) 幾何 / 陰影の配分、P0(3) LOD0 の内容差。−28% の出どころ。P1 の採否(再 cook・交互 A/B 未) |

### 8.8 結果から変わる判断

- (a) **A は既定 1 を維持**(−0.40 ms、RenderChecks PASS)。排他(`CollectNode.cpp:234`)は影カリング async の A/B が差なしのため**維持・既定据え置き**
  (§6 の 11・12)。
- (b) **C1-c(ノード遮蔽)の見込み**: インスタンス単位の遮蔽で −5.4% = 小さい。ただしこの数字は「可視インスタンス内の遮蔽された部分木」を含まないので、
  ノード遮蔽の上限はこれでは決まらない(C1-a (2) の理由カウンタで決める)。LOD 球肥大仮説は不成立 → C1-b の優先度は C1-a の「LOD 粗」カウンタ次第のまま。
- (c) **D-P1**: 停止理由は端数(partial)が主で頂点律速ではない → 回復手は min_triangles / 併合側。§4 P1 の案 (c)(頂点上限側)は不要。LOD 球は
  Spatial で縮まないので −28% は簡約の質 / クラスタの形。
- (d) **D の深い段(L8+)の主因は継ぎ目 Protect の固定(5〜9 割)**。ユーザー決定(2026-10-12)で、P4(段数制限)ではなく継ぎ目と
  サブメッシュ境界を属性誤差で値段づけする設計(`MeshletBoundaryPricing.md` 段階 1・2)へ進む。§6 の 8 を更新。
- (e) **計測**: AsyncComputeBenchmark の中央値は、定常化待ちの修正後は採否に使える(§6 の 13)。
- (f) **`RenderPipeline.md` §2-1-g の「Sponza −0.8 ms」の記述は見直し対象**。ただし同書はユーザーの未コミット作業中のため編集していない(保留)。

## 9. 描画 CPU 第 1 段の結果(2026-10-13。c01 の CPU 側)

§0 の「c01 は CPU 律速」のうち Sim は World 型索引で 0.04 ms になった(`WorldTypeIndex.md`)。残る Render 位相(描画の CPU)を、
RT の消費者ゲート(`RayTracing.md` §1.1)・テクスチャストリーミングの見積もりの並列化(`VideoMemoryBudget.md` §8.7)・EndFrame の差分化
(`TemporalAntiAliasing.md` の表)で削った。区間の数え方は `RenderPhaseStats.md`。

条件: Profile(2026-10-13 のビルド)・Venice `PL_Venice` c01・1920x1080・cook V3(`Samples/Sandbox/Intermediate/Cooked`)・
`r.VisBuffer.LodPixelError` 既定 0.8・`r.Streaming.PoolSizeMB 512`・`stats.FramePhases 100` + `stats.RenderPhases 100`(`stats.Meshlet` なし)・
700 フレーム・最初の 2 区間を捨てる・3 構成を ABBA(新 → 旧 → gate0、次の往復は逆順)で 4 往復 = 構成ごとに 16 区間の中央値。
道具 `c01_ab.py`、出力 `E:/Temp/UeSceneComparison/all/perf_zen_x/cpu1_gate_est_ab`。計測中、他のアプリ(デスクトップ・ブラウザ等)が
GPU を 13〜24 % 使っていた(閉じられなかった)。

- **旧** = `r.RayTracing.ConsumerGate 0` + `r.Streaming.EstimateMode 0`(EndFrame は切り替え口が無いので新のまま。全件を写す版は同じ条件の
  一時計測で 0.32 ms = 旧の真の Render はこの表より約 0.3 ms 大きい。推定)
- **gate0** = `r.RayTracing.ConsumerGate 0` だけ(見積もりは新)
- **新** = 既定(ゲート 1・見積もり 1)

| 項目(ms・中央値) | 旧 | gate0 | 新 |
|---|---|---|---|
| フレーム(`[FramePhases]` の全項目の和) | 17.127 | 16.739 | **16.089** |
| Render(描画の CPU。待ちを除く) | 16.655 | 11.945 | **4.924** |
| RenderWait(GPU 待ち) | 0.181 | 4.547 | 10.864 |
| BeginFrame / Sim | 0.234 / 0.039 | 0.227 / 0.038 | 0.216 / 0.035 |
| `[GpuFrame]` GPU 壁時計 | 16.594 | 16.673 | **16.047** |
| PrepareScene | 6.739 | 6.755 | 0.003 |
| ⊃ RtCollect / RtTable / RtBlasSweep / RtSurfaceBake | 6.325 / 0.314 / 0.056 / 0.044 | 6.321 / 0.314 / 0.053 / 0.046 | 0 / 0 / 0 / 0 |
| StreamAccumulate | 5.417 | 0.665 | 0.605 |
| ViewBuild(⊃ CollectDrawParallel / CollectDrawSerial) | 3.375(2.926 / 0.175) | 3.400(2.965 / 0.179) | 3.430(2.958 / 0.222) |
| GraphRecord(⊃ RtBuildTlasRecord) | 0.601(0.287) | 0.605(0.284) | 0.407(0) |
| GraphSubmit / GraphCompile | 0.322 / 0.118 | 0.307 / 0.120 | 0.285 / 0.112 |
| StreamBeginFrame(BeginFrame 位相の中) / MeshEndFrame | 0.096 / 0.000 | 0.092 / 0.000 | 0.088 / 0.000 |

読み方:
- **旧は CPU 律速**(Render 16.66 ≥ GPU 16.59・RenderWait 0.18)→ **新は GPU 律速**(Render 4.92 < GPU 16.05・RenderWait 10.86)。
  フレームは **17.13 → 16.09 ms(−1.04 ms・−6.1%。run ごとの fps は旧 57.8〜58.7(4 run)→ 新 62.0〜62.2(外れ値の r3 を除く 3 run))**。
- Render の減り −11.73 ms の内訳: 見積もり −4.71 ms(旧 → gate0。StreamAccumulate 5.42 → 0.67)・ゲート −7.02 ms(gate0 → 新。PrepareScene
  6.75 → 0.003 と記録時の TLAS 0.28)。ただし旧の時点で GPU とほぼ釣り合っていたので、フレーム時間に出るのは GPU に下がる分だけ。
- **GPU もゲートで −0.63 ms**(gate0 16.67 → 新 16.05。単発ダンプでは `RayTracingSceneBuild` 0.61 ms と `RtSurfaceBake*` 0.06 ms が消える)。
  GPU 律速になったので、これがそのままフレームの差(gate0 16.74 → 新 16.09)。見積もりは GPU に効かない(旧 16.59 / gate0 16.67 = 誤差の内)。
- 外れ値: 新の最後の run(r3)だけ GPU 13.59 ms(他の 3 run は 16.04〜16.07)。単発ダンプでは `ShadowCascade1〜3` が −0.3〜−0.9 ms・
  `VisBufferRaster` −0.32 ms。原因は未特定(他のアプリの GPU 使用の変化か、ストリーミング・影の状態か)。16 区間中 12 区間は 16.0x ms で、
  中央値には効かない。
- 見積もりの旧(`EstimateMode 0`)は、ゲートを開いた構成では 5.42 ms(前段の計測 = ゲートを閉じた構成では 4.70 ms)。差の理由は未確認
  (見積もりは view ごとに `pipeline.Render` = PrepareScene の前に走る。RtCollect が全インスタンスを走査してキャッシュを入れ替える影響かは調べていない)。
- 残る描画 CPU 4.92 ms の最大は `CollectDrawParallel` 2.96 ms(DrawPacket の収集)。GPU 律速の間は CPU を減らしてもフレームは縮まない
  (RenderWait が増えるだけ)。次の利得は GPU 側(§2〜§4・影)か、GPU と CPU の並行化。
