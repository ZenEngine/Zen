# UiToolkit — ZnUiCore のデスクトップツールキット化計画

対象: ZnUiCore を「エディタを載せられる」ツールキットに引き上げるための **コア部分** と **枯れたウィジェット群** の計画。
各エディタ(ContentBrowser / DetailPanel / MaterialEditor 等)の再実装は本計画の対象外。ここで決めるのは「その上に何でも載る土台」だけ。

前提(現状):
- ZnUiCore 7.6k 行。保持型ツリー + Measure/Arrange 2パス + `_layoutDirty/_childLayoutDirty` + signals(`UiState/UiComputed/UiEffect`, `UiBindingScheduler::Flush` 1回/フレーム)+ DSL(mount 1回)。
- paint は **ルート1個の「要再記録」フラグ**で dirty フレームに全再記録(`UiWidget.h:90`)。
- テキストは `IUiFontProvider` 境界の後ろに ImGui atlas 実装(`Ui/Private/ImGuiFontProvider`)。`UiShapedText.clusterIndices` は既に埋めている。
- ウィジェット 12 種(Button/CheckBox/Slider/ProgressBar/TextBlock/Image/ScrollBox/StackPanel/Panel/Overlay/ForEach/Show/ViewportSlot)。
- プラットフォーム層(窓/入力/DPI Per-Monitor-V2/Win32 W版)は HAL に既存。IME/クリップボード/OS D&D/ネイティブダイアログは無い。
- FreeType 2.14.3 / HarfBuzz 14.3.1 は ZenThirdparty プレビルド済(`Engine/Thirdparty/freetype`, `harfbuzz`。Export は `FreetypeProject` / `HarfbuzzProject`、harfbuzz→freetype を PublicDependency で伝播)。hb-ft 有効。**M0 完了(2026-08-26)**。

方針:
1. **コアは先に、正しく**。後から構造を変えると全ウィジェットが壊れる層(paint cache・テキスト・フォーカス/モーダル・ウィンドウ)を最初に固定する。
2. **ウィジェットは薄く**。ロジックはコア側の共有部品(テキスト編集バッファ、選択モデル、仮想化)に寄せ、ウィジェットは見た目と配線だけ。
3. **ゲーム内 UI との共存**。既存 12 ウィジェットと DSL/serialization は互換を保つ(HUD 用途の API は変えない)。
4. 性能目標: 定常フレーム 0 コスト(現状維持)/変更時は **変わった部分木だけ** 再記録/テキストは整形結果とグリフをキャッシュ。

---

## Part A — コア

### A0. 決定事項(着手前に確定)

| 項目 | 決定 | 理由 |
|---|---|---|
| ラスタライズ | FreeType(FTL/GPLv2 デュアル → FTL を選択) | 品質・ヒンティング・可変フォント。stb_truetype は日本語 CJK の品質/速度で不足 |
| シェーピング | HarfBuzz(MIT) | 合字/カーニング/複雑スクリプト。将来 BiDi は別段(MVP は LTR 固定のまま) |
| グリフ形式 | グレースケール α(8bit)アトラス。カラー絵文字は非対応 | SDF は小サイズ日本語で品質劣化。エディタ用途は 9〜14px が主 |
| アトラス | 2048² の複数ページ、shelf packing、LRU 追い出しなし(ページ追加のみ、全クリアは再起動時) | 単純さ優先。エディタで枯渇するサイズではない |
| 座標 | 論理 px。DPI スケールはウィンドウ単位で `UiRoot` に持たせ、グリフはスケール込みでラスタ(キャッシュキーに含める) | Per-Monitor-V2 で窓ごとに DPI が違う |
| paint cache 単位 | 「レイヤー」= 明示的に `UiLayer` を挟んだ部分木 | 全ウィジェット自動キャッシュはメモリと無効化コストが割に合わない |

### A1. Subtree paint cache(レイヤー) — 実装済

現状の全再記録を、**レイヤー単位の再記録+合成**に変える。
実装名は `UiCacheLayer`(UiRoot の「レイヤー(scene/game/debug)」と語を分けるため)。

