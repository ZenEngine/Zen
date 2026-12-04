# CodeMetrics(C++ ソースの構造の上限)

状態: **実装済み**(2026-12-02。`Verify.ps1` の presubmit 段に結線。CI のジョブは書いたが CI 上での実行は未確認)。
道具は `Engine/Tools/ZenCodeMetrics`(C# の CLI `zen-codemetrics`)。上限の真実は `Engine/Tools/ZenCodeMetrics/metrics.json`。

## 0. 目的

`EngineLoop.cpp` は 3,534 行・`Tick` が 661 行・`#include` が 93 本・コンソールコマンド用のグローバル変数が 18 個まで育った。
1 回の変更はどれも小さく(コマンドを 1 つ足す・起動引数を 1 つ足す・フレームの手順に数行足す)、レビューでは止まらなかった。
規約に「長い関数を書かない」と書いても、**今より少し長くする変更**は毎回通る。

そこで、形を数値で測り、**増やす変更を機械的に落とす**。

- 既存の負債では赤くしない: 上限を超えているファイルは今の値を記録し(baseline)、そこから増えた時だけ落とす。
- 新しく作るファイルは上限を守る(記録が無いので、超えたら落ちる)。
- 減らしたら記録も下げる(戻りを防ぐ)。記録を増やすのは上限を緩めるのと同じ扱いで、ユーザーの承認が要る。

差分の追加行を見る presubmit(`Docs/Design/Presubmit.md`)とは見る物が違う: あちらは「書いてはいけない書き方」、
こちらは「ファイル全体の形」。形は追加行だけを見ても分からないので、こちらは毎回ツリー全体を測る(2 秒程度)。

## 1. 測るもの

| 規則 | 測るもの | 上限(.h / .cpp) | 何の印か |
|---|---|---|---|
| `file-lines` | ファイルの行数 | 1000 / 2000 | 1 つのファイルに複数の責務が入っている |
| `function-lines` | そのファイルで一番長い関数の行数 | 80 / 150(テストは 300) | 手順と中身が 1 つの関数に混ざっている |
| `includes` | `#include` の本数 | 20 / 40 | そのファイルが多くのモジュールの詳細を知っている |
| `globals` | 名前空間スコープの書き換えられる変数の数 | 0 / 4 | 持ち主のいない状態(初期化順・寿命・テストのしにくさ) |
| `unparsed` | 括弧の対応が取れなかったファイル | 0 | 計測できない(= ほかの規則をすり抜ける) |

- 対象は `Engine/Sources` と `Engine/Plugins` の `.h` / `.cpp`。生成物(`**/Generated/**`・`*.generated.*`・`*.g.h`)と
  `Thirdparty`・エディタ(C#)は外す。
- `globals` は、登録のための定義(`ConsoleCommand`・`CVarInt` など。`metrics.json` の `ignoreGlobalTypes`)と
  `const` / `constexpr` を数えない。数えるのは「あとから書き換えられる値」。
- テスト(`*Tests/**`)は `function-lines` だけ 300 に緩める(準備 → 実行 → 検証を 1 つの TEST に書くため)。

## 2. 判定(ラチェット)

ファイルごと・規則ごとに、計測値 `v`、上限 `L`、記録 `B`(baseline.json。無ければ「記録なし」)で決める。

| 状態 | 結果 |
|---|---|
| `v <= L` | 通る |
| `v > L`、記録なし | **違反**(上限を超える新しいファイル、または上限を初めて超えた) |
| `v > L`、`v > B` | **違反**(記録から増えた) |
| `v > L`、`v <= B` | 通る(既存の負債)。`v < B` なら「引き締められる」と知らせる |

- `update-baseline` は記録を**下げる・消す**だけ行う。増加や新規の記録は `--accept-increase` を付けた時だけ(ユーザーの承認が要る)。
- 違反の報告は `path:line: [規則] 内容(上限 N、記録 M から増加)。次にどうするか` の 1 行。「次にどうするか」は
  `metrics.json` の `advice`(パスごとに上書きできる。`EngineLoop*.cpp` には専用の文面を置いた)。
- 終了コード: 0 = 違反なし、1 = 違反あり、2 = 道具のエラー(設定が壊れている・読めないファイル・対象 0 件)。黙って SKIP しない。

## 3. 上限の根拠

Zen 自身の分布(2026-12-02、`zen-codemetrics stat Engine/Sources`。生成物とテストを含む生の値)から、
**上位 1% 付近**に上限を置いた。ほとんどのファイルは今の書き方のまま通り、外れ値だけが記録に入る。

| 規則 | 拡張子 | 母数 | 中央値 | p90 | p99 | 最大 | 上限 |
|---|---|---|---|---|---|---|---|
| file-lines | .h | 850 ファイル | 66.5 | 270 | 1069 | 19959(生成物) | 1000 |
| file-lines | .cpp | 1041 ファイル | 185 | 648 | 2463 | 12074(テスト) | 2000 |
| function-lines | .h | 5135 関数 | 1 | 10 | 37 | 162 | 80 |
| function-lines | .cpp | 10890 関数 | 13 | 50 | 177 | 811 | 150 |
| includes | .h | 850 ファイル | 4 | 10 | 21 | 34 | 20 |
| includes | .cpp | 1041 ファイル | 8 | 24 | 42 | 66(生成物) | 40 |
| globals | .cpp | 1041 ファイル | 0 | 0 | 8 | 24 | 4 |

- 導入時点の記録(baseline)は 145 件。`EngineLoop.cpp` の整理(§5)の後は 141 件(`EngineLoop*.cpp` は記録に 1 件も残っていない)。
- 上限を下げたい時は、先に `stat` で分布を取り、記録が何件増えるかを見てから決める。

## 4. 解析の方法と限界

C++ を構文解析しない(ビルド環境なしで 2 秒で終わらせるため)。字面から次の順に求める。

1. コメント・文字列・文字リテラル・生文字列・プリプロセッサ行を空白に置き換える。`#if` は最初の枝だけを読む(`#if 0` は `#else` 側)。
2. `{` を、直前の字面から 名前空間 / 型 / 関数 / ブロック / 初期化子 に分類しながら入れ子を追う。
3. 関数 = 名前空間か型の直下で開いた「関数」の `{` から対応する `}` まで。行数は開始行から終了行まで(コメントと空行を含む)。
4. グローバル変数 = 名前空間の直下の `;` で終わる宣言のうち、`(` を持たず、`const` / `constexpr` / `using` / `extern` などで始まらないもの。

限界:

- マクロが括弧を隠す・`#if` の両方の枝に同じ `{` がある、という書き方は括弧が合わなくなる。その時は `unparsed` で落とす
  (黙って 0 と数えない)。
- ラムダは外側の関数の一部として数える(ラムダの中だけが長い場合も、外側の関数の長さになる)。
- 関数の「複雑さ」(分岐の数・入れ子の深さ)は測っていない。長さは複雑さの粗い代わりで、誤検知が少ないので最初の規則にした。
- 解析の正しさは `zen-codemetrics selftest`(解析とゲートの自己テスト)で守る。誤検知を見つけたら、まず自己テストに例を足す。

## 5. EngineLoop の整理(最初の適用例)

上限を入れただけでは既存の `EngineLoop.cpp` は記録に入るだけなので、導入と同時に分けた。動作は変えていない(移動と関数への切り出しだけ)。

| ファイル(`Engine/Sources/Entry/Private`) | 中身 |
|---|---|
| `EngineLoop.cpp` | `Tick`(1 フレームの手順を、段の関数の並びとして書く)と、その段 |
| `EngineLoopInit.cpp` | `PreInit`(起動の手順の並び)・起動の段・`Shutdown` |
| `EngineLoopWorld.cpp` | per-world サブシステムの標準セットの登録と初期化 |
| `EngineLoopWindow.cpp` | メインのビューポート・窓・UI・入力の生成と結線 |
| `EngineLoopFrame.cpp` | ゲーム側 → 描画側の受け渡し(`ExtractFrame`・描画の連鎖・結果の配送) |
| `EngineLoopPlay.cpp` | Play の開始と終了・視点の所有者の切替 |
| `EngineLoopAutomation.cpp` | 無人実行(`--exec-at`・`--screenshot-*`・`--exit-frame`・`--pick-frame`) |
| `EngineLoopRenderChain.h` | 描画の連鎖のスレッドと受け渡しの状態 |
| `FramePhaseTimer.{h,cpp}` | フレーム位相ごとの CPU 時間(`stats.FramePhases`) |
| `EngineViewPresentation.{h,cpp}` | 画面フェードと見え方の先読み(`screen.fadeout` / `screen.fadein` もここ) |
| `EngineConsole.{h,cpp}` | コンソールコマンドが操作する対象(1 つの構造体)と、コマンドが置く要求の入口 |
| `PlayConsole.cpp` / `CameraConsole.cpp` / `ViewportConsole.cpp` / `DevConsole.cpp` | 開発用のコンソールコマンド |

整理の前後(`EngineLoop.cpp` → 分けた後の `EngineLoop*.cpp` の最大):

| | 前 | 後 |
|---|---|---|
| ファイルの行数 | 3534 | 730 前後(最大) |
| 一番長い関数 | 661(`Tick`) | 150 未満(`Tick` は 136) |
| `#include` | 93 | 40 以下 |
| グローバル変数 | 18 | 各ファイル 0〜1 |

守る形(AGENTS.md §3 に規約として書いた):

- `EngineLoop` は合成ルート。持つのは「何を作るか」と「どの順に呼ぶか」だけ。`Tick` と `PreInit` は、関数名の並びとして読めるようにする。
- コンソールコマンドは機能側のファイル(`*Console.cpp`)に置く。コマンドは `EngineLoop` の中身に触らない:
  `EngineConsoleTargets`(対象)を使うか、要求を置いて `Tick` に取り出させる。
- 起動引数の解釈は、その引数を使う機能の段に置く(`PreInit` に直接書かない)。

## 6. 運用

- `.\Verify.ps1` の presubmit 段が、ビルド → 自己テスト → `check` を走らせる(`dotnet` が要る。無ければ失敗)。`-SkipPresubmit` で一緒に飛ぶ。
- 単体で回す時:
  - `dotnet build Engine/Tools/ZenCodeMetrics/ZenCodeMetrics.csproj -c Release`
  - `dotnet Engine/Tools/ZenCodeMetrics/bin/Release/net10.0/zen-codemetrics.dll check --root . --config Engine/Tools/ZenCodeMetrics/metrics.json`
- 違反が出たら、ファイルを分ける・関数を割る・置き場所を変える、で直す。記録を増やして通さない。
- 記録より減ったら `update-baseline` を走らせて `baseline.json` をコミットに含める。
- 分布を見る: `zen-codemetrics stat <dir> --metric function-lines`(`--json` で機械可読)。

## 7. 今後の候補

- 入れ子の深さ・分岐の数(関数の複雑さ)。
- モジュール間の依存の向き(下位のモジュールが上位を `#include` していないか)。今は Sharpmake の依存宣言が担っている。
- コメントの量と中身は測らない(機械で良し悪しを決められない)。規約(AGENTS.md §3)とレビューで扱う。
