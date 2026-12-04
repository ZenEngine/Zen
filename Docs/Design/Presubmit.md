# Presubmit(規約の機械チェック)と uv の導入 — 計画

状態: 段 1・段 2 は **実装済み**(2026-10-02。CI 上での実行は未確認)。段 0(CI のビルドエラー)は原因未確認。
実装で計画から変えた点は §8。規則の真実は `Engine/Tools/Presubmit/rules.toml`(この文書の §4.6 の表は起草時のもの)。

## 0. 目的

AGENTS.md の規約(素の `int` 禁止・`std::function` 禁止・固定パス禁止 …)は今は「読んで守る」だけで、
破っても何も落ちない。AI エージェントは長い作業の途中で規約を落としやすく、レビューで毎回拾うのは高くつく。
**差分の追加行だけ**を機械的に検査する presubmit を作り、Verify.ps1 と CI のゲートにする。

方針(大規模プロジェクトの教訓):
- 差分の行だけを見る。既存の負債で赤くしない(全体に掛けると警告が溢れて誰も見なくなる)。
- 誤検知の少ない規則だけ入れる。誤検知が出る規則は直すか外す。正規表現で確実に拾えないもの(`nonuniform` など)は
  入れない(GBV・RenderCheck の担当)。
- 規則ごとに「当たるべき例/当たってはいけない例」を持ち、わざと壊すと落ちることを自己テストで確かめる。
- 黙って SKIP しない。基準リビジョンが引けない・設定が壊れている・uv が無い、は失敗にする。

実装言語は Python(標準ライブラリのみ)。既存の `Engine/Tools/ClangTidy/clang_tidy_diff.py` と揃え、
エンジン/エディタのビルドから独立させる(ビルドが壊れていても、エディタ起動中の `LNK1104` でも動く)。
起動は uv(版を固定して Python を確実に引く)。

## 1. 段階

| 段 | 内容 | 完了条件 |
|---|---|---|
| 0 | CI のビルドエラーを直す | 4 構成(Debug/Profile/Retail/Asan)の CI が緑 |
| 1 | uv を ZenDeps で配る + 差分モジュール共通化 + 既存 Python を uv 経由に | Setup 後に `Engine/Thirdparty/uv/uv.exe` があり、CI の clang-tidy ジョブが uv で動く |
| 2 | presubmit v1(規則表 + 自己テスト)を Verify.ps1 と CI に結線 | 自己テスト緑、わざと違反を入れると Verify / CI が赤 |
| 3 | 仕上げ(任意の pre-commit フック・規則追加) | — |

## 2. 段 0: CI のビルドエラー

- 現状: **原因未確認**。このマシンに `gh` が無く、リポジトリが非公開なので API からもログが読めない。
  ログを入手する(ユーザーに貼ってもらう、または `winget install GitHub.cli` → `gh auth login` → `gh run view --log-failed`)。
- CI のトリガは `main` への push と `main` 向け PR だけ。作業ブランチ(`auto/2026-09-30`、main より 228 コミット先)は
  PR を出すまで CI が回らない。どの run(main / どの PR)が落ちているかを最初に特定する。
- 推測(未確認)の候補: ローカルの Verify.ps1 は既定 Debug なので、Profile / Retail / Asan だけで出るエラー
  (assert が消えて未使用変数が `/WX` で落ちる、など)が溜まっている可能性。CI は `Rebuild` なので unity / PCH の
  状態差もありうる。
- 確認済みの欠陥: `clang-tidy` ジョブの Setup には `GH_TOKEN` が渡っていない(`Windows.yml` の build ジョブは 33 行で渡す)。
  Setup は非公開の ZenThirdparty も取得するので、ランナーに別の認証が無ければこのジョブは Setup で落ちる
  (PR の CI 失敗の一因かは未確認)。build ジョブと同じ `env` を足す。
- 進め方: ログ → 該当構成をローカルで `msbuild /t:Rebuild` して再現 → 修正 → Verify.ps1(該当構成)→ CI で確認。
- この段の修正は presubmit とは別コミットにする。

