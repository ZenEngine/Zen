# コンポーネント可視化(配置ギズモ)の表示規則

状態: 実装済み(2026-09-30)。テスト = `EngineTests/ComponentVisualizerPolicyTest.cpp`・`RenderCoreTests/RenderViewShowFlagsTest.cpp`・
`ZenEditor.Tests/ViewportShowFlagsTests.cs`。実機での目視確認はまだ。

「表示だけ」の可視化(ライトの範囲・コライダーのワイヤ・スプラインの曲線など)の**どれを・どの個体ぶん・どのビューに**出すか。
掴んで編集するハンドルは別の仕組み(`ComponentEditVisualizer.md`。選択中だけ)。

## 1. 決め方(3 段)

| 段 | 何を決めるか | 真実 |
|---|---|---|
| 分類とショーフラグ | そのビューにその**種類**を出すか | `RenderViewSettings.showFlags`(per-view。「表示 ▾ ▸ コンポーネント可視化」) |
| 個体の方針 | 全個体か、選択中だけか | 各 visualizer の `IComponentVisualizer::Scope()` |
| 全体のモード | 全部止める / 既定 / 全部出す | CVar `viz.Mode`(0 / 1 = 既定 / 2) |

型別のキルスイッチ `viz.<名前>`(`viz.Collider` など)も残る(エンジン全体で 1 型だけ止める口)。

## 2. 個体の方針(visualizer ごと)

- **AllInstances = 置いた物の印**: どこに何があるかを示すもの。選択に関係なく全個体。
  - スプラインの曲線(向きの印 `>` と上向きのひげは選択中だけ)
  - プレイヤー開始地点
  - 地形ボリュームの足跡(選択中は深度を無視して地形越しに見せる。非選択は深度付き)
  - コリジョン(ショーフラグを立てたときは全コライダー。既定はフラグが OFF)
- **SelectedOnly = 範囲**: 全個体ぶん出すと画面が埋まるもの。選択中の個体だけ。
  - ライトの減衰範囲・スポットのコーン
  - リフレクションプローブの影響境界
  - デカールの投影ボックス

以前は `viz.Mode=1`(選択中のみ)が全 visualizer に一律に掛かっていた。そのため「スプラインも範囲も同じスイッチ」
「何も選ばないとスプラインが見えない」状態になっていた。今は方針を visualizer が持つ。

## 3. ショーフラグ(per-view)

- 分類 `DebugDrawCategory` とショーフラグは 1 対 1(`ShowFlagForDebugCategory`)。スプラインと地形ボリュームは
  別の分類になった(`SplineGizmo` / `TerrainVolumeGizmo`。以前は地形ボリュームがスプラインの分類を借りていた)。
- 新しいビューポートの既定は `ShowFlags::Default` = **コリジョンだけ OFF**。C# 側も `ViewportShowFlags.Default` で揃える。
  wire の「0 = 未設定」も Default として読む。
- 枝刈り: フレーム駆動側(EngineLoop)は、その world を描くビューのショーフラグの和を
  `ComponentVisualizeContext.shownCategories` に入れる。どのビューでも隠れている分類の visualizer は呼ばない
  (既定 OFF のコリジョンが、見えない線を全コライダーぶん積むのを避ける)。描く側(DebugDrawPass)もビューごとに絞る。

## 4. 出さない場面

- **プレイ中の world(PIE)**: 配置ギズモは編集の道具なので出さない(`ComponentVisualizeContext.playWorld`)。
- **エディタ未接続(スタンドアロン起動)**: `WorldDebugVisualizer::SetEditorAttached`(書き手 = SceneSync の受信ポンプ。
  毎フレーム)が false のあいだは出さない。
- `viz.Mode=2` はこの両方を無視して、全 visualizer・全個体を出す(ゲーム中のデバッグ用)。

## 5. 未対応

- ビューごとの方針の上書き(例:「このペインではライトの範囲を全個体」)は無い。必要になったら分類ごとに
  「全個体 / 選択中」を選べるショーフラグの第 2 ビットを足す案。
- 表示メニューの状態は保存しない(エディタを開き直すと既定に戻る)。
