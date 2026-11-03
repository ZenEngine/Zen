# RenderGraph のキュー間の待ち点(WaitPoint)

状態: 実装・検証済(2026-10-12。`VeniceGpuGapPlan.md` §1 課題 A の修正 1〜6 + Codex 実装レビュー 3 巡で足した §2.1 の FrameOrder と
前グラフ待ち、§2.7 の DebugExecuteEvents。RenderCoreTests 78 / EngineTests 355 / RendererTests 648 PASS)。c01 の実測 −0.395 ms(同書 §8.2)は
FrameOrder を足す前の値で、足した後の再計測は未。本書が待ち点の契約の真実。
`RenderPipeline.md` §2-1-f(async compute の機構と実測)からの参照は未追加(別の未コミット変更があるため。次に同書を編集するときに
「待ちの位置は `RenderGraphQueueWaitPoints.md`」の 1 行を足す)。

## 1. 何が変わったか

旧: RenderGraph はキュー間の待ちを**バッチ単位**でしか持たなかった。`Batch::waitBatches` に積まれた待ちは Execute でバッチの
**先頭**(最初の `Submit` の前)に全部 `CommandQueue::WaitGpu` された。c01(Venice)では batch2(graphics 88 パス)が batch1
(compute のリゾルブ 6 パス)の出力を最初に触るのは pos#48 なのに、先頭で待つため pos#0〜47(≈ 12 ms)がリゾルブと**直列**になっていた。

新: **グラフィックスのバッチ**では待ちは「依存する最初のパスの**直前**」(= 待ち点)。バッチの提出は待ち点で分かれる(待ち点より前の区間を
`Submit` → `WaitGpu` → 続き)。**コンピュートのバッチは従来どおり先頭で待つ**(§2.1。前のフレームのグラフィックスの末尾との並走を防ぐ)。

## 2. 契約

### 2.1 待ち点の選び方

- `Batch::WaitPoint { passOffset, waitBatch, reasonKind, reasonResource }`。`passOffset` は `batch.passIndices` 内の位置
  (`RenderGraphPass::_batchOffset`。`BuildBatches` が振る)。「`passIndices[passOffset]` のパスの直前で `waitBatch` の完了を待つ」。
- `AddWaitEdge(batchIndex, waitOnBatchIndex, pass, reasonKind, reasonResource)` は呼ばれるたびに `waitBatches`(集合)を更新し、
  **同じ `waitBatch` への 2 回目以降は無視**する。`CompileBarriers` はパス昇順に走査するので、最初の呼び出し = 最小の `passOffset` =
  「そのバッチに最初に依存したパス」。
- 呼び出し元は 5 か所(全部 `CompileBarriers`): テクスチャの handoff / トランジェントテクスチャのエイリアス / テクスチャのクロスキュー依存 /
  バッファの handoff / バッファのクロスキュー依存。
- 待つのは `waitBatch` の **`syncPoint` = そのバッチの最後の `Submit` の値**(= バッチ全体の完了)。待ち先バッチは常に前方なので、
  バッチ順に提出すれば確定している。
- **待ち点を下げるのはグラフィックスのバッチだけ**。コンピュート(非グラフィックス)のバッチの待ち点は CVar 1 でも `passOffset = 0`
  (先頭)。理由 = フレームを跨ぐ順序: フレームの合流(Execute 末尾)は「グラフィックスがコンピュートを待つ」向きだけで、
  コンピュートが前のフレームのグラフィックスより後になるのは、このグラフのグラフィックスバッチへの待ちを介した間接的なものしか無い。
  待ち点を依存するパスまで下げると、それより前のコンピュートパス(例: `MeshletCountersClearMulti` / `VisBufferResolveBinClear`)が
  前のフレームのグラフィックスの末尾と並走する。プールの使い回し(同じ desc のバッファ・同じ範囲のトランジェント)は毎フレーム同じ
  割り当てになるので、前のフレームのグラフィックスがまだ読んでいる資源(例: 影のカリングの counters を読む影ビン / `MeshletStatsCount`)を
  先頭のクリアが上書きしうる(GPU がフレーム遅れのときだけ出る競合)。グラフィックスのバッチは同じキューの前のバッチが前のフレームの
  合流より後なので、待ち点を下げても前のフレームとは競合しない(同じグラフ内の並走は §4 の前提 = 宣言で守る)。
  コンピュート側で失う重なりは「依存の無い先頭のクリア」程度(c01 の利得 = graphics batch2 の待ちは影響なし)。
  テスト `AsyncComputeBatchWaitsAtHeadEvenIfFirstPassIsIndependent`。