## 3. 段 1: uv の導入

### 3.1 配布は ZenDeps.json(LLVM と同じ流儀)
- `ZenDeps.json` に `uv` パッケージを足す。公式リリースの `uv-x86_64-pc-windows-msvc.zip` を版固定 + SHA512 で取得し、
  `Engine/Thirdparty/uv/` に展開する(zip 内のフォルダ構成と `StripComponents` の要否は実物で確認する)。
  SHA512 は公式の sha256 とは別に自分で計算して記入する。
- グローバルインストール(winget / インストーラ)には頼らない。版がマシンごとにずれる・PATH 依存になるため。
- Setup.bat は `ZenDependencies install` の後に `"%~dp0Engine\Thirdparty\uv\uv.exe" --version || goto :fail` を足す
  (配置されたことの確認。失敗は終了コードで返す既存の流儀)。

### 3.2 Python の版
- 結線するスクリプト(presubmit 一式と `clang_tidy_diff.py`)の先頭に PEP 723 のメタデータ
  (`requires-python = ">=3.11"`、標準ライブラリだけなので `dependencies = []`)。
  3.11 以上なのは規則表を TOML(標準の `tomllib`)で書くため。
- 実行は `uv run --script <file>`。合う Python が無ければ uv が取得する(初回だけネットワーク)。
  uv の Python・キャッシュの置き場所は uv の既定に任せる(こちらでパスを決め打ちしない)。
- **`python` への自動フォールバックはしない**。uv は Setup が必ず配置するので、無ければ「Setup.bat を実行」と出して失敗する。
  フォールバックを持つと、版のずれと `WindowsApps\python.exe`(Store へ飛ばすだけのスタブ)を踏む経路が残る。
  (以前の会話の「uv が無ければ python」案はこれで撤回する。)

### 3.3 既存スクリプトの移行
- `clang_tidy_diff.py` に PEP 723 ヘッダを足す。CI の 2 か所(`Windows.yml` の clang-tidy / include-cleaner)を
  `python ...` → `Engine/Thirdparty/uv/uv.exe run --script ...` に変える(このジョブは Setup を走らせるので uv は配置済み。
  ただし段 0 の `GH_TOKEN` 欠落を先に直す)。
