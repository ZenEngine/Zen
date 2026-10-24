# UiLayoutEditor — ゲーム UI レイアウトエディタ(UMG 型)

対象: `ZenEditor.UiLayoutEditor`(C#)と、それが問い合わせる ZnUiCore の「ウィジェットの作法」(C++)。
ゴールは **UMG と同じように、パーツを置いて組み立てられること**。データの流し方(バインド)は別文書で決める(下記「範囲外」)。

前提(着手時点 2026-09-25):
- ランタイムのマークアップ資産(JSON → cook → タグ付きバイナリ)と `UiLayoutHost` のホットリロードは実装済み(`UiToolkit.md` / メモリ runtime-ui-framework)。
- エディタは「型 ComboBox + 追加/削除ボタン + ツリー + 詳細パネル」のみ。独立 `Window` で開き、Undo なし、パレットは reflection の継承だけで判定(= 生成レジストリに無い型も追加できて cook で初めて落ちる)。
- `UiLayoutParams`(子の配置パラメータ)は全パネル分の和集合 POD。詳細パネルは親が何であっても全フィールドを出す(StackPanel の子に gridRow や dock が出る)。

## 1. 原則

1. **ウィジェットの作法の真実は C++ ただ 1 つ。** 「子を何個持てるか」「子のどの配置パラメータを読むか」「パレットに出すか」は、その振る舞いを実装しているウィジェット自身が答える。C# は問い合わせるだけで、表を持たない。
2. **問い合わせ経路は cook と同じ DLL。** `Zen-UiLayoutCookHost.dll`(既に P/Invoke している)に `ZenDescribeUiWidgets` を足す。スキーマ(reflection.schema.json)に載せないのは、これらが「データ」ではなく**振る舞い(virtual)**だから — スキーマへ複製すると、virtual とメタデータの二重管理になる。
3. **ツリーが真実。** マークアップ(JSON 文字列)は編集のたびにツリーから作り直す(従来どおり)。キャンバス(P2 以降)も表示はランタイム自身に描かせ、Avalonia で見た目を再現しない。
4. **既存エディタの作法に揃える。** タブ(`IEditorTabDocument` + `EditorTabWindow.Open`)、共通シェルフ(`AssetEditorShelf`)、エディタごとの独立 Undo(`UndoRedoHistory`)、詳細パネルは既存の `DetailPanelViewModel` をそのまま使う。

## 2. ウィジェットの作法(C++)

| 問い | 答える場所 | 既定 |
|---|---|---|
| データ(マークアップ)から受け取れる子の数 | `UiWidget::GetMaxDataChildren()`(virtual) | `AcceptsChildren() ? 無制限 : 0` |
| 子のどの配置パラメータを読むか | `UiWidget::GetChildSlotFields()`(virtual、`UiSlotFields` ビット集合) | なし |
| パレットに出すか・どのカテゴリか | `ZEN_UI_REGISTER_WIDGET_PALETTE(Type, "カテゴリ/表示名")` | 出さない(`ZEN_UI_REGISTER_WIDGET` は生成可能だがパレット外) |

- `UiSlotFields` のビットと `UiLayoutParams` のフィールド名の対応表は `UiLayoutTypes.h` に置き、UiCoreTests が「表の名前がすべて reflection のフィールド名であること」を検査する。
- パネルごとの宣言(読んでいる箇所と一致させる):

| パネル | 子の数 | 子の配置パラメータ |
|---|---|---|
| `UiOverlay`(と派生: CacheLayer / DropZone / CommandScope / Popup / Screen) | 無制限 | margin, anchors, anchorOffset |
| `UiButton`(`UiContentWidget` 派生) | **1**(並べたいときは中にパネル) | 中身の margin, horizontalAlignment, verticalAlignment(既定 = 中央。ボタン自身の padding ではない) |
| `UiStackPanel`(と派生: Menu / MenuBar / ForEach) | 無制限 | margin, crossAlignment, flexGrow |
| `UiGrid` | 無制限 | margin, gridRow/Column/RowSpan/ColumnSpan, crossAlignment |
| `UiDockPanel` | 無制限 | margin, dock |
| `UiWrapPanel` | 無制限 | margin |
| `UiSplitter` | 2 | margin |
| `UiShow` | 1 | margin |
| `UiScrollBox` | 1 | なし |
| `UiTabControl` | 無制限(1 子 = 1 タブ) | なし |

- 子を受け取る契約の基底(2026-09-25): `UiLeafWidget`(子なし。TextBlock / Image / ProgressBar / CheckBox / Slider / TextBox / ScrollBar / ViewportSlot)・`UiContentWidget`(中身 0〜1。**所有の契約だけ** = 保持・親子・データ子の列挙・上限 1。配置も寿命も持たない)・`UiPanel`(N)。配置は各型が持つ(Button は共通処理 `UiAlignedContent`)。ScrollBox と Show も UiContentWidget 派生(2026-09-25)。ScrollBox = 中身は基底、スクロールバーは内部部品として別に所有。Show = 中身は基底、**寿命は Show 自身**(列挙は表示中だけ、マウントは既定の再帰を使わず自分のスコープで行う、退場フェード)。基底は所有だけなので寿命の違いと衝突しない。移行前後のプレビューは画素一致。ListView / TreeView / ComboBox / TabControl / メニュー系は未分類のまま(データの列の分類はバインドと一緒に決める)。
- **所有と列挙を分ける**(2026-09-25): `GetChildren` / `GetDataChildren` は非所有のビュー `UiChildList` を返す(`UiWidget*` を列挙)。
  - 所有は各型が unique_ptr で好きな形に持つ(配列・単独の中身・内部部品を別メンバ)。列挙は区間をつなぐ(`UiChildList::Of(member)`、`Then`)。以前は「連続した unique_ptr の配列」を要求したので、単独で持つ中身と別所有の内部部品をまとめて返せなかった。
  - 単独メンバが空なら列挙しない。配列の区間に空要素は置かない(size / 添字が区間数ぶんの手間で済む)。
  - `GetChildren` = 描画・ヒット・マウント用(UiShow は表示中だけ)。`GetDataChildren` = 保存・エディタのノード用で、**表示状態に依らない**(非表示の Show も中身を保存する)。
- 中身の余白(margin)が使える大きさを超えるときは、計測でも配置と同じく 0 にする(負の制約を渡さない)。
- `SetContent` は構築時(マウント前)に一度だけ。nullptr は「未設定のまま」で、設定済みの中身を消す操作ではない。二度目・マウント後は開発時の誤用として assert。マークアップの子が多すぎるのは入力検証のエラー(置き換えない)。
- ボタンの中身をアンカーから揃えへ移す規則(軸ごと): 点アンカー 0 / 0.5 / 1 でオフセット 0 → Start / Center / End、0〜1 の領域 → Stretch、それ以外 → ボタンの中に Overlay を挟んで元のアンカーのまま。既存(DSL 9 か所・マークアップ 4 か所)はすべて前者で、移行前後のスクリーンショットは画素一致(変動する統計表示を除く)。
- マークアップのローダ(JSON / cooked の両方)は `GetMaxDataChildren()` を超える子をエラーにする(従来は ScrollBox に 2 子を書くと後勝ちで黙って捨てていた)。cook がバリデーションを兼ねる規則の延長。
- `ZenDescribeUiWidgets` は登録済みの全型を 1 個ずつ生成して上の問いに答えさせ、JSON で返す(実装は UiCore の `UiWidgetCatalog::DescribeToJson`。DLL は薄い C ABI):

```json
{ "version": 1, "widgets": [
  { "type": "UiGrid", "palette": "Layout/Grid", "maxChildren": -1,
    "slotFields": ["margin", "crossAlignment", "gridRow", "gridColumn", "gridRowSpan", "gridColumnSpan"] } ] }
```

`maxChildren` の -1 は無制限。`palette` はパレット外なら省略。

## 3. エディタ(C#)

### 3.1 構成

| 層 | 型 | 責務 |
|---|---|---|
| ドメイン(ZenEditor.UiLayout) | `IUiWidgetCatalog` / `UiWidgetCatalog` | ネイティブの答えを保持(`Find(type)`・パレット項目)。DLL が無ければ `Error` を持つ空カタログ |
| モデル(ZenEditor.UiLayoutEditor/Model) | `UiLayoutDocument` | ツリーの構造編集(挿入・移動・削除・複製)と検証。Undo を積む。UI 非依存 |
| VM | `UiLayoutEditorViewModel` | タブ契約・保存・dirty・選択・パレット・詳細パネルの Slot 絞り込み |
| View | `UiLayoutEditorView` | パレット / 階層(TreeDataGrid)/ 詳細パネル、ドラッグ&ドロップの橋渡し |

### 3.2 構造編集と Undo

- 操作: 挿入(パレットから)・移動(ツリー内ドラッグ、上下移動)・削除・複製。
- 可否は `UiLayoutDocument.CanPlace(parent, 子の数の増分)` 一本で判定する(カタログの `MaxChildren`。自分の子孫へは移動不可)。
- Undo は**ノードの同一性を保つ** `IUndoChange`(挿入の Undo = 同じノードを外す、削除の Undo = 同じノードを元の位置へ戻す)。詳細パネルのプロパティ Undo はノードの `StructValue` のスロットを掴むので、構造 Undo でノードを作り直すと壊れる — だからスナップショット復元にしない。
- 履歴はエディタごとの `UndoRedoHistory`(DataTable / Prefab と同じ)。詳細パネルにも同じ履歴を渡す。Undo/Redo の完了通知でマークアップを作り直し、詳細パネルの値を読み直す。

### 3.3 Slot(親ごとの配置パラメータ)

- 詳細パネルに**汎用のプロパティ絞り込み**(`DetailPanelViewModel.PropertyFilter`、パス = `PropertyHandle.Path`)を足す。UI エディタ固有の知識は基盤に入れない。
- UI エディタは「選択ノードの親の `SlotFields`」で `_layoutParams.<name>` を絞る。親が 1 つも読まない(ルート・ScrollBox の子など)なら `_layoutParams` 行ごと出さない。
- 表示名は customization で `Slot (<親の型>)` カテゴリへ移す(UMG の「Slot」セクション相当)。

### 3.4 パレットと配置

- パレット = カタログのパレット項目をカテゴリ別に並べ、検索で絞る。
- 置き方: ①パレット項目を階層ツリーの行へドラッグ(行の上 1/4 = 前、下 1/4 = 後、中央 = 子として)、②ダブルクリック / Enter で「選択ノードの子へ、入らなければ直後の兄弟へ」。
- 置けない場所はドラッグ中に × を出す(`CanPlace` と同じ判定)。
- 階層ツリー内のドラッグで並べ替え・親の付け替え(TreeDataGrid の行ドラッグ。判定とコミットは `UiLayoutDocument`)。

## 4. 段階

| 段階 | 内容 | 状態 |
|---|---|---|
| **P1** | 作法の問い合わせ(C++ virtual + DLL)、パレット(カテゴリ・検索・D&D・ダブルクリック)、階層 D&D、親に応じた Slot 表示、Undo/Redo、タブ化 + シェルフ | 実装済(2026-09-25)。UiCoreTests / ZenEditor.Tests(UiLayoutDocumentTests)/ UITests(UiLayoutEditorViewTests)緑。cook DLL 再ビルド済。エディタ実機の目視は未 |
| P2 | ライブプレビュー(ランタイムのプレビュー窓を埋め込み、編集中のマークアップを送って本物の UI で表示。クリック = ノード選択、選択枠はランタイムが描く) | 実装済(2026-09-25)。Profile 全体ビルド・UiCoreTests 173・UI テスト緑。Debug ビルドとエディタ実機確認は未 |
| P3 | キャンバス上の直接操作(パレットからキャンバスへドロップ、移動・リサイズハンドル、挿入インジケータ、スナップ)。adorner はランタイムの debug レイヤーに描く(NativeHost の airspace を避ける) | 一部実装(2026-09-25): キャンバス余白 + ドラッグ移動(anchorOffset)。Profile ビルド・UiCoreTests 188・C# テスト緑。ドラッグの実機操作は未確認。残り = リサイズ、パレットからキャンバスへのドロップ、並べ替え系パネル内の移動、スナップ |
| P4 | 解像度・セーフエリアのプリセット、デザイン時データ、UserWidget(レイアウトの部品化) | バインド契約の後 |

P2 のノード対応: **id は足さない**。ノード = ルートからのデータ子インデックス列(`UiAuthoringPath`、"0/2/1")。ツリーは毎回マークアップから作るので、同じマークアップなら同じパスが同じノードを指す。「データの子」は `UiWidget::GetDataChildren`(ScrollBox のスクロールバー・TabControl の見出し帯などの内部部品を除く)。シリアライザの書き出しも同じ関数を使う(以前は内部部品まで子として書いていて、読み戻すと壊れた)。

### P3 実装メモ(キャンバス余白とドラッグ移動)

- **キャンバス余白**: プレビューは配置領域を窓より一回り小さくする(`UiRoot::SetLayoutInset`、デザイン時専用・既定 0。48 論理 px)。
  - レイヤーはこの矩形に並ぶが、描画のクリップはルート全面(配置領域 + 余白)なので、はみ出した部品も余白に描かれる。
  - 余白はシーンレイヤーで、配置領域の外まで負の margin で広げた暗い単色で塗る。縁と大きさ(論理 px)は ImGui で描く。
- **デザイン時のピック**: クリップしない親の外へはみ出した子も選べる(`UiAuthoringPath::PickAt`。ClipsChildren の親の外は探さない)。余白へ動かした部品を掴み直せるようにするため。
- **ドラッグ移動**
  - 左ボタンを押すと、下の部品を選ぶ(従来は離したときに選んでいた)。4 物理 px 動いたらドラッグを始める。
  - 動かすのは、掴んだ部品か祖先のうち、親が anchorOffset を読む(Overlay 系)最寄りのもの。ボタンの文字を掴んでもボタンが動き、選択もボタンへ移る。
  - 親が位置を持たせない部品(StackPanel の子など)は選択だけで、動かない。
  - ドラッグ中は、ランタイムの部品へ `SetAnchorOffset` で直接反映する(往復を待たない)。値は論理 px の整数に丸める。部品はパスで毎回引き直す(途中でマークアップが作り直されても安全)。
  - 離すと `UiLayoutPreviewEventMsg` kind 3(Moved)、text = `パス|x|y` を返す。メッセージの型は変えていない。
  - エディタは `UiLayoutDocument.SetAnchorOffset` で既存のスロットへ書く(Undo 1 件)。マークアップが変わり、送り直しで確定する。

### 決めた解像度(2026-09-25)

窓(ペイン)の大きさでレイアウトし直さない。UMG のデザイナーと同じく、**UI は決めた解像度で並べ、枠に収まる倍率で映す**。

- エディタ: プレビュー上の Resolution で選ぶ(既定 1920x1080。16:9 各種・19.5:9・16:10・縦持ち)。見る側の設定なのでアセットには保存しない。`SetUiLayoutPreviewStateMsg` の designWidth / designHeight(Field 4/5。0 = 既定)で送る。
- ランタイム: `UiWindowSurface::designSize` が 0 でなければ、UiSystem はルートをその大きさでレイアウトし、倍率 = min(窓幅 / 幅, 窓高 / 高)、原点 = 余りの半分で映す(`SetWindowGameUiSource` の origin → `UiBatchRenderer` が平行移動とシザーへ足す)。プレビューは designSize = 決めた解像度 + 四辺のキャンバス余白。
- ルートの外(窓の余り)は UI の描画が届かないので、ImGui の背景リストでキャンバスと同じ色の帯を塗る(UI と重ならない)。
- ピック・ドラッグ・枠は 物理 px = 論理 px × 倍率 + 原点 で変換する(`ToLogical` / `ToPhysical`)。
- 確認: 窓 958x504 / 1328x2130 / 2378x2130 のスクリーンショットで、DemoHud の並びが同じまま拡大縮小・中央寄せされることを目視。
- **ズーム・パン(2026-09-26)**: 見る側の操作で、レイアウトもマークアップも変えない。ホイール = カーソルの下の点を動かさずに拡大縮小(1 ノッチ 1.2 倍、収まる倍率の 0.1〜16 倍)、中・右ドラッグ = パン、F = 全体を収める、1 = 100%(1 論理 px = 1 物理 px)。状態はコントローラが持ち、`UiWindowSurface::designZoom` / `designPan` で UiSystem へ渡す(倍率 = 収まる倍率 × zoom、原点 = 中央寄せ + pan)。窓の外へ出た分のシザーはフレームバッファの縁で切る。縁のラベルに表示倍率(%)を出す。
- エディタの並び: 左列 = 上パレット / 下階層(行の境目で高さを変えられる)| プレビュー | 詳細。
- **ウィジェットの右クリックメニュー(2026-09-26)**: 構造操作(Duplicate / Delete / Move Up / Move Down)はツールバーではなく右クリックメニューに置く。
  - メニューは拡張ポイント `UiLayoutEditor.Widget.ContextMenu`(`UiLayoutEditorMenuIds`)。コマンド `UiLayout.*` は VM のコマンドへ委ねる(可否・Undo は VM のまま)。文脈 Source = エディタの VM、対象 = 選択。
  - 階層: TreeDataGrid が右押下でも行を選ぶので、メニューの対象は押した行になる(UI テストで固定)。
  - プレビュー: 右ボタンを動かさずに離す = 右クリック(動かせばパン)。ランタイムが下の部品を選び(Picked)、`UiLayoutPreviewEventMsg` kind 4(ContextMenu、text = `パス|x|y`、窓のクライアント物理 px)を返す。エディタは同じメニューをその位置に開く(メニューは別窓なので埋め込み窓の上にも出る)。
  - ショートカットは階層の KeyBindings が受ける(タブを別窓にしても効く)。keymap にも同じ割り当てを置くのはメニューに表示するため。

### P2 実装メモ

- メッセージ: `SetUiLayoutPreviewStateMsg{sessionId, markup, selectedPath}`(エディタ → ランタイム、宣言的全量)/ `UiLayoutPreviewEventMsg{sessionId, kind, text}`(0 = クリックで選択、1 = 表示した、2 = 読めなかった)。
- ランタイム: `PreviewViewportSession::ShowUiLayout` → `UiLayoutPreviewController`。プレビュー窓に `UiSystem::AttachSurface` で UI の面を付ける(フォント・レイアウト・paint は UiSystem が他の追加窓と同じ経路で駆動 = 二重実装しない)。マークアップの作り直しは 2 フレームに 1 回まで(`UiRoot::SetLayer` の連続再構築検出の内側)。UI モード中はマウスを orbit カメラへ渡さない。選択枠は窓の ImGui オーバーレイで描く。
- エディタ: `UiLayoutPreviewSession`(Effect のプレビューと同じ `AssetPreviewService.OpenEmbedded` 経路)。変更は 60ms ごとにまとめて最後の状態を送る。Open の再送のたびに全量を送り直す。

### P1 実装メモ

- C++: `UiWidget::GetMaxDataChildren` / `GetChildSlotFields`、`UiSlotFields` + `kUiSlotFieldNames`(`UiLayoutTypes.h`)、`ZEN_UI_REGISTER_WIDGET_PALETTE`、`UiWidgetCatalog::DescribeToJson`、cook DLL の `ZenDescribeUiWidgets`。ローダは子の数の超過をエラーにする。
- C#: `IUiWidgetCatalog`(ZenEditor.UiLayout。DI シングルトン、初回利用時に DLL を読む。読めなければ `Error` を持つ空カタログ = パレットが空になり理由を表示)、`UiLayoutDocument`、`DetailPanelViewModel.PropertyFilter`(基盤側は汎用の絞り込みだけ)。
- 罠: 構造変更(子コレクションの Insert/Remove)の通知中に TreeDataGrid が自分の行選択を動かす。それに反応して VM が選択を同期し直す(`Source.Expand` / `SelectedIndex`)と、通知中に同じコレクションへの購読が増えて `Collection was modified` になる。`UiLayoutDocument.IsMutating` の間はツリー側の選択変更を無視し、確定した選択は `StructureChanged` で設定する。

## 4.1 UserWidget(P4)の前提: 2 層に分ける

- **基本部品の層**(`UiWidget` 派生の C++ 部品)は、利用者が設定する子の数で分類する(`UiLeafWidget` / `UiContentWidget` / `UiPanel`)。分類は「子を受け取る契約」であって、配置・内部部品・寿命管理は各型が持つ(`UiContentWidget` に押し込まない)。
- **組み立ての層**(UserWidget = 部品化したレイアウト資産)は、子の数で分類しない。公開する差し込み口を**名前で宣言**する(SwiftUI の `label` / `content`、UMG の NamedSlot と同じ考え方)。Flutter でも子の数の型分類は描画の層(RenderObjectWidget)だけで、`StatelessWidget` / `StatefulWidget` は組み立てで作る。
- Stateless / Stateful の区別は Zen では持たない(一度マウントしたら作り直さない。状態は `UiState` / ViewModel に置く。UiFramework.md §4)。

## 5. 範囲外(別文書)

- データバインド(ViewModel / `{Bind}` / DataTemplate)と XAML ライクな表層書式 — 先にバインド契約を決め、書式はその時に JSON から切り替える。
- 画面スタックと入力モード、空間ナビゲーション。