実装メモ(真実はコード): `UiWidget::InvalidatePaint` が自分を含む祖先チェーン上の**全境界**を dirty にする(入れ子の外側は内側の再生結果を含むため)。境界は「変換・クリップ・不透明度・グリフ世代」が記録時と一致するときだけ再生し、違えば自動で記録し直す。UiViewportSlot の合成項目も記録・再生する。統計は `UiRoot::GetLastPaintStats` / `ui.stats`。DSL は `CacheLayer()`。

- `UiLayer` ウィジェット(パネル系)を追加。自身の部分木の `UiDrawList` を保持し、`paintDirty` を **レイヤー単位** に持つ。
- `UiWidget::InvalidatePaint()` は「最寄りの祖先レイヤー」を dirty にする(現状はルート 1 個 → 祖先探索に変更)。
- `UiRoot` の paint は「dirty なレイヤーだけ再記録 → 全レイヤーの draw list を順番に連結(transform/clip を積む)」。
- レイアウト変更でレイヤーの矩形が変わった場合は当該レイヤーの再記録+**親レイヤーも**再記録(位置が変わるため)。
- 目安レイヤー配置: ドック領域の各ペイン、ツリー/リストの行ブロック(仮想化と併せて行単位ではなくビューポート単位)、ポップアップ、ツールチップ。
- `UiPaintContext` は既に差し替え可能な形(`UiPaintContext.h:14`)なので、draw list の所有者をレイヤーに移す。
- 計測: `ui.stats` コンソール変数で「フレーム内 再記録レイヤー数/頂点数」を出す。

受け入れ: 1000 ウィジェットのツリーで 1 ラベルを変えたとき、再記録されるのがそのレイヤーのみであること(UiCoreTests に検証を置く)。

### A2. テキストスタック — 実装済(サブピクセル配置・Inter/Segoe フォールバック登録は未)

`IUiFontProvider` の第 2 実装 `FreeTypeFontProvider`(HarfBuzz 込み)を **UiCore** に追加(RHI 非依存なので UiCoreTests で実フォント検証できる。当初案の Ui モジュール配置から変更)。GPU 反映は `Ui/UiFontAtlasUploader`(構築時 Sync・ページ丸ごと再アップロード)。テクスチャ id 規約: 0x40000000〜 がアトラスページ。切替は `ui.textBackend`(1=FreeType 既定 / 0=ImGui)。キャレット系は provider 非依存の `UiTextGeometry.h`(clusterIndices+placements から計算)、書記素/折返し判定は `UiUnicode.h`。

- `UiFontDesc` を拡張: `family`(名前 → フォントファイル解決)、`weight`、`italic`、`size`。`operator==` 維持(キャッシュキー)。
- **フォールバックチェーン**: 既定 = Inter → Noto Sans CJK JP → Segoe UI Symbol。グリフ欠落は run 分割で表現(`UiTextRun` の構造は既にそう作ってある)。
- **シェーピングキャッシュ**: key = (text hash, font desc, DPI scale, wrap width) → `UiShapedText`。`UiTextBlock` が持つ現行キャッシュを共有 LRU に移す(同じ文字列が大量に出るエディタで効く)。
- **グリフキャッシュ**: key = (face, size×scale, glyph id) → アトラス位置。
- キャレット/選択のための API を provider に追加:
  - `HitTest(shaped, point) -> byteOffset`
  - `CaretRect(shaped, byteOffset) -> rect`
  - `SelectionRects(shaped, from, to) -> rects`(複数行対応)
  - grapheme 境界移動(`NextGrapheme/PrevGrapheme`)。ICU は入れない。UAX#29 の簡易実装(結合文字・サロゲート・絵文字 ZWJ 程度)。
- 描画: グレースケール α のグリフクアッド。既存 `UiDrawList` のテクスチャ付き四角で足りる。サブピクセルオフセット 1/4 段階まで(横のみ)。

受け入れ: 日本語混在 10k 文字のテキストを wrap 付きで表示し、定常 0 コスト・変更時 1ms 未満(整形キャッシュヒット時)。

### A3. テキスト編集コア(`UiTextEditBuffer`) — 実装済

