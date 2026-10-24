# 描画フレームの文脈型と Output 段の整理

作成: 2026-09-22。状態: **§3 手順 1(旧 `RenderGraphBlackboard` 削除)・手順 2(`OutputNode` 分割)・§5 手順 1〜6(契約修正+公開面の凍結 / 状態の寿命 / 診断 / 定型削減 / 改名)実装済(2026-09-22)。残 = §2-2(3 段コピー解消)のみ**。以下の本文は設計時の記述で、型名は改名前(§2-1 の「今」列)のまま。
手順 2 の実装は §2-4 から次の点で確定させた(§4 の未決の回答): `Upscale` は独立ノード / `EditorOverlay` は **2 ノード**
(`SceneOverlay` = 深度を読む群・Main のみ、`EditorHud` = HUD 群・全分岐)/ `OutputResolutionProduct` の印は置かない(位相順で足りる)。
`ViewportContext → Viewport` の改名は**やらない**(手順 3 からも外す)。
対象は「1 フレームの描画に関わる型の名前と寿命」「ノード間の値の置き場」「`OutputNode` の分割」の 3 つ。機能は増やさない。

## 1. 今の姿と、何が分かりにくいか

### 1-1. 文脈型が 4 段あり、名前が寿命を表していない

| 型 | 層 | 寿命 | 中身(実際のメンバ) |
|---|---|---|---|
| `ViewportContext` | Engine | 窓と同じ(永続) | 寸法、`CameraState*`(client 所有)、scene、`RenderViewSettings`、`ViewHistory`(prev 行列・epoch)、`RenderInput` |
| `RenderInput` | Engine | 1 フレーム(同期点で確定) | camera / scene / frameCount / time / settings の**値コピー** |
| `RenderView` | RenderCore | 1 描画(`ViewportRenderer` のローカル) | 行列・ジッタ・GPU 定数アドレス・寸法・settings のコピー・draw list・PP Snapshot へのポインタ |
| `RenderPipelineContext` | Renderer | 1 描画(`Render` 1 回) | graph・scene・`RenderView&`・`RenderViewState&`・分岐・寸法の転記・成果ストア |

段が 4 つあること自体は UE(`FViewport → FSceneViewInitOptions → FSceneView → FViewInfo`)と同じで、寿命が違うので必要。
問題は次の 3 点。

- **名前**: `ViewportContext`(永続)と `RenderPipelineContext`(1 描画)が同じ「Context」。`RenderViewSettings`(構成・永続)/
  `RenderViewState`(履歴・永続)/ `RenderView`(1 描画)が同じ接頭辞で寿命がばらばら。`RenderInput` は中身(確定した視点)を表していない。
- **3 段コピー**: `RenderViewSettings`・`frameCount/frameIndex`・`timeSeconds` が `ViewportContext → RenderInput → RenderView` と 3 回コピーされる。
  同期点の 1 回目は契約上必要(描画中に生状態を読まない)だが、2 回目は「確定値をポインタで指す」で足りる。
- **履歴が 2 箇所**: 前フレーム行列と epoch は `ViewportContext::ViewHistory`(Engine)、テンポラルの履歴テクスチャと露出適応は
  `RenderViewState`(Renderer)。どちらも「この viewport の前フレームの状態」で、分かれている理由は層(Engine が GPU 資源を持てない)だけ。

### 1-2. 成果ストアが 2 つある

`RenderGraphBlackboard`(RenderCore。`StringId` キー・64B・検証なし)は**製品コードから未使用**(呼び出しは Tests のみ)。
後継の `RenderPipelineProductStore`(Renderer。タグ型キー・Describe 宣言の compile 検証・固定 slot arena・Requires 不足ノードの自動スキップ)が
113 箇所で使われている。旧 Blackboard は消し忘れ。「Product」は Zen の造語で、UE `FRDGBlackboard` / Unity `ContextContainer` と同じものだと名前から読めない。

### 1-3. `OutputNode` が 4 つの責務を抱えている

`Renderer/Private/Pipeline/Nodes/OutputNode.{h,cpp}`(343 行)の中身:

| 責務 | 中身 | 本来の性質 |
|---|---|---|
| 解像度フォールバック | `ResamplePass`(内部 → 出力解像度。アップスケーラ不在時) | アップスケール段の 1 実装 |
| 色の仕上げ | 露出解決(`ResolveExposure`)→ `AutoExposurePass` → `TonemapPass` → `FxaaPass` | ポストプロセスの末尾 |
| エディタオーバーレイ | Grid / EditorIcon / MeshStats / DebugDraw / SelectionOutline / Gizmo / ViewAxes / HistoryDebug の 8 パス | エディタ専用。ゲーム view では全部無い |
| 他分岐へのサービス | 能力 `IOutputServices`: `ResolveExposure` / `AddReplacementOverlayPasses` / `HasSelectionOutline` / `HasEditorIcons` を DebugView / Wireframe / Collect が引く | 「Output が持っているから他が借りに来る」構造。分岐ごとにオーバーレイの部分集合を手で選んでいる |

分かりにくさの本体は 4 つ目で、`DebugView` 分岐が露出を欲しいのは「露出が Output の中にある」からで、`Collect` が `HasEditorIcons()` を
聞くのは「アイコンパスの有無が Output の生成条件に埋まっている」から。責務を分ければ能力そのものが不要になる。

## 2. 設計

### 2-1. 名前(寿命が読めるように)

| 今 | 後 | 理由 |
|---|---|---|
| `RenderInput` | **`CapturedView`**(`ViewportContext::CaptureView()` / `GetCapturedView()`) | 「同期点で確定した視点の値コピー」。Bevy `ExtractedView`、UE `FSceneViewInitOptions` にあたる。`Snapshot` はスクショと紛れるので使わない |
| `ViewportContext` | **`Viewport`**(現 `Viewport`(寸法)は `ViewportRect` へ) | 「窓」そのもの。Context ではない |
| `RenderPipelineContext` | **`RenderFrame`** | 1 描画の文脈。`ctx.view` / `ctx.graph` の呼び出し側は `frame.view` になる |
| `RenderViewState` | **`ViewportHistory`** | 中身は履歴テクスチャ・露出適応・PP 基底/解決結果 = viewport ごとに前フレームから持ち越す状態 |
| `ViewportContext::ViewHistory` | `ViewportHistory` へ統合(prev 行列・epoch を移す) | 「前フレームの状態」を 1 箇所に。Engine 側には `epoch` の進め口(`InvalidateTemporalHistory`)だけ残す |
| `RenderViewSettings` | そのまま | 構成(永続)なので Settings で正しい |
| `RenderView` | そのまま | O3DE `RPI::View` / Bevy `ExtractedView` と同じ位置(RenderCore、feature が draw packet を積む相手) |
| `RenderPipelineProductStore` | **`RenderPipelineBlackboard`**(当初案は旧 `RenderGraphBlackboard` の名を引き継ぐだったが、RenderGraph は所有もアクセスもしないので修飾語をパイプラインに変えた。2026-09-22) | 役割 = Blackboard(UE / Unity と同じ語)。修飾語 = 所有者 |

改名は機械的(参照は `RenderInput` 8 箇所、`RenderPipelineContext` は全ノード)。一括置換で 1 コミット。

### 2-2. 3 段コピーの解消

`RenderView` が `RenderViewSettings` / frameIndex / time を**値で持たず**、`const CapturedView*` を指す。

```cpp
class RenderView {
    void SetCaptured(const CapturedView* captured);     // ViewportRenderer が同期点の確定値を渡す
    const RenderViewSettings& Settings() const;         // captured->settings(未設定 = 静的既定)
    uint64_t FrameIndex() const; double TimeSeconds() const;
    ...
};
```

- `SetSettings(const RenderViewSettings&)` は残す(RenderView を直接組むテスト / gizmo / 配置 / 地形ブラシの 24 箇所のため)。
  内部は「自前の settings に代入して `captured=null`」= 今と同じ。`SetCaptured` を呼んだ view は自前の値を使わない。
- PP Snapshot のポインタ(`SetPostProcess`)と同じ形になる。RenderCore は `CapturedView` を**前方宣言**だけで持ちたいが、
  `CapturedView` は Engine の型(`CameraState` / `RenderScene*` を含む)。RenderCore から見えるのは `RenderViewSettings` + frame + time の部分だけなので、
  その部分を RenderCore の小さな struct **`ViewFrameInputs { RenderViewSettings settings; uint64_t frameIndex; double timeSeconds; }`** に切り、
  `CapturedView` がそれをメンバに持ち、`RenderView` はそのメンバを指す。