- **`clang_tidy_diff.py` の「失敗なのに成功」を直す**(既存の欠陥。確認済み):
  - 76 行で clang-tidy の終了コードを見ず、出力に `: (warning|error): ` が無ければ成功扱い。クラッシュ・起動失敗が
    「指摘はありません」で緑になる。また `--report-only` は解析失敗(コンパイルエラー)も「指摘」として 0 で返す。
    → **終了コードを優先する**。`.clang-tidy` は `WarningsAsErrors: ''` なので、指摘だけなら clang-tidy は 0 で終わる。
    よって **非ゼロ終了は診断行の有無にかかわらず解析失敗**(チェック名付き warning を出した後のクラッシュも含む)。
    0 終了でも `[clang-diagnostic-error]` の行があれば解析失敗。それ以外のチェック名付き warning/error が **指摘**。
    解析失敗は `--report-only` でもツールエラー(終了コード 2)。将来 `WarningsAsErrors` を使うなら、この分類を見直す。
    自己テスト: 偽 clang-tidy で「何も出さず非ゼロ」「チェック名付き warning を出してから非ゼロ」→ どちらもツールエラー。
  - CI は `git diff ... | python ...` のパイプで、`git diff` の失敗が空入力 = 成功に化けうる。→ 差分はスクリプト自身が
    `--base <sha>` から取る。パイプ入力は廃止。
  - 既存の差分パーサは Git が引用符付きで出すパス(`+++ "b/…"`。日本語・空白・引用符を含む名前)を復元せず、
    拡張子判定に外れて「対象なし = 成功」になる。→ git は `-c core.quotePath=false` で呼び、それでも引用されるパス
    (引用符・`\`・制御文字を含む)は C 形式のエスケープを復元する。差分に出たのに読めない対象はツールエラー(黙って除外しない)。
  - **差分モジュールの共通化はこの段で行う**(`Engine/Tools/Python/zen_diff.py`)。段 2 の presubmit はこれを使う。
    単体テスト: 日本語・空白・引用符を含むパス、削除だけの hunk、新規ファイル、リネーム。
- `Docs/Baselines/Terrain/flip_compare.py` は numpy / Pillow / flip_evaluator に依存する手動ツールなので、今回は移行しない
  (移すときは実際の依存を PEP 723 に宣言する)。

## 4. 段 2: presubmit v1

### 4.1 置き場所
```
Engine/Tools/Presubmit/
  presubmit.py        # 入口(差分の取得・ファイルの字句処理・規則の適用・報告)
  rules.toml          # 規則表(ID・対象パス・パターン・理由・代替・当たる例/当たらない例)
  test_presubmit.py   # 自己テスト(unittest)
```

### 4.2 差分の取り方(モード)
| モード | 用途 | 対象 |
|---|---|---|
| `--base <rev>`(既定 `HEAD`) | Verify.ps1(ローカル) | `git diff -U0 <rev>`(作業ツリー)+ 未追跡の新規ファイル全行 |
| `--base <sha> --head <sha>` | CI(PR は base.sha、main への push は before) | `git diff -U0 <base>...<head>` |
| `--staged` | 任意の pre-commit フック | `git diff -U0 --cached` |
| `--all <path>...` | 規則の誤検知調査・負債の計測(ゲートしない) | ファイル全行 |

- ローカル既定を `HEAD` にするのは「今の作業で触った分」を見るため。main からの差分にすると、作業ブランチの
  過去コミット全部が対象になり初回から大量に出る。
- 未追跡ファイルは `git ls-files --others --exclude-standard`。AI が作る新規ファイルは未追跡のことが多いので必須。
- 並行セッションの未コミット変更も対象に入る。報告はファイル単位なので、自分の分かは報告側で判断する。
- 基準リビジョンが解決できない・git が無い → 終了コード 2(ツールエラー)。黙って 0 にしない。

**本文の取得元は差分と同じ状態にする**(差分は index、本文は作業ツリー、のような食い違いで見逃さないため):

| モード | 差分 | 本文(字句処理・抑止の読み取り) | 規則表 |
|---|---|---|---|
| `--staged` | `--cached` | index の blob(`git show :<path>`) | 作業ツリーの `rules.toml` |
| `--head <sha>` | `<base>...<head>` | `<head>` の blob(`git show <head>:<path>`) | `<head>` の `rules.toml` |
| `--base <rev>`(作業ツリー) | `git diff <rev>` | 作業ツリーのファイル | 作業ツリーの `rules.toml` |

- 作業ツリーの場合は検査中に並行セッションが書き換えうる。**対象ファイル全体を読む → `git diff` → もう一度全体を読む**の順で、
  前後のファイル全体のハッシュが一致したものだけを検査する(`+` 行だけの比較では、直前行の抑止コメントや前方のブロック
  コメントの変化を見逃すため)。不一致なら全体を取り直す(1 回)。それでも不一致ならツールエラー。
- 自己テストに「部分 stage(index に違反、作業ツリーでは修正済み)」→ `--staged` で検出、を入れる。

### 4.3 字句処理
- 差分の行だけを見ると、ブロックコメントの途中かどうかが分からない。**ファイル全体を読み、コメントと文字列リテラルを
  空白で塗りつぶしてから(行番号は保つ)変更行に規則を当てる**。
- 字句処理は言語ごと: C/C++/Slang(`//` `/* */` `"..."` `'...'` `R"x(...)x"`)、C#(`//` `/* */` `"..."` `@"..."` `$"..."` `"""..."""`)、
  PowerShell(`#` `<# #>` の簡易版)。完全な構文解析はしない。
- 規則ごとに「コメント・文字列を塗る前の生の行に当てる」か「塗った後に当てる」かを選べる(固定パスは文字列の中を見たい、
  `int` はコメントを無視したい)。

### 4.4 抑止
- 同じ行か直前の行に `presubmit-allow(<規則ID>): <理由>` を書くと、その行のその規則だけ抑止する。
  コメント記法は言語に合わせる(`// presubmit-allow(...)`、`# presubmit-allow(...)`)。
- 理由が空・規則 ID が存在しない抑止は、それ自体を違反にする。
- 報告の最後に、今回の差分で使った抑止の件数を出す(抑止の乱用が見えるように)。

### 4.5 対象外
- `Engine/Thirdparty/**`、`Engine/Tools/Sharpmake/**`、`Engine/Sources/Editor/Avalonia.Controls.TreeDataGrid/**`、
  `*.generated.*`、`Engine/binaries/**`、`Engine/Intermediate/**`、`Saved/**`、`.codex-build/**`、`tmp/**`(作業用の置き場。調査・計測の出力にマシンの絶対パスが入る)。
- 既知のテキスト拡張子(`.h .cpp .inl .slang .cs .xaml .ps1 .bat .py .toml .json .yml .md .sharpmake.cs` …)は、
  NUL や UTF-16 の BOM を含めば **`text-utf8` 違反**にする(UTF-16 で保存されたソースをバイナリとして素通りさせない)。
  バイナリ判定(NUL を含む → 対象外)はそれ以外の拡張子にだけ使う。
- 対象外の一覧は `rules.toml` の先頭に置く。

**C++ 規則の対象ルート**(自前の C++ 全部): `Engine/Sources/**`(`Editor/` を除く)、`Engine/Plugins/**`(`Native/` と `Tests/` の両方。
プラグイン同梱のサードパーティは今は無い。入れるときは対象外一覧へ足す)、
`Engine/Tools/**`(Sharpmake を除く)、`Samples/**`。規則ごとの絞り込みは表の「対象」列。

### 4.6 v1 の規則(AGENTS.md から、grep で誤検知が少ないものだけ)

| ID | 対象 | 検出 | 根拠 |
|---|---|---|---|
| `cpp-no-plain-int` | C++ 全ルート | 塗った後のトークンで判定: `int`、`short`、`long`(`long double` は除く)、単独の `unsigned` / `signed`(後ろが `char` のときは除く)。`unsigned long long` も当たる。`main` の署名や Win32・サードパーティのコールバックで必要なら抑止 | §3 |
| `cpp-no-std-function` | C++ 全ルート。`Engine/Tools/**`(ホストツール = ランタイム外)は除く | `std::function`。テストは対象に含め、AGENTS.md の例外(テストの一時引数)は抑止+理由で表す(機械では一時引数かを判定できないため) | §3 |
| `cpp-no-std-clock` | C++ 全ルート | `std::chrono::(steady|system|high_resolution)_clock` | §3 時間 |
| `cpp-no-stderr-direct` | C++ 全ルート | `fprintf\s*\(\s*stderr`、`std::cerr`、`fputs(... stderr)` | §3 stderr |
| `cpp-no-win32-a-api` | C++ 全ルート | 代表的な A 版 API の一覧(`CreateFileA`、`LoadLibraryA`、`GetModuleFileNameA`、`MessageBoxA`、`OutputDebugStringA` …)。一覧で持ち、汎用の `\w+A\(` にはしない(一覧に無い A 版は見逃す=保証外と明記) | §3 W 版 |
| `no-local-pi` | C++ / Slang(`MathUtility.h` と `ZnShaders/Core/Math` を除く) | `PI` / `kPi` などの定数定義、`3\.14159` リテラル | §3 数学 / §4 |
| `no-env-fixed-path` | コード・スクリプト・CI・テスト(`.md` を除く)。C++/C#/Slang は文字列リテラルとコード部分(コメントは見ない)、`.ps1 .bat .yml .json .toml` はコメント以外の全行 | ドライブ文字の絶対パス一般: `[A-Za-z]:` の後に区切り `(\\\\|\\|/)`(C++ のエスケープ `\\` を含む)。ディレクトリ名は限定しない。加えて `Program Files`、`AppData`、`\Users\<名前>`、MSYS 形式 `/[a-z]/`(`.sh` のみ)。`%ProgramFiles%`・`${env:...}`・`$PSScriptRoot` 由来は当たらない。パス処理そのもののテスト(例: `PathsTest.cpp:65` の正規化入力)は抑止+理由 | §7 |
| `no-product-style-comment` | コード(コメントの中だけを見る) | `(UE|Unreal|Unity|Godot)\s*(風|ライク|相当|like)` | §7 引用 |
| `cpp-public-header-comment-markup` | 公開ヘッダ(`Engine/Sources/**/Public/**`・`Engine/Plugins/**/Public/**` の `.h .hpp .inl`。コメントの中だけを見る) | `**太字**` と `→`。括弧の補足・文体・`@param` を足す条件は機械では見ない(レビューの担当) | §3 コメント |
| `cs-no-view-vm-backdoor` | `Engine/Sources/Editor/**/*.cs` | `EditorTabWindow\.Find\(` | §5 |
| `cs-observable-property-partial` | 同上 | `[ObservableProperty]` の次の宣言行が `partial` プロパティでない(フィールドに付いている) | §5 |
| `ps-write-encoding` | `*.ps1` | `Set-Content` / `Add-Content` / `Out-File` に `-Encoding` が無い(出力側) | §6 |
| `ps-read-encoding` | `*.ps1` | `Get-Content` に `-Encoding` が無い(入力側。5.1 は ANSI = CP932 で読むので、UTF-8 のソースを誤読して正しい UTF-8 で書き戻す = 文字化けが `text-utf8` をすり抜ける) | §6 |
| `text-utf8` | 既知のテキスト拡張子の変更ファイル | UTF-8 として不正、NUL を含む、UTF-16 の BOM | §6 |

`no-env-fixed-path` の `hit` / `miss` には少なくとも次を入れる: hit = `"E:\\Zen\\file"`、`"D:/Work/Zen/file"`、`C:\Program Files\...`(.ps1)、
`/c/Users/x`(.sh)。miss = `${env:ProgramFiles(x86)}\...`、`$PSScriptRoot\Engine`、`u8"Saved/Logs"`、コメント中の例、URL の `https://`。

**保証範囲の外**(規則表に書いて明示する。規約の適用範囲は狭めない): AGENTS.md §6 の「PowerShell 5.1 の Get-Content/Set-Content
でソースを書き換えない」は、その場のコマンドにもコミットされる `.ps1` にも掛かる。presubmit が機械で拾えるのは
`.ps1` の `-Encoding` 欠落(読み・書き両側)と、壊れた結果のうち不正な UTF-8 になったものだけ。両側に `-Encoding` を付けて
ソースを書き換える `.ps1`、その場のコマンドで正しい UTF-8 のまま化けたものは拾えない。`.ps1` の書き込み先がソースかどうかは
静的に判定できず、`Set-Content` 全面禁止はログ出力などの正当な用途で誤検知が多いので、この部分はレビューの担当とする。

入れないもの(理由): `nonuniform` の付け忘れ(文脈依存で正規表現では無理 → GBV)、サードパーティ include の
`ZEN_THIRD_PARTY_INCLUDES_START` 漏れ(どれがサードパーティかの判定が要る → 段 3 で検討)、`ZEN_IMPLEMENT_MODULE` の
1 回性(ツリー全体の検査で差分ではない → リンカ/既存の仕組みで足りているか段 3 で確認)。

### 4.7 報告と終了コード
- 1 行 1 件: `path:line: [規則ID] メッセージ(代替: …)`。GitHub Actions 上(`GITHUB_ACTIONS` あり)では `::error file=…,line=…::` も出す。
- 終了コード: 0 = 違反なし、1 = 違反あり、2 = ツールエラー(設定不正・git 不在・基準リビジョン不明)。
- stdout は UTF-8 に固定する(`sys.stdout.reconfigure(encoding="utf-8")`。CP932 コンソールで化けないか実機で確認)。

### 4.8 自己テスト
- `rules.toml` の各規則に `hit = [...]`(当たるべき行)と `miss = [...]`(当たってはいけない行: コメント中・文字列中・
  似た名前)を書く。`test_presubmit.py` が全規則について両方を確かめる。`hit` / `miss` が空の規則は設定エラー。
- 字句処理(コメント/文字列の塗りつぶし・行番号保持)、差分パーサ(`-U0` の範囲・削除だけの hunk・新規ファイル・リネーム)、
  抑止(理由なしが違反になる)の単体テスト。
- 自己テストは presubmit 本体の前に毎回走らせる(Verify.ps1 / CI とも)。数百 ms の想定。

### 4.9 結線
- **Verify.ps1**: 再生成の前に「0) presubmit」を足す(数秒)。`-SkipPresubmit` と `-PresubmitBase <rev>` を足す。
  uv は `Engine/Thirdparty/uv/uv.exe` を使い、無ければ `Fail 'uv が見つかりません(Setup.bat を実行)'`。