ウィジェット非依存の編集モデル。TextBox / 数値入力 / 将来のコードエディタが共有。

- UTF-8 バッファ + キャレット/アンカー(選択)+ undo/redo スタック(連続入力はグループ化)。
- 操作: 挿入/削除/word 移動/行頭行末/全選択/カット・コピー・ペースト(クリップボードは A5)。
- **IME composition 状態**を持つ(未確定文字列+属性)。確定で本文へマージ。
- 単一行/複数行のフラグ。
- テストは UiCoreTests に純関数で置く(描画不要)。

### A4. 入力・フォーカス・モーダル — 実装済(Tab 順=ツリー順。tabIndex・フォーカスリング描画は未)

実装メモ: `UiWidget::OnKeyEvent/OnTextInput/OnImeComposition/WantsTextInput/GetCursorShape/OnLightDismiss`。`UiInputDispatcher::QueueKeyEvent` は**消費するキーだけ**積む(テキスト入力中=全キー、フォーカス中のナビキー、モーダル中 Escape)。モーダル=`PushModal/PopModal`(ヒット/ナビ範囲の制限、外側クリック/Escape → `OnLightDismiss`、Pop で前フォーカス復元)。カーソルは `QueryCursorShape` → `UiRenderer` が ImGui が矢印のときだけ適用。

- `UiFocusManager`: Tab 順(ツリー順 + 明示 tabIndex)、フォーカス可視化(リング)、フォーカススコープ(ポップアップ/ダイアログで閉じる)。
- **ポインタキャプチャ**: ドラッグ中はキャプチャ元へルーティング(スライダー/スプリッター/D&D の前提)。
- **モーダル**: ルート直下の「モーダルスタック」。最上位以外への入力を遮断。ポップアップは「軽量モーダル」(外クリックで閉じる)。
- **ショートカット**: 既存 InputRouter/ShortcutMap([input-command-layer])へ UI からフォーカス文脈を渡す(テキスト入力中は文字キーを奪わない)。
- **キーボードイベント**: 現状の Nav(Accept/Adjust)だけでは足りない。`OnKeyEvent(UiKeyEvent)` と `OnTextInput(UiTextInputEvent)` を `UiWidget` に追加。

### A5. プラットフォーム統合(HAL 追加) — 済(2026-08-27。IME/クリップボード/カーソル/複数窓/ネイティブダイアログ/OS D&D)

実装メモ: `IWindowEventListener::OnKeyEvent(修飾付き)` / `OnImeComposition(Start/Update/Result/End)`。Start に Handled を返すと HAL は IME 既定の合成窓を出さず、WM_IME_COMPOSITION を自前処理して `WM_IME_CHAR` を生成させない(二重入力防止)。候補窓位置=`PlatformBaseWindow::SetImeCompositionPosition`(UiSystem が毎フレーム、フォーカス widget の `GetImeCaretRect` から)。クリップボード=`PlatformBaseApplication::Get/SetClipboardText` → `Ui/UiClipboardBridge` → `UiRoot::GetClipboard`。

HAL に以下を追加(Win32 実装。NullRHI/Linux は no-op)。

- **IME**: `WM_IME_STARTCOMPOSITION / COMPOSITION / ENDCOMPOSITION`、変換候補窓位置(`ImmSetCandidateWindow`)を UI 側キャレット矩形から設定。`WM_CHAR` との二重入力防止。
- **クリップボード**: テキスト(CF_UNICODETEXT)+ 任意バイナリ(独自フォーマット登録)。
- **OS D&D**: `IDropTarget` 受け側(ファイルパス)。送り側(`DoDragDrop`)はエディタ側の要求が出てから。
- **ネイティブダイアログ**: ファイル開く/保存/フォルダ選択(IFileDialog)。
- **複数トップレベル窓**: 1 窓 = 1 `UiRoot` + 1 スワップチェーン。窓間で `UiBindingScheduler` は共有(1 スレッド)。DPI は窓単位。既存の複数窓 vsync 罠([frame-pacing-vsync-multiwindow])を踏まえ、エディタ窓は vsync OFF 既定。
- **カーソル形状**: ウィジェットが要求 → HAL が `SetCursor`。