- **コンピュートのバッチは、このグラフのグラフィックスバッチへの待ちを必ず 1 つ持つ**(`AnchorComputeBatchesToGraphics`。
  `CompileBarriers` の後、CVar に関係なく)。上の「先頭で待つ」は**存在する待ち**の位置を変えるだけで、宣言された依存
  (資源・handoff・範囲の重なるエイリアス)が 1 つも無いコンピュートバッチは待ちを持たず、前のフレームのグラフィックスの末尾と
  並走する(例: graphics キューのコンピュートパス G0 が A/K を UAV で書き A を解放 → compute C1 が A の穴に入らない大きい B を同じ
  ヒープの別範囲に取って書く → graphics G2 が B/K を読む。次のフレームの C1 が、前のフレームの G2 がまだ読んでいる B(毎フレーム同じ
  割り当て)を上書きする。G0 が Rtv 等のグラフィックス専用の状態で書いた場合はヒープの先行アクセスの和集合(`aliasingBefore`)が
  グラフィックス専用になり、B の discard 遷移が handoff(+ 待ち)になって穴は開かない = 穴が開くのは先行アクセスが全部コンピュートで
  扱える状態のとき)。
  旧(ヒープ単位の解放追跡)では A の解放が偶然この待ちを作っていた = 範囲単位への変更で消える退行(Codex レビュー 2026-10-12)。
  規則: 待ち先に(直接にも、待ち先のコンピュートバッチ経由でも)グラフィックスバッチが無いコンピュートバッチは、**直前の
  グラフィックスバッチ**を先頭で待つ(`WaitReasonKind::FrameOrder`、ダンプの reason は `frame-order`)。グラフィックスキューは
  in-order なので、このグラフのどれかのグラフィックスバッチの完了を待てば前のフレームのグラフィックス全部の完了を含む。
  実際のパイプラインのコンピュートバッチは全部グラフィックスの出力(VisBuffer・シーン深度・シーン色)を読むので、この規則で
  待ちが増えることは無い(RendererTests の構成で確認。未確認 = 全部のシーン)。テスト
  `AsyncComputeBatchWithoutGraphicsDependencyWaitsOnPrecedingGraphicsBatch`。
  **先頭にグラフィックスバッチが無い(コンピュートが batch0 の)グラフ**: このグラフの中には順序を付ける相手が無いので、
  `Batch::waitsPreviousGraphics` を立て、Execute がグラフィックスキューの**最後に提出した SyncPoint**(`CommandQueue::GetLastSubmittedFenceValue()`。
  この Execute の提出より前に取る = 前のフレーム・同じフレームの別グラフの末尾)を先頭で待つ。値 0(まだ何も提出していない)なら待たない。
  ダンプは `waitsPreviousGraphics: true`、提出列は `WaitGpu(batch0 ← 0xFFFF)`。旧実装にはこの待ちが無かった(同じ穴があった)。
  テスト `ComputeFirstBatchIsMarkedToWaitPreviousGraphics`(Compile)/ `RenderGraphCopyTest.ComputeFirstGraphWaitsForPreviousGraphicsSubmission`(Execute)。

### 2.2 エイリアスは範囲単位

- プール(`RenderGraphResourcePool`)は「今グラフで解放した範囲 `{heap, ページ範囲, queue, batch}`」の一覧(`_releasedRanges`)を持つ。
  `ReleaseTexture(…, releaseQueue, releaseBatchIndex)` がバッチ index 付きで積み、`ResetReleaseBatches()`(`Compile` 冒頭)で空に戻る。
- `AcquireTexture` は**割り当てとページ範囲が重なる解放だけ**をキューごとの最大バッチとして `TransientTexture::releaseBatch[2]` に返す。
  RenderGraph 側(`CompileBarriers` の Devirtualize)は従来どおり「別キューの releaseBatch があれば `AddWaitEdge`」。