- **CI**: 新ジョブ `presubmit`(pull_request と main への push)。Setup(非公開の ZenThirdparty と大きな依存の取得)は
  要らないので `ubuntu-latest` + `astral-sh/setup-uv`(版固定)で軽く回す。`fetch-depth: 0`。
  **uv の版の真実は ZenDeps.json の 1 か所**。ジョブの最初の手順で ZenDeps.json の `uv` の Url から版を抜き出し
  (`jq` + 正規表現)、`setup-uv` の `version` 入力に渡す。抜き出せなければその手順で失敗させる
  (`setup-uv` は版の指定が無いと最新版を入れるので、空のまま渡さない)。workflow に版を書かないので二重管理と同期検査は要らない。
- **AGENTS.md**: §2 に「presubmit が Verify.ps1 の先頭で走る」を、§7 か末尾に「規約を足したら機械で検出できるものは
  `rules.toml` にも足す」を書く。規則の一覧そのものは `rules.toml` を真実とし、AGENTS.md に重複させない。

## 5. 段 3: 仕上げ(v1 の後)
- 任意の git pre-commit フック(`--staged`)。インストールは手動のコマンドで(Setup で勝手に入れない)。
- 規則の追加候補: サードパーティ include の囲い、静的サンプラの宣言箇所(Slang)、`git checkout --` 等を含むスクリプト。
- Claude Code のフック(編集後に presubmit を当該ファイルへ)を検討。