### A6. アプリ側の共有部品(ウィジェットに入れないロジック)

- `UiSelectionModel`: 単一/複数/範囲選択、アンカー、Ctrl/Shift 動作。ツリー/リスト/タイルで共有。
- `UiVirtualizer`: 「可視範囲 → 生成する項目インデックス」。固定高さ + 可変高さ(計測済み分だけ正確、未計測は推定)。
- `UiItemsSource`: 項目コレクションの観測境界(追加/削除/リセット)。既存 `UiForEach` はこれに乗せ替え。
- `UiDragDrop`(UI 内 D&D): ペイロード型 + ソース/ターゲットの受諾判定 + ゴースト描画(オーバーレイ層)。

---

## Part B — 枯れたウィジェット群

すべて A の上に「薄く」載せる。優先度順。各ウィジェットは DSL ビルダーとシリアライズ対応を含めて完了とする。

| # | ウィジェット | 依存 | 備考 |
|---|---|---|---|
| B1 | `UiTextBox` | A2 A3 A4 A5 | **済(2026-08-27)** 単一行/複数行、プレースホルダ、読み取り専用、IME 下線、Ctrl+A/C/X/V/Z/Y、ダブル/トリプルクリック、キャレット追従スクロール。バリデーション色は未 |
| B2 | `UiNumericBox` | B1 | ドラッグでスクラブ、単位/範囲/ステップ、式評価は無し |
| B3 | `UiPopup` / `UiToolTip` | A1 A4 | **済(2026-08-27)** `UiRoot::OpenPopup`(kPopupLayer の `UiPopupHost`)、anchor 矩形/ウィジェット+placement(flip+クランプ)、遅延 close、外クリック/Escape、ツールチップは UiRoot のホバー監視 |
| B4 | `UiMenu` / `UiMenuBar` / `UiContextMenu` | B3 | **済(2026-08-27)** 階層(ホバー/→で開く・←/Escape で 1 段閉じる)、ショートカット表示、チェック項目、工場(開くたび生成)。ラジオ項目・CommandRegistry 接続・ContextMenu ヘルパは未 |
| B5 | `UiComboBox` | B3 A6 | **済(2026-08-27)** 文字列項目、しきい値以上で検索欄(ASCII 大文字小文字無視の部分一致)、ポップアップ内は仮想化 ListView、閉じたまま↑↓ |
| B6 | `UiSplitter` / `UiGrid` / `UiDockPanel` / `UiWrapPanel` | A4(キャプチャ) | **済(2026-08-27)** Grid=Auto/Pixel/Star+スパン(未定義トラックは最後の定義を繰返し)、Dock=追加順+lastChildFill、Wrap=PreferredSize 幅で折返し、Splitter=px 保持+min+ドラッグ(ResizeEW/NS) |
| B7 | `UiTabControl` | B3 | **済(2026-08-27)** 閉じる(OnCloseRequested 未束縛なら削除)/ドラッグ並べ替え/オーバーフロー▾=UiMenu/Ctrl+Tab。マウント後の AddTab は未(ForEach 方式で後続) |
| B8 | `UiListView` | A1 A6 | **済(2026-08-27)** 固定行高の仮想化(可視行だけ工場で生成・行ごとのスコープ)、UiSelectionModel(Single/Multi・Ctrl/Shift)、↑↓ Home End PgUp/Dn Space Enter Ctrl+A、ダブルクリック=OnActivated。可変行高は未 |
| B9 | `UiTreeView` | B8 | **済(2026-08-27)** UiListView 派生。UiTreeAdapter(childCount/child/buildRow)+展開状態はツリー側(ノード id)。平坦化して仮想リスト、←→で折りたたみ/展開/親子移動、選択はノード id で保持 |
| B10 | `UiDataGrid` | B8 | 列幅/ソート/セルテンプレート。TreeDataGrid の主要機能に相当 |
| B11 | `UiScrollBar`(独立)/ `UiScrollBox` 改修 | A1 | **済(2026-08-27)** 独立 `UiScrollBar`(ドラッグ/ページ送り/自動非表示)を ScrollBox が内蔵。「transform だけ変える再記録なし」は未(現状は Arrange 経由) |
| B12 | `UiColorPicker` | B1 B2 B3 | HSV ホイール+RGBA/HEX 入力。スポイトは無し |
| B13 | `UiDockHost` | B6 B7 A5 | ドック領域/フロート窓/レイアウト保存。Dock.Avalonia 相当。**最後**(全部の依存の上) |
| B14 | `UiProgress`/`UiToggleButton`/`UiRadio`/`UiSeparator`/`UiExpander` | — | 小物。随時 |

