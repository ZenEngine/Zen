# Content Browser アドレスバー仕様

対象: `ZenEditor.ContentBrowser` のパンくず部分 (`ContentBrowser.axaml` 上段 / `ContentBrowserViewModel.Breadcrumbs`)。
現状は「ラベルボタン + 静的な `›`」の羅列。これを Windows Explorer と同等の**アドレスバー**へ引き上げる。

## 1. ゴール

| # | 機能 | Explorer 相当 |
|---|------|---------------|
| G1 | セグメントクリックでそのフォルダへ移動 (現状維持) | ○ |
| G2 | 区切り `›` がドロップダウン。**そのセグメント直下の兄弟フォルダ**一覧を出し、選ぶと移動 | ○ |
| G3 | 空き領域クリック (または右クリック「パスを編集」) でテキスト編集モードへ。パスを直接入力して `Enter` で移動 | ○ |
| G5 | 幅が足りないときは左側 (ルート側) を `«` にまとめる。`«` クリックで畳まれたセグメント一覧 | ○ |
| G7 | 右クリック: 「パスをコピー」「パスを編集」 | ○ |

非ゴール (決定済み): オートコンプリート、`Ctrl+L`/`F4` のキーバインド、最近訪れたフォルダのドロップダウン、
エクスプローラの「上へ」ボタン (ツリー側にある)、OS パスの表示 (仮想パスのみ)。

## 2. モデル

### 2.1 パス規約
- 仮想パス。ルート `/`、区切り `/`、末尾スラッシュなし (`/Game/Props/Chairs`)。
- ルートセグメントのラベルは現状 `"Content"` 固定 → **`ContentSourceRegistry.Roots` を使い、ルート直下はソース名で表示**。`/` 自体は「Content」ラベルのままとし、その `›` で各ルート (`Game`, `Engine`, …) を列挙する。

### 2.2 ViewModel

`ContentBrowserViewModel` に直接持たせる (履歴・ツリー同期と密結合なので分離しない)。純ロジックは `AddressPath` (静的) と
`BreadcrumbPanel` (Avalonia Panel) に切り出してテスト可能にする。

```
ContentBrowserViewModel
  ObservableCollection<BreadcrumbSegment> Breadcrumbs        // 全セグメント (畳む判断はビュー側の BreadcrumbPanel)
  ObservableCollection<BreadcrumbSegment> CollapsedBreadcrumbs // « にまとめた分 (ルート側から)。パネルの HiddenCount から更新
  bool   IsEditingPath
  string EditPathText
  string? EditPathError                                       // 非 null なら赤枠 + ツールチップ
  ICommand NavigateToPath(string)
  ICommand BeginEditPath / CommitEditPath / CancelEditPath / CopyCurrentPath
  IReadOnlyList<BreadcrumbSegment> GetChildFolders(BreadcrumbSegment)  // G2 のドロップダウン内容 (遅延)

BreadcrumbSegment
  string Label, Path
  bool   IsCurrent              // 末尾セグメント (強調表示)
  bool   HasChildren            // › を出すか (子フォルダがなければ無効)
  bool   IsOnCurrentPath        // ドロップダウン内で「今いる経路上」の強調に使う
```

- 子フォルダ列挙は `ContentSourceRegistry.GetFolders(path)` を**開いた時点で**呼ぶ (事前に全階層は取らない)。
  `/` の子は `ContentSourceRegistry.Roots`。
- ドロップダウン内で現在パス上にあるフォルダ (次セグメント) は太字で示す。
- 兄弟が 0 のときは `›` を無効表示 (グレー) にする。Explorer と同じ。

### 2.3 編集モード (G3)
- 入りかた: セグメント以外の空き領域クリック、右クリック「パスを編集」。
- 入った瞬間に `EditPathText = CurrentPath` を全選択。
- `Enter`: 正規化 (`\`→`/`, 連続 `/` 圧縮, 末尾 `/` 除去, 先頭 `/` 補完) → ソースを辿って存在チェック (大小文字無視、
  実フォルダ名に寄せる) → 存在すれば `NavigateTo`。存在しなければ TextBox を赤枠 + ツールチップ「フォルダが見つかりません」で編集モード継続。
- `Esc` / フォーカス喪失: 変更破棄して表示モードへ。
- アセットのパス (`/Game/Props/Chair.znasset` 等) が入力されたら親フォルダへ移動し、そのアセットを `RevealAsset` で選択する。

### 2.4 オーバーフロー (G5)
- 表示幅を計測し、右端 (現在フォルダ) を必ず残して左から `Collapsed` へ移す。ScrollViewer による横スクロールは廃止。
- `Collapsed` が非空なら先頭に `«` ボタン。ドロップダウンにルート側からの順で列挙。
- 現在フォルダのラベルすら入らないときはラベルを `…` 省略 (TextTrimming)。

## 3. 表示・操作まとめ

```
[‹][›] [«▾] Content › Game › Props › Chairs
              │        │      └ クリック=移動 / › =子フォルダ一覧
              │        └ ルート一覧 (Game/Engine/…)
              └ 畳まれたセグメント
   (空き領域クリック)
[‹][›] [ /Game/Props/Chairs                                          ] ← TextBox
```

- ホバー: セグメント・`›` 個別にハイライト。Explorer 同様、セグメント本体と `›` は隣接するが別ボタン。
- ドロップダウン開閉中に別の `›` にホバーしたら**そちらへ切り替える** (Explorer/メニューバー挙動)。
- 現在フォルダの D&D 対象: セグメントへアセット/フォルダをドロップで移動 (既存の移動処理を再利用。Phase 2)。

## 4. キー (編集モード中のみ)

| キー | 動作 |
|------|------|
| `Enter` | 確定 |
| `Esc` | 取消 |

グローバルなキーバインドは設けない。

## 5. 実装

1 回で G1/G2/G3/G5/G7 を実装する。セグメントへの D&D は将来。

## 6. テスト

- パス正規化 (`\`, 連続 `/`, 末尾 `/`) と解決 (大小文字寄せ、アセットパス→親フォルダ+アセット、不在→null) の純関数テスト。
- オーバーフロー計算 (`BreadcrumbPanel.ComputeHiddenCount`: 幅リストを渡して畳む個数を決める純関数) のテスト。