## 6. リスクと未確認
- 段 0 の原因は未確認。段 1 以降より先に片付ける(CI が赤いままだと presubmit の結果が埋もれる)。
- uv の zip の中身(フォルダの有無)、`astral-sh/setup-uv` の版指定の書き方は実物で確認する。
- 計画レビュー(Codex、トピック `presubmit-uv-plan`、1 巡目)の指摘 10 件はすべて実物で確認して反映済み。2 巡目の未解決 4 件・新規 2 件、3 巡目の残り 2 件も反映(PowerShell の件は保証範囲の明記で対応し、Codex も同意)。
- `cpp-no-plain-int` と `cpp-no-std-function`(テストを含めた)は既存コードとの境界(Win32・サードパーティのコールバック署名)で抑止が増えうる。
  導入前に `--all Engine/Sources` で件数と内訳を測り、抑止が多すぎる型(例: `main`)は規則側で除外する。
- ローカル既定の `--base HEAD` は並行セッションの変更も拾う(誤って他人の違反を報告する)。報告に「未追跡/変更」の
  別を出して判断しやすくする。

## 7. 着手前の準備(2026-10-02 調査済み)

### 7.1 uv(段 1 にそのまま使う)
- 版: **0.12.22**(2026-10-02 公開の最新)。zip はフォルダ無しで `uv.exe` / `uvx.exe` / `uvw.exe` が直下 → `StripComponents` 不要。
  公式の sha256(`ea1397797a0ca15f63516dd0f49c2dde9776db9be5861cab152ebe8ad199894d`)と一致を確認。ZenDeps.json に入れる項目:
  ```json
  {
      "Name": "uv",
      "Entries" : {
          "Windows" : {
              "Url": "https://github.com/astral-sh/uv/releases/download/0.12.22/uv-x86_64-pc-windows-msvc.zip",
              "SHA512": "442B7165FCE46B24A690C6920670CC8153EFA9910E70CB6AE190EDB58FC83C5FF09C009D000CE4DBC5369E8D5C6CDEFD12395C57BBBBA0AEC6631F2494BC44F0",
              "ExtractTo": "Engine/Thirdparty/uv",
              "Filter": [ "uv.exe" ]
          }
      }
  }
  ```