含めないもの(コア/枯れの範囲外): ノードグラフエディタ、コードエディタ、プロパティグリッド、ビューポート埋め込み以外の 3D 系、アクセシビリティ(UIA)、RTL/BiDi。

---

## 順序とマイルストーン

```
M0  A0 決定 + FreeType/HarfBuzz を ThirdParty に取り込み(Sharpmake 登録)           済
M1  A1 レイヤー paint cache + ui.stats                                               済(2026-08-27)
M2  A2 テキストスタック(FreeTypeFontProvider・キャッシュ・HitTest/Caret API)        済(2026-08-27。サブピクセル配置は未)
M3  A3 編集バッファ + A4 入力/フォーカス/モーダル + A5 IME/クリップボード/カーソル   済(2026-08-27。IME は実機での日本語入力確認が TextBox(M4)待ち)
M4  B1 TextBox + B3 Popup/ToolTip + B4 Menu + Settings ウィンドウ(ui.settings)          済(2026-08-27。IME 実機入力は手動確認待ち)
M5  A5 複数窓/ダイアログ + B6 レイアウト + B7 Tab + B11 ScrollBar                    済(2026-08-27)
M6  A6 選択/仮想化 + B8 List + B9 Tree + B5 Combo                                    済(2026-08-27)
M6.5 基盤固め(Widget 追加を止めて「ツリー外資源とアプリ規模の複雑性」をフレームワークが所有する)
      1. Inspector Lite(ImGui。tree/型・handle・mounted/rect/dirty bit/focus/top modal/popup 数/paint stats。選択は UiWidgetHandle) 済(2026-08-28 `ui.inspector`)
      2. UiMountScope = UiBindingScope + UiLifetimeScope。破棄順序を固定:
         token 無効化 → timer/async/外部購読停止 → owned popup/window を閉じる → binding 解除 → Unmount/破棄 → Model 破棄
         Popup/Window の所有、UiForEach O(n) 化+重複 key assert+identity/scope 解放テスト(既知の UAF をここで潰す)
         済(2026-08-28): `Signals/UiLifetimeScope.h`(UiLifetimeToken / UiLifetimeScope / UiMountScope / UiGuard)。
         全マウント境界(UiRoot レイヤー・UiShow・UiForEach・UiPopupHost・UiListView 行)が UiMountScope。
         `UiWidget::GetMountScope()/GetLifetimeToken()`、`UiRoot::GetLayerScope()`。`UiOpenDialog/UiOpenModal(…, owner)`・
         `UiSystem::OpenWindow(…, owner)` は owner のスコープが所有(破棄で閉じる・コールバックは token で guard)。
         UiForEach: cursor fast path + 旧 key ハッシュ索引(遅延構築)= O(n)、Debug/Profile で重複 key assert。
      3. Command/Intent/Shortcut のコンテキストルーティング(Menu/Toolbar/ショートカット統合。C# の 3 層と同形)
         済(2026-08-28): `Commands/UiCommand.h`。UiCommandRegistry(定義・chord 割り当て・グローバルハンドラ、アプリに 1 つ=UiSystem::GetCommands)、
         UiCommandScope(部分木の文脈ハンドラ Execute/CanExecute/IsChecked)、UiCommandRouter(UiRoot ごと: focused→親→最前面レイヤー→グローバル、
         CanExecute でないものは外側へ譲る)。dispatcher: OnKeyEvent 未消費 → DispatchChord → ナビ。同期段は CanDispatchChord で消費判定。
         `Menu().CommandItem(id)`(ラベル/表記/有効/チェックをコマンドから)、`Button().Command(id)`、`CommandScope().Handle/HandleToggle`。
         TextBox は扱わないキー(Ctrl+S 等)を消費せず流す。InputRouter のショートカット表(console.toggle)は未統合(アプリ層のまま)。
      4. UiContext / UiTheme(型付き・状態別解決・cascade なし)/ LocalizedText の境界
      5. semantic tree のデータモデル(role/name/value/checked/expanded/selected/disabled/focus 順/bounds)
      ※ dirty 理由・signal 依存グラフ・lifetime owner 関係の可視化は各基盤の実装時に Inspector へ足す(完全版)
      ※ 線形走査は UiForEach 以外は実測後(FindRow は可視行のみ、ヒットテストは通常の保持ツリー探索)
M7  B10 DataGrid + B12 ColorPicker + B2 Numeric + B14 小物                           2〜3 週
M8  B13 DockHost + レイアウト保存 + 安定 UiId による state restoration(focus/scroll/tab/splitter)   2〜3 週
```