- 旧(ヒープ単位)との差: 同じヒープの**別範囲**を解放しただけのバッチを待たない。c01 では旧だと最初の `ShadowCascade`(heap 0 の別範囲。
  `VeniceGpuGapPlan.md` の run では pos#23、`contrib_1_r1/run0_rg.json` では pos#15)の直前に待ち点が立ち、範囲単位では `DecalPrepare`
  (G-Buffer 法線の読み。同 pos#48 / pos#40)まで下がる。
- `aliasingBefore`(discard バリアの before)はヒープ単位の和集合のまま(保守的で安全。待ちの位置には関係しない)。
- ページ範囲で比べる根拠: 割り当てはページ(64 KB)単位で、ページが重ならなければバイト範囲も重ならない(アライメントの余白ぶんだけ保守的)。

### 2.3 Submit の分割と syncPoint

- Execute フェーズ 1(区間分割)は、並列記録の分割に加えて**待ち点の `passOffset` を必ず区間境界**にする(境界の集合を sort + unique)。
- フェーズ 3 はバッチの区間を順に溜め、区間の先頭に待ち点があれば「溜めた区間を `Submit` → その位置の待ち点を全部 `WaitGpu` → 続きを溜め直す」。
  **空の提出は作らない**(待ち点が先頭 = 従来どおり最初の `Submit` の前に待つだけ)。
- `batch.syncPoint` は**最後の `Submit` の値**。handoff バリアは最後の区間(= 最後の `Submit`)の末尾、エピローグの記録先も最後の区間の
  コンテキスト、プールの releaseBatch(バッチ index)は不変。合流判定(`computeJoinedByGraphics`)は従来どおり `waitBatches` を見る。
- 同一キュー内の順序は提出を分けても変わらない(in-order)。増えるのは待ち点 1 つにつきフェンスの Signal 1 回。

### 2.4 split バリアの降格

- `ResolveSplitBarrierConflicts` は従来の「begin と end の間にバリアを出すパスがある」に加えて、**`begin < 待ち点のパス ≤ end`** のペアを
  通常バリア(end パスで一括遷移)へ降格する。待ち点で提出(ExecuteCommandLists)が分かれるため、begin と end が別の提出に入る。
  D3D12 Enhanced Barriers の仕様では提出を跨ぐ split も許されるが、GBV の実挙動(同関数のコメント)に合わせて正しさへ倒す。
- 待ち点 == begin のパスは降格しない(begin はそのパスの実行後に出るので同じ提出に収まる)。
- CVar 0(全部先頭)では待ち点のパス = バッチ先頭 ≤ begin なので降格は起きない(従来と同じ)。

### 2.5 CVar

- `r.RenderGraph.WaitAtDependency`(`RenderGraph.cpp`。既定 1): 0 = バッチ先頭で全部待つ(従来)。`Compile` 冒頭で 1 回だけ読み
  `_waitAtDependency` に写す(`AddWaitEdge` と Execute で同じ値)。0 のとき `AddWaitEdge` は `passOffset = 0` を積む = Execute の経路は
  同じで、結果が従来と一致する。同一ビルドで交互 A/B するためのもの。1 でも効くのはグラフィックスのバッチだけ(§2.1)。
- CVar 0 と従来の差: エイリアスの待ち(§2.2)は CVar に関係なく範囲単位(従来のヒープ単位より待つバッチが減りうる。範囲が重ならない
  メモリは共有していないので安全)。コンピュートバッチの FrameOrder の待ち(§2.1)も CVar に関係なく張る(範囲単位で消えた待ちの代わり)。
- `r.RenderGraph.Debug.NoAliasing`(`RenderGraph.cpp`。既定 0。切り分け用): 1 = 一時テクスチャを最後の使用パスで解放せず、グラフの実行後
  (`ReleaseTransients`)まで持つ = グラフ内のエイリアスが起きない(§2.2 の解放範囲も積まれない)。2 = 1 に加え、最初の使用が読み取りの一時テクスチャ
  (未書き込みの内容を読む宣言)を警告ログに出す。グラフをまたぐ再利用(次のフレーム・別のグラフ)は残る。撮影の決定性の切り分けに使った
  (`MeshletCookQuality.md` §78.5: Sponza の 2 状態は消えず、最初の使用が読み取りの一時テクスチャは 0 件)。

### 2.6 ダンプ(`rendergraph.dump` / `ExportJson`)

```json
"gpuFrameMs": 20.1500,                     // profiler があるとき。RenderGraphProfiler::GetLatestGpuFrameMs()(graphics キューの先頭→末尾)
"queueSyncs": {
  "waitAtDependency": true,                // コンパイル時の CVar
  "batches": [
    {"id": "batch2", "queue": "Graphics", "passes": [...],
     "waitsOn": ["batch1"],                // 従来互換: 待つバッチの集合
     "waitPoints": [{"waitBatch": "batch1", "beforePass": "P73", "reason": "T7"}],
     "waitsPreviousGraphics": false}       // 先頭にグラフィックスが無いグラフのコンピュートバッチだけ true(§2.1)
  ]
}
```

`reason` = 根拠: 資源 id(`T7` / `B6`)、`handoff T5`(預けた遷移)、`alias T18 heap 0 offset 0 size 6225920`(取得したテクスチャと配置)、
`frame-order`(宣言された依存の無いコンピュートバッチの先頭の待ち。§2.1)。
`RenderGraphDebugSnapshot`(実機 UI)は `waitBatches` のまま(未変更)。

### 2.7 実行の観測(`RenderGraph::DebugExecuteEvents`)

Execute が発行した提出(`Submit`: バッチ index と提出したパスの区間 `[firstPassOffset, +passCount)`)と GPU 待ち(`WaitGpu`: 待つ側のバッチと
待ち先)の列を、直近の Execute についてテスト・診断用に残す(エピローグ・合流の提出 / 待ちは batchIndex = 0xFFFF)。Compile の結果
(`waitPoints`)だけでは Execute を「全部先頭で待つ」へ戻す退行を検出できないため(Codex レビュー 2026-10-12)、実機の提出列で
`Submit(前) → WaitGpu → Submit(後)` を確かめる。

## 3. テスト(`RenderCoreTests/Private/RenderGraphCompileTest.cpp`。Compile のみ・D3D12)

| テスト | 形 | 落ち方 |
|---|---|---|
| `AsyncComputeWaitIsPlacedBeforeFirstDependentPass` | graphics A → compute C → graphics B(独立)→ graphics D(C の出力を読む) | 待ち点を B の前に戻すと `beforePass` が B になり落ちる |
| `WaitAtDependencyOffWaitsAtBatchHead` | 同じグラフ・CVar 0 | 待ち点がバッチ先頭(B)でなければ落ちる |
| `AsyncComputeBatchWaitsAtHeadEvenIfFirstPassIsIndependent` | graphics A(X を書く)→ compute C0(独立)→ compute C1(X を読む)・CVar 1 | コンピュートのバッチの待ち点が先頭(C0)でなく C1 なら落ちる |
| `AliasOfDifferentRangeInSameHeapDoesNotAddWaitPoint` | compute が A/K を取り A を解放 → graphics が A より大きい B を取る(穴に入らない)→ K を読む | ヒープ単位の追跡だと B の取得パスに待ち点が立ち落ちる。配置の前提(重ならない)は aliases で確認 |
| `AliasOfOverlappingRangeWaitsBeforeAcquiringPass` | 同、B が A と同じ大きさ(穴に入る) | B の取得パスの直前に `alias` の待ち点が無ければ落ちる |
| `SplitBarrierSpanningWaitPointIsDemoted` | 本題: begin(G2)< 待ち点(G3)≤ end(G4)/ 対照: 待ち点が end より後 / 境界: 待ち点 == end(G4 が Y も読む)/ 待ち点 == begin(G2 が Y も読む) | 本題と「== end」で begin/end が残れば落ちる。対照と「== begin」で降格されれば落ちる(条件を `< end` / `≤ begin` に壊すと落ちる) |
| `AsyncComputeBatchWithoutGraphicsDependencyWaitsOnPrecedingGraphicsBatch` | graphics G0(A/K を書き A を解放)→ compute C1(A の穴に入らない B を同じヒープの別範囲に取る)→ graphics G2(B/K を読む) | C1 のバッチに `frame-order` の待ち点(G0 のバッチ・先頭)が無ければ落ちる。配置の前提(重ならない)は aliases で確認 |
| `ComputeFirstBatchIsMarkedToWaitPreviousGraphics` | コンピュートだけのグラフ / グラフィックスが先頭のグラフ | 前者の batch0 に `waitsPreviousGraphics` が無ければ落ちる。後者のどのバッチかに付けば落ちる |
| `RenderGraphCopyTest.ComputeFirstGraphWaitsForPreviousGraphicsSubmission`(実資源・Execute) | コンピュートだけのグラフ(グラフィックスの提出が先にある) | 提出列が `WaitGpu(b0 ← 0xFFFF) → Submit(b0)` でなければ落ちる |
| `RenderGraphCopyTest.WaitPointSplitsSubmissionBeforeFirstDependentPass`(実資源・Execute) | graphics A(コピー)→ compute C(A の出力をコピー)→ graphics B(独立コピー)→ graphics D(C の出力をコピー)。CVar 1 / 0 | `DebugExecuteEvents` が CVar 1 で `Submit(b2 [0,+1)) → WaitGpu(b2 ← b1) → Submit(b2 [1,+1))`、CVar 0 で `WaitGpu → Submit(b2 [0,+2))` でなければ落ちる(Execute を先頭待ちへ戻すと落ちる)。内容(赤・緑)も比べる |

既存の `AsyncComputeReadAfterGraphicsWriteAddsQueueWait` / `AliasAcrossQueuesAddsWaitEdge` / `AsyncComputeReadOfDepthExcludesDirectOnlyReadAccess`
は `waitsOn` 互換で通る。Execute の実順序(実資源)は上の `RenderGraphCopyTest` と RendererTests 側(`AsyncComputePipelineTest` / `MeshletVisBufferGbvTest`)。

## 4. 前提と監査(c01・2026-10-12)

待ち点を後ろへ下げるのは「待ち点より前のパスが、待つバッチの資源に**宣言なしで**触らない」ことが前提(先頭の待ちが宣言漏れを隠していた
可能性)。`VeniceGpuGapPlan.md` §1 修正 7 の監査結果:

- batch1(`VisBufferResolveBin*` + `VisBufferResolve`)が触る資源: `MaterialSystemBuffer`(B6・読み)/ `MeshletVisibleList`(読み)/
  リゾルブの作業バッファ 6 本(batch1 内で閉じる)/ `VisBuffer`・`VisBufferPreLegacyDepth`(読み)/ G-Buffer 4 枚(UAV 書き)。
  bindless で直読みするもの: GpuScene の `MeshletSceneInstances` / `Meshes` / `SlotTable`、`MeshStreamingPool`、`MeshletSceneFoliageWind`、
  露出状態、地形の合成地表(`extraReads` で宣言)。
- batch2 の待ち点より前(c01 では SDSM・GPU フィット・影 4 ビューの一括カリング・影ビン・stats・ShadowCascade ×4)の**宣言された**書き先は
  `SdsmDepthMinMax` / `ShadowCascadeFit`(import)と、ビューごとのトランジェント(`*Mv` / `MeshletShadowBin*` / `MeshletStats` / `ShadowCascade`)だけ。
  batch1 の資源・GpuScene 配列・ストリーミングのプールには宣言された書きが無い。
- **宣言なしの書き**: これらのパスの UAV index は全部 `registry.GetUavIndex(宣言トークン)` から来る(`MeshletCullPass.cpp` の Multi 系・階層走査・
  bit の詰め、`MeshletShadowPass.cpp` のビン、`MeshletStats.cpp`、`CascadedShadowRenderer.cpp` の SDSM / フィット)。例外は
  `pageStampUav`(ストリーミングの要求の印)だが、マルチビューは `useListUav = 0xFFFFFFFF` で `EmitStreamingFeedback` が先頭で return する
  (`MeshletCull.slang:211`)= 書かない。`MeshletStatsReadback` の readback バッファはグラフ外(SideEffect)だが batch1 は読まない。
- トランジェントテクスチャの配置: 待ち点より前に取られるのは `ShadowCascade`(heap 0 の 70 MB 以降・heap 1)で、batch1 が解放した
  `VisBuffer`(heap 0 の 0〜8.8 MB)/ `VisBufferPreLegacyDepth`(17.7〜26.5 MB)とは重ならない = 範囲単位でエイリアスの待ち点は立たない。
  重なるのは `SsaoWorkingDepth` / `SsaoEdges`(待ち点 `DecalPrepare` より後)。
- 結論: c01 の構成では待ち点を `DecalPrepare` まで下げても宣言漏れの経路は見つからなかった(ダンプ `contrib_1_r1/run0_rg.json` と上記ソースの照合。
  階層カリング v4 の構成は同じ宣言経路なので同じ結論だが、そのダンプでの再照合は未実施)。

## 5. 残り(本書の範囲外)

- 排他 `r.Shadow.Meshlet.Async` × `r.VisBuffer.ResolveAsync`(`CollectNode.cpp`)は維持。両立は `VeniceGpuGapPlan.md` §5 #0 の数字を見てから。
- `AsyncComputeBenchmark` の 3 構成化と reset 修正(同 §1 計測)。
- 実測(c01 で `r.RenderGraph.WaitAtDependency 0/1` を交互・GPU 壁時計の中央値、PIX で batch1 が ShadowCascade* と重なることの目視)。