- `uv run --script`(PEP 723、`requires-python >= 3.11`、`tomllib` 使用)がこのマシンで動くことを確認(システムの 3.11.9 を使用。
  `sys.stdout.reconfigure(encoding="utf-8")` で日本語も化けない)。
- 注意: `ZenDeps.json` には別セッションの stage 済み変更(ZenThirdparty v0.3.0)がある。uv の項目を足すときは、その変更を
  巻き込まず・消さずに追記する。

### 7.2 既存コードの該当件数(簡易計測。コメント・文字列を除いた全ファイル。ゲートは差分だけなので参考値)
| 規則 | 件数 | 主な所 |
|---|---|---|
| `cpp-no-plain-int` | 1545 件 / 281 ファイル | 大半はテスト。ランタイムにも `unsigned long long`(`Assertion.cpp:29` など) |
| `cpp-no-std-function` | 10 件 / 5 ファイル | **ランタイムに違反あり**: `EditorRuntime/.../SceneViewportSubsystem.h:35,72`。他はテスト |
| `cpp-no-std-clock` | 34 件 / 16 ファイル | 主に性能テスト |
| `cpp-no-stderr-direct` | 47 件 / 14 ファイル | ツール(ZenShaderCompiler / TextureCooker)と `Core/Private/Memory/Memory.cpp`(アロケータ層。WriteToStdErr を使えない事情があるかは未確認 → 抑止の候補) |