合計 4〜5 ヶ月(AI 併用前提、バグ出し込み)。M4 の実測結果で M5 以降の続行を判断する。

### M4 実装メモ(2026-08-27)

- ポップアップ層: `UiRoot::kPopupLayer`(=3)に `UiPopupHost` を遅延生成。各ポップアップは独立スコープでマウント。
  `ClosePopup` は即座に Collapsed(非表示・非ヒット)にし、破棄は次の `UpdateLayout` 先頭(`FlushClosed`)=配送中に閉じても安全。
  `GetTopmostLayer`(ナビ root)はポップアップ層を除外(ポップアップはモーダルスタックで扱う)。
- `UiPopupOptions.anchorWidget`: アンカーをウィジェットで与えると毎 Arrange でその矩形に追従(同フレーム内の未配置でも次で正しく並ぶ)。
- `OnLightDismiss(UiDismissReason)`: OutsideClick / Escape を区別。メニューは外クリック=連鎖全体、Escape=1 段。
- `UiWidget::OnFocusedTick(dt)`: フォーカス中ウィジェットだけ毎フレーム呼ぶ(キャレット点滅・多重クリック判定)。全ウィジェット tick は導入しない。
- `UiWidget::SetToolTip`: UiRoot がホバー元(文字列を持つ最寄りの祖先)を監視し、`SetToolTipDelay`(既定 0.5s)後に `UiToolTip` を非モーダル・ヒット透過で出す。押下/ホバー元の変化で消す。
- `UiCachedText`(Text/): 単発ラベルの整形キャッシュ(メニュー項目・タイトル用)。
- 検証: `ui.settings`(設定ウィンドウ)/`ui.settings.menu n`(メニューを開いた状態のスクリーンショット用)。
- M5(2026-08-27): `UiLayoutParams` に grid*/dock を追加(DSL `.GridCell()`/`.Dock()`)。`UiPanel::RemoveChildAt`。`TArray::Insert(T&&)`。
  ui.settings は DockPanel(上=メニューバー/下=フッター)+Splitter(左カテゴリ/右 TabControl)+Grid ページ+WrapPanel タグ構成。
  実機検証スクリプト: scratchpad の kbtest/menutest/m5test(SendInput。**SetProcessDpiAwareness(2) 必須**=座標が 1.5 倍で仮想化される)。
- M6(2026-08-27): `Model/UiSelectionModel`(インデックス選択・挿入/削除で追従)。`UiPointerEvent.modifiers` 追加。
  `UiWidget::WantsKeyboard()`(リスト/コンボはフォーカス中の全キーを受ける=ゲームへ流さない)。
  dispatcher: 配送中にフォーカスが動いた(ポップアップを開いた等)なら押下後のフォーカス設定で上書きしない。
  ui.settings に「リスト」タブ(10 万行 ListView + TreeView)と言語コンボ(検索欄)を追加。`ui.settings.tab n`。
  罠: ListView の望む高さを「全行ぶん」にすると、無制限な親(VStack)で可視行=全行になり仮想化が死ぬ
  (10 万行で 5 秒停止)。望む高さは defaultVisibleRows(8 行)まで。実サイズは PreferredSize/Grow/Stretch で決める。
  Grid の子は横方向に crossAlignment(既定 Start=望む幅)。伸ばしたい TextBox/Combo は `.Align(Stretch)`。
