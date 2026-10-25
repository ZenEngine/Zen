# コンポーネント編集 visualizer(ビューポートでコンポーネントの一部を掴む)

UE の `FComponentVisualizer` + `FComponentVisualizerManager` に当たる仕組み。スプラインの点、ライトの半径、トリガーの範囲など、
**コンポーネントの中の一部**をビューポートで直接掴んで編集する機能を、型ごとの C++ クラス 1 つで足せるようにする。

実装: `ZnEditorRuntime/ComponentEditVisualizer.h`(インターフェイス・登録簿)/ `ZnEditorRuntime/ComponentEditVisualizerSubsystem.h`(枠組み)/
`EditorRuntime/Private/Visualizers/SplineEditVisualizer.cpp`(標準の 1 例)/ エディタ `ComponentFieldsSyncContribution`(汎用の書き戻し受け手)。

## 1. 設計の要点

| 層 | 持つもの | 型を知るか |
|---|---|---|
| `IComponentEditVisualizer`(型ごと) | ハンドルの描画・当たり・サブ選択・ギズモ差分とキーの解釈・値の変更(コンポーネントの API で) | 知る |
| `ComponentEditVisualizerSubsystem`(枠組み) | 選択の追跡・クリックの判定・ギズモの差し替え・キーの配送・Undo 用の書き戻し | 知らない |
| `ComponentFieldsChangedMsg` + `ComponentFieldsSyncContribution` | 値の全量(ZTFS v2)を 3 相で運び、エディタの値モデルへ戻して Undo 1 件にする | 知らない |

**足すときに触るのは visualizer 1 クラスと登録 1 行だけ**。IPC・エディタ側のコード・Picking・Launcher は触らない。

- 既存の `IComponentVisualizer`(Engine)は「表示だけ」(規則は `ComponentVisualizer.md`。ゲーム中は `viz.Mode=2` のときだけ出る)で、これとは別。編集はエディタのランタイム
  (EditorRuntime)にだけある。曲線などの常時の表示は前者、掴むためのハンドルは後者、と分ける。

## 2. インターフェイス(IComponentEditVisualizer)

| メソッド | UE の対応 | 役割 |
|---|---|---|
| `TargetType` / `Category` | — | 対象型(派生も)/ ショーフラグの分類 |
| `Draw(component, world, isEditing, context)` | `DrawVisualization` | ハンドルを `context.Draw()` で描き、`context.AddPointProxy / AddSegmentProxy` で当たりを積む |
| `HandleClick(component, world, click)` | `VisProxyHandleClick` | 当たりのクリック。`Handled` / `Modified` でこの個体が編集対象になる |
| `GetWidgetTransform(component, world, out)` | `GetWidgetLocation` / `GetCustomInputCoordinateSystem` | ギズモを置く姿勢。false = エンティティのギズモに戻る |
| `HandleInputDelta(component, world, delta)` | `HandleInputDelta` | ギズモ 1 フレームぶんの差分(移動量・回転差・倍率) |
| `HandleKey(component, world, key)` | `HandleInputKey` | 編集中のキー(今は Delete) |
| `HandleWorldClick(component, world, click)` | (右クリック「Add ... Here」の代わり) | 編集中 + Ctrl で当たりの無い場所をクリック。枠組みがカーソルのレイと物理クエリ層の当たり(位置・法線)を渡す。既定 = Unhandled(編集を終えて通常のピックへ) |
| `EndEditing()` | `EndEditing` | 編集対象から外れた = サブ選択を捨てる |

- 当たり(ヒットプロキシ)はワールド空間の点 / 線分 + 画面上の半径(px)。判定はクリックされたペインの視点で行う(4 分割のどこでも効く)。
- `Draw` の文脈は World を持つ(`GetWorld()`)= RequireComponent の相手(TerrainSpline → Spline)を同じ Entity から引ける。
  標準の 2 つ目 = `TerrainSplineEditVisualizer`(点ごとの幅のハンドル。ProceduralLandscape.md §13.14)。
  点は線分より優先。id の意味は visualizer が決める。