- `RenderPipelineContext` の `width/height/outputWidth/outputHeight` は `view.Width()` 等の転記なので削除し、呼び出し側(22 箇所)は `frame.view.Width()` を読む。

### 2-3. 旧 Blackboard の削除と ProductStore の位置

1. `RenderGraphBlackboard.h` / `RenderGraph::_blackboard` / `Blackboard()` / そのテストを削除(製品コードの利用 0)。
2. `RenderPipelineProductStore` を `RenderPipelineBlackboard` に改名。**置き場所は Renderer のまま**(宣言検証 `BeginNode` が `RenderPipelineNodeDeclaration` に依存する)。
   → 同日追記: 器(配置 + 型指紋 + 存在 = Unity の ContextContainer 相当)を **RenderCore `TypedSlotStore` / `TypedSlotLayout`** に分離し、
   `RenderPipelineBlackboard` はそれを内包して宣言との突き合わせと生成相だけを足す形にした(RenderCore に「検査なしの弱い黒板」を
   もう 1 つ置くのではなく、検査付き黒板が汎用の器を使う)。ノード側 API(`ctx.Read<T>` 等)は不変。
   タグ型 + `kName` のキーはそのまま(型キーへの変更は別件)。

### 2-4. `OutputNode` の分割

能力 `IOutputServices` を廃止し、4 つのノードにする。分岐間の共有は「成果(Product)」と「同じノードを全分岐で走らせる」で表す。

| ノード | 位相 / 分岐 | 中身 | 成果 |
|---|---|---|---|
| **`Upscale`** | `AfterPostProcess, 100`(XeSS の後)/ Main | `UpscaledColorProduct` が無く内部 ≠ 出力なら `ResamplePass`(色 + 深度)。あれば深度だけ | `Modifies<SceneColor>` `Modifies<SceneDepth>` `Produces<OutputResolutionProduct>`(以後は出力解像度、の印) |
| **`Exposure`** | `BeforeOutput, 0` / **Main + DebugView** | `PostProcessOf(view).Get<ExposureParams>()` と `AutoExposureParams` から Manual / Auto を解き、Auto なら `AutoExposurePass` を積む | `Produces<ExposureProduct>{ float manualExposure; RGBufferHandle autoState; }`(今の `IOutputServices::ExposureResolution` と同じ中身) |
| **`Tonemap`** | `BeforeOutput, 10` / Main | `Requires<ExposureProduct>`。`TonemapPass` → `FxaaPass`(`EffectiveAaMode == Fxaa` のとき) | `Produces<FinalColorProduct>`(LDR) |
| **`EditorOverlay`** | `AfterOutput, 0` / **All** | Grid / EditorIcon / MeshStats / DebugDraw / SelectionOutline / Gizmo / ViewAxes / HistoryDebug。`RenderPipelineDesc.editorOverlays == false` なら Recipe が Disable(ノード自体を積まない) | `Modifies<FinalColorProduct>` `Optional<SceneDepthProduct>` |

- `DebugViewNode` は `ResolveExposure()` を呼ぶ代わりに `Read<ExposureProduct>()`(Exposure ノードが DebugView 分岐でも走る)。
- `DebugView` / `Wireframe` の `AddReplacementOverlayPasses()` は不要になる: `EditorOverlay` が全分岐で `FinalColor` の後に走る。
  「置き換え表示では深度を読むオーバーレイ(Grid / Icon / DebugDraw)を積まない」規則は、`EditorOverlay` が `frame.branch != Main` のときそれらを飛ばす
  (今 `AddReplacementOverlayPasses` が選んでいる部分集合と同じ。理由も同じ = 深度 SRV の Read が可視化モードの参照カウントカリングを壊す)。
- `Collect` の `HasSelectionOutline()` / `HasEditorIcons()` は `frame.pipeline.Settings().editorOverlays`(`RenderPipelineDesc`。生成条件はもともとこれ)を見る。
  Recipe で `EditorOverlay` を Disable した場合との整合は、compile 時に「`EditorOverlay` が無ければ `Collect` に `editorOverlays=false` 相当を伝える」のではなく、
  **Desc を真実にする**(Disable は Desc に従う派生。ゲーム view の Recipe が `editorOverlays=false` で `EditorOverlay` を外す)。
