# Property Matrix(アセットの一括プロパティ編集)

コンテンツブラウザで選んだ複数アセットを **行**、共通プロパティを **列** にした表で編集し、
行の複数選択を右側の詳細パネルで **N 対象一括編集** する窓。UE の Property Matrix 相当。

入口: コンテンツブラウザ右クリック > **Property Matrix (Bulk Edit)**(コマンド `ContentBrowser.PropertyMatrix`)。
開くたびに新しいタブ窓(`EditorTabWindow`)。モジュールは `ZenEditor.PropertyMatrix`。

## 構成

| 部品 | 役割 |
| --- | --- |
| `PropertyMatrixContribution` | 右クリックメニュー/コマンド登録。選択から id を持つアセット(非フォルダ)を集めて窓を開く |
| `PropertyMatrixSchema` | 型ごとの `ConfigReflector.BuildSchema` を 1 つの `TypeRegistry` に結合し、共通フィールド(名前+型一致)を出す |
| `PropertyMatrixRow` | 行 = ロード済みアセット 1 個。`NativeTarget`(write-through)+ dirty ミラー + 値変更通知 |
| `PropertyMatrixViewModel` | ロード/列のピン留め/行フィルタ/選択→詳細パネル/保存/窓ローカル Undo |
| `PropertyMatrixView` | ツールバー(Columns ▾ / フィルタ / Save Selected / Save All)+ TreeDataGrid + 詳細パネル |

## 値の真実は 1 つ

- 行のアセットは `IAssetManager.LoadAssetAsync<Asset>` で得た **キャッシュと同一インスタンス**。
  テクスチャエディタ等の他窓と同じ実体を編集するので食い違わない。
- セル編集子と詳細パネルはどちらも `NativeTarget` のスロット越しに同じインスタンスへ書く。
  表示の追従は `PropertyMatrixRow.ValuesChanged`(アセットの INPC + 編集子からの明示通知)で、
  可視セルは `AttachedToVisualTree` の間だけ購読する(仮想化で作り直されても購読が残らない)。
- dirty は `IAssetManager` が INPC で自動追跡する。INPC を持たない素朴なアセット型のために、
  セル編集/詳細パネル編集の経路でも `MarkDirty` を明示する(INPC 持ちには冪等)。
- 保存は `IAssetManager.SaveAsync(asset)` を dirty な行にだけ回す(Save Selected / Save All / Ctrl+S)。

## 列

- 列候補 = 共通フィールドのうち `IsColumnCandidate`(配列/集合/連想を除く)。struct は Vector/Color 等の
  専用編集子があればセルに出る。無い型は読み取り専用の要約文字列(`Summarize`)。
- セル編集子は詳細パネルと同じ `IPropertyEditorRegistry` で作る(単一対象の `PropertyHandle`)ので、
  型ごとの見た目・挙動・アセットピッカーが詳細パネルと一致する。
- ピン留めの変更は `FlatTreeDataGridSource` を作り直す(列集合は生成時固定)。選択は作り直し後に復元する。
- 既定で先頭 6 列をピン留め(空の表にしない)。固定列は Name(未保存 ● 付き・ダブルクリックでエディタ)/ Type / Path。

## 一括編集

- 行選択(複数可)→ `DetailPanelViewModel.SetObjects((ZnClass, IPropertyTarget)[])`。
  詳細パネルの既存の複数対象機構(共通フィールド・「複数の値」・全対象へ Set)をそのまま使う。
- 異種型混在は共通フィールドだけが対象。
- Undo は窓ローカル(`UndoService`)。詳細パネル/セルの `PropertyHandle` が積む(対象ごとの元値へ戻る)。

## 対象プロパティの決め方(何が出て何が出ないか)

UE の Property Matrix と同じく「詳細パネルに出るものだけ」が対象。判定は 3 段。

1. **反映(ConfigReflector)**: public 読み書きプロパティ。`[Browsable(false)]` で除外、`[ReadOnly(true)]` は編集不可
   (セルも詳細も無効化)。インデクサ(`this[int]`)は拾わない。型固有エディタしか持たないアセット
   (Level/Prefab/Sequence 等)が内部フィールドを晒したくなければ `[Browsable(false)]` を付ける(アセット側の責務)。
2. **customization(IDetailCustomization)**: クラス単位の `HideProperty` / `HideCategory` / `MoveProperty` を
   表の列候補にも適用する(`VisibleFields` = 詳細パネルと同じ `DetailLayoutBuilder` を通した結果)。
   複数型混在は各クラスの継承チェーンの積集合(詳細パネルと同じ規則)。customization が足すカスタム行
   (ウィジェット)は列にならず、右の詳細パネルにだけ出る。
3. **セル適性(IsColumnCandidate)**: 配列/集合/連想は列にしない(詳細パネル側のみ)。専用編集子の無い struct は
   読み取り専用の要約セル。

## 制約 / 未対応

- 配列/集合の要素編集は詳細パネル側のみ(セルにはならない)。
- 詳細パネルの N 対象編集は「書いた全行」を dirty にする(値が既に同じだった行も含む。保存内容は同じなので実害なし)。
- エディタ起動中に実機目視は未(ユニット/ヘッドレス UI テストのみ)。

## テスト

- `ZenEditor.Tests/PropertyMatrixTests.cs`: スキーマ結合・行/列・ピン留め・フィルタ・選択→詳細→N 対象書き込み・
  dirty/Undo/保存・コマンド登録。
- `ZenEditor.UITests/PropertyMatrixViewTests.cs`: ヘッドレス窓で TreeDataGrid のセル編集子の実体化、
  INPC → セル追従、セル編集 → dirty/Undo、列の付け外し。
  罠: ヘッドレスの最小アプリには TreeDataGrid のテーマが無い(本番は App.axaml が取り込む)。
  窓へ `avares://Avalonia.Controls.TreeDataGrid/Themes/Fluent.axaml` を **Content を載せる前に** 足す。
