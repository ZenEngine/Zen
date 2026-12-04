# GPU メモリのダンプと VRAM ビュー

VRAM の使い道を、人(エディタの Treemap)と AI(JSON のダンプ)が**同じデータ**で見るための仕組み。2026-10-08 実装。

## 1. 目的と範囲

- 何が VRAM を占めているかを、リソース単位・用途単位で一目で分かるようにする。
- RenderGraph のエイリアシングで「論理的には何 MB 確保したことになっているが、実際にはどれだけか」を分けて示す。
- AI がランタイムを外から操作して(`zen console exec` / `zen runtime run --at`)ダンプを取り、数値で判断できるようにする。
- 範囲外(後続): 持ち主(機能・資産)ごとの集計、「最後に使われたフレーム」(常駐リソース)、2 回のダンプの差分表示、Operations の専用 op。

## 2. 数字の定義(混ぜて読まない)

| 系統 | 意味 | 出どころ |
|---|---|---|
| OS の使用量・予算 | OS から見たこのプロセスの VRAM 使用量と予算。内訳に出ない分(スワップチェーン・PSO・ディスクリプタ等)も含む。**常駐量**(退避された分は含まない) | `rhi::VideoMemoryStatus` |
| 割当量 | リソースごとの確保サイズ。サブアロケートされたものはブロック内の区画 | `VideoMemoryBreakdown` の categories / textures / buffers |
| ブロック量 | 実際に作ったヒープ・ブロックの大きさ。割当量との差 = ブロック内の空き(断片化) | `VideoMemoryBreakdown::heaps`(JSON の `blocks`) |
| 一時リソース | RenderGraph のエイリアス用ヒープ。**ヒープの大きさ**(VRAM を占める量)/**そのフレームのピーク**(寿命を重ねて詰めた後に同時に生きていた量)/**論理サイズの合計**(エイリアシングが無かった場合の量。重なるので実メモリではない) | `RenderGraphResourcePool::CollectMemoryStats` |

- エイリアス用ヒープ上の Placed テクスチャは割当量に数えない(同じメモリを時分割するので二重計上になる)。ヒープの大きさだけを数える。
- RenderGraph の一時バッファはエイリアシングしない。一時リソースの `buffers` は RHI の `buffers` にも同じ名前で含まれる(足すと二重計上)。
- プールは使われないヒープを 64 フレームで破棄するが、使われているヒープは縮めない(最小 128 MB。`RenderGraphPool.h`)。
  ヒープの大きさとピークの差が「確保しているが使っていない量」。

## 3. データの流れと持ち主

```
RHI(バックエンドごと)        Device::CollectVideoMemoryBreakdown(UINT32_MAX) = 全件(D3D12 / Null が同じ関数を持つ)
RenderCore                    RenderGraphResourcePool::CollectMemoryStats(ヒープの大きさ・ピーク・置いたテクスチャ)
Renderer                      BuildGpuMemoryDumpJson(バックエンドに依らない JSON。ZnRenderer/Diagnostics/GpuMemoryDump.h)
                              RenderSystem::RequestGpuMemoryDump → EndRenderFrame で書く(コンソール gpu.memdump)
エディタ(ZenEditor.Diagnostics)  コンソールを送る → ファイルを待つ → 読む → 木を組む → Treemap を配置 → 描く
```

- RenderGraph の一時リソースのプールは **RenderSystem が持つ**(全窓・全ビューポートで 1 つ。device と同じ寿命)。
  描画側(`UiRenderer`)は毎フレームの RenderGraph にこれを渡すだけ。フレーム末(`EndFrame`)は `RenderSystem::EndRenderFrame` が進める。
- ダンプは要求だけ受け、`EndRenderFrame`(プールのフレーム末の直後)で書く = リソースの所有スレッドで集計し、
  一時ヒープのピークは書く直前に終わったフレームの値になる。
- 出力先は `ProjectSaved/GpuMemory/<ファイル名>`(ファイル名は英数字・`_` `-` `.` だけ。省略でタイムスタンプ名)。書いたパスはログに出る。

## 4. JSON の形式(`"format": "zen.gpu-memory"`, `"version": 2`)

形式を変えたら version を上げ、書き手(`GpuMemoryDump.cpp`)と読み手(`GpuMemoryDumpParser.cs`)を同時に直す。
版 2(2026-11-28)= `streaming.textures[]`・`capture`・`streaming` の設定と収束の欄を追加。エディタの読み手は版 1(保存済みの古いダンプ。
一覧なし)も読み、知らない欄は無視する。UE との比較ツール(`compare_memory.py`。`UeSceneComparison.md` §4.4)は版 2 以上だけを読む。
欄の名前にバックエンドの用語を使わない(D3D12 の既定プール = `general`、RT/深度/UAV 用のプール = `renderTarget`)。
`backend` は表示用で、読み手は値で分岐しない。

| 欄 | 中身 |
|---|---|
| `capturedAt` / `frameIndex` / `backend` | 取得時刻(ローカル)・描画フレーム番号・バックエンド名 |
| `capture` | 撮影条件。`views[]`(テクスチャの見積もりに使ったビュー 1 つずつ: `width`・`height` = 内部解像度、`outputWidth`・`outputHeight`、`cameraX/Y/Z`、`projectionScaleY` = 投影の縦の倍率、`orthographic`)・`changedCVars[]`(設定元が既定でない CVar の `name`・`value`・`setBy` = `config` / `userSettings` / `commandLine` / `console`。名前順)・`cvarWritesDeferred` |
| `os` | `budgetBytes` / `usageBytes` |
| `categories[]` | `id`(`readOnlyTexture` / `gpuWrittenTexture` / `buffer` / `uploadReadback` / `accelStruct` / `accelStructScratch`)・`label`・`allocatedBytes`・`count` |
| `blocks` | `general{Block,Allocated}Bytes`・`renderTarget{Block,Allocated}Bytes`・`uploadReadbackBlockBytes`・`aliasingHeap{Bytes,Count}`・`tileHeap{Bytes,Count}`・各種の件数 |
| `summary` | `accountedBytes`(ブロック量 + エイリアス用ヒープ + タイルヒープ)・`unaccountedBytes`(OS の使用量 − accounted。負なら 0)・mip を省いた場合の理論削減量 |
| `textures[]` | `name`・`category`・`sizeBytes`・`width`・`height`・`depthOrArraySize`・`mips`・`format`・`dimension`・`savingDropOneMipBytes`(大きい順・全件。予約テクスチャ = ストリーミングのタイルは含まない) |
| `buffers[]` | `name`・`category`・`sizeBytes`(加速構造を含む。大きい順・全件) |
| `transient` | `heaps[]`(`index`・`sizeBytes`・`peakUsedBytes`・`liveAllocations`・`idleFrames`)・`textures[]`(直近に終わったフレームの取得 1 回 = 1 件。`name`・`heapIndex`・`offsetBytes`・`sizeBytes`。重なるので合計 = 論理サイズ)・`placedTextureCache[]`(Placed テクスチャの見出しのキャッシュ。同じ場所・同じ desc なら別の論理リソースでも 1 件を共有し、未使用でも `framesUntilEviction` まで残る。`framesSinceUse` 付き。論理サイズの集計には使わない)・`buffers[]`・`framesUntilHeapRelease`・`framesUntilEviction` |
| `streaming` | テクスチャのストリーミング(`committedBytes`・`residentBytes`・`tileHeapBytes` …)。設定の今の値: `enabled`(false = 全 mip を求める)・`poolLimitBytes`(`r.Streaming.PoolSizeMB`。既定 1000 MB。0 = 上限なし = OS の VRAM 予算にだけ従う)・`budgetLimitedTextures` / `cachedBytes`(目標より細かく常駐している量。`keepCachedMips` が true ならキャッシュ、false なら追い出し待ち)・`keepCachedMips`・`budgetShortfallBytes`(上限に収めるために目標を粗くした数と、それで諦めた量。`VideoMemoryBudget.md` §8.2)・`forceTopMip`(-1 = 無効)。収束の指標(3 つとも 0 = 落ち着いている): `unsettledTextures`・`pendingTails`・`inFlightMips` |
| `streaming.textures[]` | ストリーミング中のテクスチャ 1 枚ずつ(今置いている量の大きい順・全件)。`name`・`width`・`height`・`mips`・`format`・`fullBytes`(全 mip を置いた場合)・`residentBytes`(今マップしているタイル。mip tail と転送中を含む)・`residentMip`(常駐している最も細かい mip)・`tailMip`(これ以上は常に常駐)・`demanded`(直近の見積もりで要求があったか)・`wantedMip`(要求の最も細かい mip。`tailMip` で頭打ち。`demanded` = false なら `tailMip`)・`wantedBytes`(`wantedMip` までだけ置いた場合)・`targetMip` / `targetBytes`(直近の決定の目標と、そこまでだけ置いた場合)・`requiredMip`(受け入れ済みの常駐要求が守る最も細かい mip。**要求があるときだけ欄がある**)・`assetId`(資産の identity。資産由来でなければ空文字列) |
| `streaming.textures[].requester` | `r.Streaming.TrackRequesters 1` のときだけ。そのテクスチャへ一番細かい要求を出したインスタンスと見積もりの入力: `meshAssetId`・`view`(`capture.views` の番号)・`subMesh`・`materialSlot`・`worldX/Y/Z`(箱の中心)・`boxSizeX/Y/Z`(ローカルの箱)・`maxScale`・`distance`(箱までの距離)・`uvDensity`(使った密度。0 = 不明)・`uvSetMask`(マテリアルが読む UV。1 = UV0・2 = UV1・4 = メッシュの UV でない)・`uvScale`(マテリアルが UV に掛けている倍率。要求の値はこれで割ってある)・`subMeshBox`(サブメッシュの箱で測ったか)・`pixelsPerUvUnit`・`inFrustum`・`occluded`(箱が Hi-Z に隠れている)・`requestCount`(要求を出したインスタンス × サブメッシュの数)・`inFrustumCount`(そのうち視錐台に掛かる数)。「なぜこの mip を要求しているか」を追うための欄(見積もりをもう 1 回逐次で回すので、調べるときだけ有効にする) |

- 量の読み方: `residentBytes − targetBytes` が正 = 追い出し待ち(待てば落ちる。収束していれば 0)、負 = 読み込み待ち。
  `targetBytes − wantedBytes` = 見積もりより多く持たせている分(常駐要求・ストリーミング無効・ForceTopMip)。落とすには要求側を変える。
- `assetId` の表記は `Guid::ToString`(上位 64 bit・下位 64 bit の順の 16 進を 8-4-4-4-12 で区切る)。エディタ・cooked のファイル名・CLI が使う
  表記(.NET の Guid)とは**並びが違う**。資産ファイル(`.znasset`)のヘッダは 0x10 に下位・0x18 に上位(リトルエンディアン)。
  名前(`Texture <GUID>`)は表示用で、読み手は名前を解析しない。
- `capture.views[]` は、その一覧の `wantedMip` を決めた見積もりと同じ世代(直近の決定の前のフレームに渡されたビュー)。見積もりは
  出力解像度の高さ・投影の倍率・距離を使う。視錐台の外・遮蔽されているインスタンスは 1 段粗く要求する(`VideoMemoryBudget.md` §8.5)。エディタではプレビューやサムネイルのビューも載る。
- `capture.changedCVars[]` は「設定された」CVar で、値が既定と同じでも載る(既定値との比較はしていない)。集めるのは要求の時点
  (ゲームスレッド)。sim と描画を重ねるモードで CVar の書き込みが繰り延べ中だったら `cvarWritesDeferred` = true(一覧が描いたフレームと
  ずれうる)。要求は排他して描画側へ渡す(`RenderSystem::RequestGpuMemoryDump` → `EndRenderFrame`)。
- 後続: `capture` と(未実装の)プロセスのメモリは、`MemoryProfiling.md` §6 のスナップショット(`context` / `process` の節)ができたら
  そちらへ移す。機能ごとの小計(書き手が機能名の欄を出す)・メッシュごとの量・最後に使われたフレームは未実装。

- `wantedMip` は CPU の見積もり(距離と画面の大きさ)で、ストリーマが目指す mip そのものではない。目標は見積もりに加えて、
  常駐要求が守る mip・ストリーミング無効・読めない mip で決まる。**`residentMip` が `wantedMip` より細かい = 落とせる、とは読めない**
  (常駐要求が守っている分を含む)。

- `streaming.textures[]` の `residentBytes` の合計 = `streaming.residentBytes` ≤ `blocks.tileHeapBytes`。バイト数はどれもタイル単位(64 KB)。
- ストリーミング中のテクスチャは最上位の `textures[]` には出ない(置き場がタイルヒープなので、両方に出すと二重になる)。
  ストリーミング対象外(通常のテクスチャ)は最上位の `textures[]` に全 mip の大きさで出る = 2 つの一覧を合わせると全テクスチャになる。
- 出どころは `TextureStreamer::CollectTextureInfos`。資産のパス・グループ・使用数は持たない(パスは読み手が `assetId` から引く。
  ストリーミング対象外の資産テクスチャとキューブは `assetId` を持たない = Venice で数枚・1 MB 未満)。

AI の使い方: `zen console exec "gpu.memdump <名前>"`(エディタ接続中)か `zen runtime run <Level> --at "<frame>:gpu.memdump <名前>"` →
`<Project>/Saved/GpuMemory/<名前>.json` を読む。

## 5. エディタの VRAM ビュー(Tools > GPU Memory)

- `ZenEditor.Diagnostics` のタブ窓。Capture = ランタイムへ `gpu.memdump` を送り、`Saved/GpuMemory/` に書かれるのを待って読む。
  Open = 保存済みのダンプ(AI が取ったものを含む)を開く。
- 木の形(面積 = バイト数):
  - ルート = max(OS の使用量, 確保した量の合計)
  - テクスチャ(読み取り専用 / RT・深度・UAV)・バッファ・Upload/Readback・加速構造 → 各リソース
  - RenderGraph の一時ヒープ → ヒープごとに「ピーク使用」と「未使用(確保しているが使っていない)」
  - ストリーミングのタイルヒープ → テクスチャごとの「今置いている量」と「タイルヒープの空き」(合計 = タイルヒープの大きさ。
    補足に寸法・形式・常駐 mip・要求 mip・全 mip の量。版 1 のダンプは一覧が無いので 1 つの矩形)
  - 個別内訳のない割当(ブロックごとに「割当量 − そのブロックに置かれる個別リソースの合計」。GPU の使用終了を待つ解放待ち・転送用チャンク等。用途別の集計と個別の一覧は同じ生存リソースから作るので、この差はブロック側でしか見えない。用途別の集計で補うと、予約テクスチャのマップ中タイル(用途別にだけ入る)がタイルヒープと二重になるので使わない)
  - ブロック内の空き(割当量とブロック量の差)
  - 内訳外(OS の使用量 − 確保した量)
  - 小さいリソースはグループの中で「その他(N 件)」にまとめる(読めない大きさの矩形を描かない)
- 配置は squarified treemap(`TreemapLayout`。純関数でテストする)。描画は `TreemapView`(Avalonia の Control、Render で矩形と文字)。
  クリックでその節へ入り、上の帯で戻る。乗せた矩形の名前・サイズ・割合を下の帯に出す。
- 一時ヒープの中の「論理サイズ」(置いたテクスチャの一覧)は面積にせず、選んだときの一覧に出す(重なっているので面積で表せない)。

## 6. クロスプラットフォームの方針

- RHI はバックエンドごとに同じ名前の関数を持つ(`CollectVideoMemoryBreakdown`)。新しいバックエンドは、同じ構造体を埋めれば
  ダンプ・ビューは無改造で動く。埋められない欄は 0 でよい(読み手は 0 を「不明」として表示する)。
- JSON はバックエンドの用語を持たない。エディタは JSON だけに依存し、RHI の型を参照しない。
- ファイルの場所はプロジェクトの Saved(`Paths::ProjectSavedDirectory` / `EditorPaths.SavedDir`)で決まり、固定パスを持たない。

## 7. テスト

- RenderCoreTests `RenderGraphTest.PoolMemoryStatsSeparateHeapSizePeakAndLogicalSize`: ピーク = 同時に生きた量、論理サイズの合計 ≥ ピーク、次のフレームへ持ち越さない。
- RendererTests `GpuMemoryDump.ListsNamedResourcesTransientHeapsAndTotals`: 実デバイスで名前付きリソースと一時テクスチャを作り、JSON を読み返す
  (全件であること = 一覧の合計と用途別の割当量が一致、一時ヒープのピーク、ブロック量 ≥ 割当量)。
- RendererTests `GpuMemoryDump.ListsStreamedTexturesWithFullAndResidentBytes`: 予約テクスチャが最上位の一覧に出ず `streaming.textures` に載る、
  作った直後は mip tail だけ・読み込むと今置いている量 = 全 mip の量。`TextureStreamerTest.CollectTextureInfosReportsFullAndResidentBytesPerTexture`:
  合計が統計と一致・大きい順。`CollectTextureInfosSeparatesWantedTargetAndRequired`: 見積もり・目標・常駐要求が別々に出る
  (追い出しの遅延中は常駐 > 目標、常駐要求があれば目標 > 見積もり)。`TextureStreamerEstimateTest.LastFrameViewsReportsTheEstimateInputs`: ビューの世代。
  `GpuMemoryDump.WritesCaptureConditionsAndStreamedTextureTargets`: 撮影条件と新しい欄の JSON(デバイス無しで動く)。
- ZenEditor.Tests `GpuMemory*`: 読み手(形式・版の検査)、木(合計・内訳外・その他へのまとめ・解放待ちがブロックの差で出る・予約テクスチャのタイルを二重に数えない)、配置(面積比・はみ出さない・重ならない)、VM(Capture / Open)。