- `OutputNode::Tonemap()` / `AutoExposure()` アクセサ(未使用)は消える。
- `IOutputServices` / `RenderPipelineCapabilities.h` のその項目を削除。能力機構自体は残す(他の能力があれば)。

分割後の既定 Recipe の末尾: `… Taa, PostProcess, [XessUpscaler], Upscale, DebugView, Exposure, Tonemap, EditorOverlay`。
`Output` という id は無くなるので、Recipe / sealed 判定 / テスト(`RenderPipelineNodeTest` 等)の id 参照を更新する。

### 2-5. `ViewportHistory` への統合(prev 行列・epoch)

- `ViewportContext::ViewHistory` の `prevViewProj / prevInvViewProj / prevJitter / valid / epoch` を `ViewportHistory`(旧 `RenderViewState`)へ移す。
- `ViewportRenderer` が毎フレーム「今フレームの unjittered viewProj を history へ保存」しているのは今と同じ場所(RenderIntegration)。
- Engine 側に残すのは `Viewport::InvalidateTemporalHistory()`(epoch を進める要求)だけ。実体は RenderIntegration が同期点で `ViewportHistory.epoch` へ写す。
  → Engine は履歴を持たなくなり、「履歴 = 描画側の状態」で統一される。
- 利用箇所は 6 ファイル(`ViewHistory` の参照)。

## 3. 順番と検証

| 順 | 作業 | 独立性 | 検証 |
|---|---|---|---|
| 1 | 旧 `RenderPipelineBlackboard` 削除 — **済**(`RenderPipelineBlackboard.h` / `RenderGraph::Blackboard()` / `_blackboard` / `RenderGraphBlackboardTest.cpp` を削除。残していた version-less テストは `RenderGraphVersionlessTest.cpp` へ。RenderCoreTests 56/56 PASS) | 完全に独立・最小 | ビルド + RenderCoreTests |
| 2 | `OutputNode` 分割(§2-4)— **済**。実装: `Upscale`(AfterPostProcess+100 / Main。SceneColor+SceneDepth を Modifies)/ `Exposure`(+150 / Main+DebugView。`ExposureProduct`)/ `DebugView` は +200 へ / `Tonemap`(BeforeOutput+10 / Main。FinalColor)/ `SceneOverlay`(AfterOutput+0 / **Main 明示**。Grid・EditorIcon・DebugDraw・HistoryDebug)/ `EditorHud`(AfterOutput+10 / All。SelectionOutline・MeshStats・Gizmo・ViewAxes。editorOverlays=false の Recipe は積まない)。`IOutputServices` 削除、Collect は `Settings().editorOverlays` を読む。XeSS は `InsertBefore("Upscale")`。標準 29 ノード。意図的な差: HistoryDebug の蓄積が HUD(ギズモ/軸ナビ)より前になった(HUD が残像に巻き込まれない)、DebugView 分岐でも Auto 露出の適応が毎フレーム進む(旧: 露出を使うモードのみ) | 独立。ノード追加/削除と id 更新 | RenderPipelineNodeTest / RenderPipelineBranch / XessUpscaler 全 PASS(2026-09-22)。実機目視は未 |
| 3 | 改名(§2-1)+ `ProductStore → RenderPipelineBlackboard` | 機械的。2 の後にやると新ノードも一緒に直る | 全体ビルド |
| 4 | 3 段コピー解消(§2-2)+ `ViewportHistory` 統合(§2-5) | 3 の後 | RenderIntegrationTests / EditorRuntime / 実機(サムネイル・プレビュー・4 分割) |

2 が最も価値が高く、かつ最もリスクがある(分岐の画像が変わり得る)ので、1 → 2 の順で先に通し、名前の一括置換(3)は差分が読みやすいように単独のコミットにする。

## 5. 10 年保守に向けた順序(2026-09-22 合意。レビュー指摘を反映)

分割(§3-2)の後は **契約修正 → 差し替え単位の確定 → 状態の寿命 → 診断と回帰 → 定型削減 → 改名** の順で進める。改名(§3-3)は最後
(1〜4 で型の中身と責務が動くので、先に名前を決めると二度改名になる)。