→ 全体ゲートは非現実的で、差分ゲートの方針どおり。既存の違反(特にランタイムの `std::function`)は別タスクで直す候補。

### 7.3 段 0(CI)に着手するときの手順
1. 失敗している run を特定(main への push か、どの PR か)→ 失敗したジョブ・構成・最初のエラー行。
2. ビルドエラーなら該当構成をローカルで再現: `.\Verify.ps1 -Config <構成> -SkipTests`(CI は Rebuild なので必要なら `/t:Rebuild`)。
   エディタ起動中は `LNK1104` になるので、ユーザーに閉じてもらってから。
3. clang-tidy ジョブなら、まず `GH_TOKEN` 欠落(§2)を疑う。

## 8. 実装(2026-10-02)

### 8.1 置いたもの
| 場所 | 中身 |
|---|---|
| `Engine/Tools/Python/zen_diff.py` (+ `test_zen_diff.py`) | 差分の共通モジュール。worktree / range / staged、未追跡、引用パスの復元、バイナリ扱い(ranges=None) |
| `Engine/Tools/ClangTidy/clang_tidy_diff.py` (+ `test_clang_tidy_diff.py`) | `--base` で差分を自分で取る。非ゼロ終了・`[clang-diagnostic-error]` = 解析失敗(終了コード 2、report-only でも) |
| `Engine/Tools/Presubmit/presubmit.py` / `rules.toml` / `test_presubmit.py` | 本体・規則表(起動ごとに hit/miss を検証)・自己テスト |
| `ZenDeps.json` / `.gitignore` / `Setup.bat` | uv 0.12.22 を `Engine/Thirdparty/uv/` に配置、Setup で `uv --version` を確認 |
| `Verify.ps1` | 先頭に「0) presubmit」: 3 つのテスト → presubmit。`-SkipPresubmit` / `-PresubmitBase` |
| `.github/workflows/Windows.yml` | clang-tidy ジョブ: Setup に `GH_TOKEN`、uv 経由・パイプ廃止・道具の欠落は赤。新ジョブ `presubmit`(ubuntu、版は ZenDeps.json から) |