- 戻り値 `ComponentVisualizerReply`: `Unhandled`(通常の処理へ)/ `Handled`(受けた・値は不変)/ `Modified`(値を変えた → 枠組みが書き戻す)。
- 同時に編集できるのは 1 個体(UE と同じ)。visualizer のインスタンスは型ごとに 1 つで、サブ選択は実装が持つ。
  Undo で点が減った等でサブ選択が無効になり得るので、各メソッドで範囲を確かめる。

## 3. 枠組み(ComponentEditVisualizerSubsystem)

- **描画**(PreRender): 選択中エンティティの各コンポーネントについて登録簿から visualizer を引き(最も派生側)、`Draw` を呼ぶ。
  描き先 = `context.Draw()`(この World の描画シーンのキュー。DebugDraw.md)、分類 = visualizer の `Category`。
- **クリック**: `EditorPickingSubsystem` が GPU ピックの前に `HandleClick` へ渡す(Optional 依存)。当たりが無い/`Unhandled` = 編集を終えて通常のピック。
- **キー**: Delete は `HandleKey` へ先に渡し、受けなければエンティティの削除(`Scene.Delete`)。
- **ギズモ**: 編集中は SceneSync の `IGizmoTargetOverride` で差し替える(`GetWidgetTransform` が true の間)。差分は前フレームの姿勢から計算
  (スケールは毎回 1 から始める)。
- **書き戻し**(Begin / Live / Commit):
  - ドラッグ: 開始時に値を控え、**最初に値が変わったときに** Begin(控えた値)、30Hz で Live、離したら Commit。動かさずに離したら何も送らない。
  - クリック / キーで `Modified`: 変える前の値で Begin、直後に Commit(= Undo 1 件)。
  - 値 = `WriteNamedFieldDocument`(C++ の ZTFS v2 書き手。C# `StructValueTaggedCodec` とバイト単位で同じ wire = golden で固定)。
    オブジェクト参照・Transient は書かない(エディタは今の値のまま)。
- エディタ側 `ComponentFieldsSyncContribution` は復号して `SetComponentValuesChange` にする(Transform のギズモ書き戻しと同じ 3 相の扱い)。

## 4. 登録(プラグインから)

```cpp
// プラグインのモジュール(IModule)
void StartupModule() override
{
    ComponentEditVisualizerRegistry::Get().Register(std::make_unique<MyPathEditVisualizer>());
}
void ShutdownModule() override
{
    ComponentEditVisualizerRegistry::Get().Unregister(MyPathComponent::StaticTypeInfo());
}
```

- 登録簿はグローバルで、枠組みは毎フレーム引くので登録の時期は問わない。同じ型は後勝ち。
- 標準(Spline)は枠組みの Initialize で登録するが、プラグインが先に同じ型を登録していればそちらを残す(差し替え可能)。
- 外された visualizer は破棄済みなので、枠組みは編集中でも触らない(`Contains` で確かめてから `EndEditing`)。

## 5. 付随して直したもの

- C++ の ZTFS v2 読み手(`ApplyNamedFieldDocument`)が **enum フィールドを無視していた**(`ReflectedKind::Enum` の分岐が無かった)。
  エディタで変えた enum(反射プローブの形状・スプライン点の種類など)がランタイムへ届いていなかった。基底型の幅で書くよう修正。
- `EditorRuntime.products.generated.h` を自分で include していなかった .cpp(unity ビルドの束が変わると壊れる)を修正。

## 6. 未対応・次の候補

- キーは Delete だけ(ビューポートクライアントが他のキーを流していない)。任意のキーを渡すなら client にキーの受け渡し口を足す。
- 右クリックのコンテキストメニュー(UE の `GenerateContextMenu`)。メニューはエディタ(C#)側なので、項目の宣言を IPC で運ぶ仕組みが要る。
- 編集対象の複数選択(UE も基本 1 個体)。
- C# スクリプトのコンポーネント向けの visualizer(managed で書ける口)。今は C++ のみ。
- `ZNPROPERTY(EditWidget)` のような宣言だけで位置ハンドルが出る汎用 visualizer(UE の `MakeEditWidget` 相当)。
- Transform のギズモ書き戻し(`TransformChangedMsg`)もこの汎用経路へ寄せられる。