| 順 | 作業 | 状態 |
|---|---|---|
| 1 | **契約修正 + 公開面の凍結** — `OutputColorProduct{color, depth}`(Upscale が必ず Produces。SceneColor/SceneDepth は内部解像度のまま)/ XeSS は `UpscaledColor{color}` を Produces し SceneColor を触らない / FXAA を独立ノード `Fxaa` にし luma を RGB から自前計算(Tonemap の差し替え範囲から外す)/ Exposure は両分岐とも内部解像度の SceneColor を測光(Upscale の前)/ Recipe の anchor 不在 = 検証エラー / 公開 id 表と契約を RenderPipeline.md §2-1-b に明記 / cooked 依存テストの探索を exe 相対に統一(TestPaths.h) | **済**(2026-09-22)。検証 = RenderPipelineNodeTest(Disable 表・anchor・Tonemap 差し替えで Fxaa 残存)/ RenderPipelineOutputResolutionTest(内部≠出力・内部=出力・DebugView で最終画像の実寸と違反 0)/ XessUpscaler / FullPipelineStability |
| 2 | 差し替え単位の確定 — 公開 id 以外を内部扱いに / 各差し替え点の入出力契約を成果で書く | **済**(1 と同時。公開 id 表 = RenderPipeline.md §2-1-b。Upscale の Replace は `PassthroughUpscaleNode` で検証) |
| 3 | 状態の寿命 — シーン / ビュー履歴 / フレーム / デバイス共有 / ノード所有 の分類と所有者・捨てる契機を RenderPipeline.md §2-1-c に明記。XeSS 固有状態はプラグイン所有のまま `TemporalEpoch` の変化でリセット(旧: view 切替/リサイズ/フレーム飛びだけで、カメラカットを見ていなかった)。§2-5 の「`ViewportHistory` へ統合」は**やらない**(共通なのは識別と通知だけ) | **済**(2026-09-22)。テスト = `ViewStateSurvivesPipelineRebuild` / XeSS の frame 2 epoch リセット / 既存 HistoryTextureTest・AutoExposureTest |
| 4 | 診断と回帰 — `renderpipeline.dump [viewportId]`(RenderPipeline::DescribePlan: 分岐ごとの実行順と理由・宣言・検証落ち・成果配置・直近 Render の分岐と飛ばしたノード)。回帰 = 内部≠出力 / Tonemap 交換 / 表示モード切替(RenderPipelineBranch) / カメラカット(XeSS epoch・AutoExposureTest) | **済**(2026-09-22)。ImGui パネル化は未(ログで足りるうちはやらない) |
| 5 | 定型削減 — `RenderPipelineNodeRegistry::Register<T>() / RegisterIfAbsent<T>(sealed)`(kNodeId / factory / Describe を型から取る)。DefaultRenderPipelineNodes.cpp は 1 行/ノード。Pass に Describe を持たせる案は不採用 | **済**(2026-09-22) |
| 6 | 改名(§2-1)— `RenderInput→CapturedView`(`CaptureView/GetCapturedView/IsCapturedViewCurrent`)/ `RenderPipelineContext→RenderFrame`(Pipeline/RenderFrame.h)/ `RenderViewState→ViewportHistory`(ViewportHistory.h/.cpp)/ `RenderPipelineProductStore→RenderPipelineBlackboard`(置き場所は Renderer のまま)。`ViewportContext` は据え置き。§2-2(3 段コピー解消)は未・§2-5 は 3 の結論で不要 | **改名は済**(2026-09-22。101 ファイル・機械置換・単独コミット向け)。§2-2 は未 |

## 4. 決めたこと(2026-09-22。旧「決めていないこと」)

- `ViewportContext` → `Viewport` の改名は**やらない**(現 `Viewport` 構造体の玉突きが割に合わない)。手順 3 の改名表からも外す。
- `Upscale` は**独立ノード**(XeSS 有効時は resample が要らないので Recipe で読みやすい。内部=出力なら no-op)。
- `EditorOverlay` は **2 ノード**: `SceneOverlay`(深度を読む群 = Grid / EditorIcon / DebugDraw / HistoryDebug。Main のみ)と
  `EditorHud`(深度を読まない HUD = SelectionOutline / MeshStats / Gizmo / ViewAxes。全分岐)。分岐条件が「深度を読むか」で切れるので
  ノード内の `branch` 分岐は無い。DebugDraw / HistoryDebug はゲーム view でも要るため SceneOverlay は editorOverlays=false でも積む
  (Grid / EditorIcon のパスだけ持たない)。