- A5(2026-08-27):
  - 複数窓: `UiSystem::OpenWindow(title, w, h, content)` → `UiWindowSurface`(窓 + 独自 UiRoot + DrawList + スケール)。閉じる=Hide してプール再利用
    (プレビュー窓と同じ流儀。swapchain を作り直さない)。× は InputRouter→UiInputBackend::OnCloseRequested が引き受ける。
    UiRenderer は `SetWindowGameUiSource(window, drawList, scale)` で窓ごとに GameUi パスを持つ(ImGui はオーバーレイ窓のみ)。
    入力は `UiInputBackend::Resolve(window)` で窓→UiRoot/スケール/直近マウス位置に振り分け。追加窓のカーソルは直接 SetCursorShape。
  - ネイティブダイアログ: `PlatformBaseApplication::ShowMessageBox / ShowOpenFileDialog / ShowSaveFileDialog / ShowFolderDialog`
    (Win32: MessageBoxW / IFileDialog。同期モーダル)。UI 側は `UiOpenDialog(root, desc, cb)`(UiPopup 枠+中央+backdrop、
    Esc=キャンセル、外側クリックでは閉じない、既定ボタンにフォーカス)と `UiOpenModal(root, content)`。`UiPopupPlacement::Center`、`UiPopupOptions.backdrop`。
  - OS D&D: Win32 `IDropTarget`(CF_HDROP、OleInitialize、窓ごとに RegisterDragDrop)→ `IWindowEventListener::OnFileDrag(FileDragEvent)`
    → InputRouter → UiInputBackend → `UiInputDispatcher::DispatchFileDrag`(同期。Enter で受け入れ先を探し、Over/Drop はそこへ、外れたら Leave)
    → `UiWidget::OnFileDrag`。受け皿ウィジェット `UiDropZone`(ハイライト・フィルタ・OnDrop)。ドラッグ元(IDropSource)は未。
  - 実機確認: サブ窓の表示/入力、UI ダイアログ、IFileDialog の表示まで。**エクスプローラからの実ドロップは手動確認待ち**(ロジックは単体テスト済)。
- 任意項目(M6 以降): HarfBuzz 14.x 同梱の experimental `harfbuzz-gpu`(Slug 帯法、HLSL 同梱、MIT 系)を `IUiFontProvider` の第 2 実装としてズーム UI/3D テキスト向けに検討。エディタ本体はビットマップのまま。

## 各段階の完了条件(共通)

- UiCoreTests に headless テスト(FakeFontProvider で描画非依存の部分/実 provider でテキスト部分)。
- 既存 12 ウィジェット・DSL・`UiLayoutSerializer` の回帰なし(既存テスト緑)。
- `/WX` 維持、外部ヘッダは `ZEN_THIRD_PARTY_INCLUDES_START/END`。
- std::function 不使用(InplaceFunction / TDelegate)。

## 主なリスク

| リスク | 手当 |
|---|---|
| IME の挙動差(MS-IME / Google 日本語入力 / ATOK) | M3 で 3 種を手動確認。候補窓位置と WM_CHAR 二重入力は既知の罠として先に潰す |
| レイヤー粒度の設計ミス(細かすぎ=メモリ、粗すぎ=再記録過多) | 自動ではなく明示配置。`ui.stats` で常時観測 |
| FreeType/HarfBuzz のビルド(MSVC v145・PCH・/WX) | M0 で単独ビルド確認。両方とも C なので警告は境界マクロで隔離 |
| 複数窓 × スワップチェーン × vsync | 既知([frame-pacing-vsync-multiwindow])。エディタ窓は vsync OFF |
| HUD 用途との API 分岐 | 新規はすべて追加。既存シグネチャは変えない |