### 8.2 計画から変えた点
- **固定パスの規則を分けた**: テストの C++ / C# ソース(`**/*Tests/**`)は、パス処理の入力として架空のパス("C:/Zen"、
  "E:/virtual/...")を約 50 か所で使っていた。毎回抑止させるとノイズになるので、テストのソースは
  `no-env-fixed-path-test-source`(Program Files・AppData・ユーザーのホームだけ)で見る。テストのスクリプト(.ps1/.bat)は
  通常の `no-env-fixed-path` のまま(実際に `ShadingTests/Shaders/CompileShaders.ps1` の `E:\Zen\...` を検出)。
- `[ObservableProperty]` の判定は、複数行にまたがる属性(`[Description("..." + "...")]`)を括弧の対応で読み飛ばす。
- 行の規則が 1 つも掛からないファイル(Markdown 等)では抑止の書式を検査しない(書式の説明を書けるように)。
- `astral-sh/setup-uv` は動く大版タグ(v10)が無いので `v10.2.0` に固定。依存が無いので `enable-cache: false`。
- `no-env-fixed-path` の `\` の直後が `"` のもの(`"L:\"` のような文字列中のエスケープ)は当てない。

### 8.3 検証
- テスト: zen_diff 12 件・clang_tidy_diff 16 件・presubmit 33 件、すべて成功(uv 経由、このマシンの Python 3.11.9)。
- 実装レビュー(Codex、トピック `presubmit-uv-impl`、3 巡): 指摘 7 件(hunk 間の文脈行、clang-tidy の解析本文と差分の不一致・
  未追跡ヘッダ、CRLF の文字列行継続、Python の `\'`、規則表の型不正 2 件)をすべて採用して修正、3 巡目で全件解決・新規なし。
  保証の外: .gitignore 済みの場所に置かれたヘッダによる include の解決先の差し替え(clang_tidy_diff.py に明記)。
- 実物の clang-tidy(22.1.8)で、指摘があっても終了コード 0・指摘行が判定の正規表現に一致することを確認。
- `.\Verify.ps1 -SkipRegen -SkipBuild -SkipTests`(PowerShell 5.1): 成功(約 12 秒)。基準を壊す(`-PresubmitBase no-such-rev`)と
  終了コード 2 → Verify 失敗になることを確認。
- 作業ツリー(並行作業の未コミット変更を含む 246 ファイル)で違反 0 件。
- ワークフローは YAML として読めることだけ確認。**CI 上での実行は未確認**(PR を出すまで回らない)。
- `--all Engine Samples ...` の計測(ゲートしない): `cpp-no-plain-int` 1281 / `no-local-pi` 65 / `cpp-no-stderr-direct` 50 /
  `cpp-no-std-clock` 34 / `cs-observable-property-partial` 13 / `cpp-no-std-function` 10 / `no-env-fixed-path` 7 / `cpp-no-win32-a-api` 1。
  既存の違反の例: `ZenEditor.App/App.axaml.cs:29`(`DefaultProjectPath = "E:/Zen/..."`)、`launchSettings.json:5`、
  `Ui/Private/Shaders/CompileShaders.bat:4`(`C:\Program Files (x86)\...`)、`ReferenceViewerViewModel.cs`(フィールドの
  `[ObservableProperty]`)、`SceneViewportSubsystem.h:35,72`(ランタイムの `std::function`)。直すのは別タスク。

### 8.4 注意
- uv がパッケージや Python を取得するとき、この環境では TLS 証明書の検証で失敗した(`invalid peer certificate: UnknownIssuer`)。
  `--system-certs`(または環境変数 `UV_SYSTEM_CERTS`)で通る。今のスクリプトは依存なしでシステムの Python を使うので影響しないが、
  Python の無いマシンで uv が Python を取りに行く場合は同じ対処が要りうる(未確認)。
