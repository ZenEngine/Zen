# プロジェクトの起動とエンジンの選択(ZenVersionSelector)

`.znproj` をダブルクリックしたらエディタが開く・右クリックからソリューション生成やエンジンの切り替えができる、の設計。
エンジンが複数(版違い・別の clone)ある PC で「どのエンジンで開くか」を、共有ファイルに PC 固有の値を書かずに決める。

状態: 実装済み(2026-10-08)。`.znproj` の関連付けは `ZenVersionSelector install`(Setup が実行)で入る。

## 1. 原則
- **共有するファイル(Git に入るもの)には PC 固有の値を書かない。** エンジンの場所は個人の側(`Engines.json`・個人の上書き)にだけ置く。
  共有ファイルに場所や PC ごとの識別子を書くと、人によって値が違い、コミットのたびに差分と衝突が出る。
- **共有ファイルを自動で書き換えない。** エンジンを切り替えても `.znproj` は変えない(個人の上書きだけ書く)。
  `.znproj` の `EngineVersion` を変えるのは、人が「このエンジンへ上げる」と決めたときだけ。
- **互換は約束しない。** 版は 1 つの値(範囲指定・最低版なし)で、完全一致で探す。版が違うエンジンでも、人が選べば開く(警告は出さない)。
  どの版で動いているかはエディタのスプラッシュ画面に出す(`V 0.1.0 (コミット)`)。
- **見つからなければ黙って進まない。** 何を探して何が見つからなかったか(必要な版・登録済みの一覧)を出して止まる。
- **選択ツールは薄く。** エンジンを決めて、そのエンジンの `Engine.json` に書かれたもの(エディタ・ソリューション生成)を呼ぶだけ。
  手順がエンジンごとに変わっても選択ツールの更新は要らない。

## 2. ファイル

| ファイル | 置き場所 | 共有 | 書く人 | 中身 |
|---|---|---|---|---|
| `Engine.json` | エンジンのルート(リポジトリ直下) | する | 人(まれ) | 名前・版・同梱プロジェクト・エディタとソリューション生成の相対パス |
| `.znproj` | プロジェクト | する | 人 | `EngineVersion`(版 1 つ)。TOML |
| `Saved/EngineSelection.json` | プロジェクトの中(`Saved/` は Git 管理外) | しない | 選択ツール | 個人の上書き = このプロジェクトをどのエンジンで開くか |
| `Engines.json` | `%LOCALAPPDATA%\Zen\` | しない | Setup / 選択ツール | 登録済みのエンジンの場所の一覧 |
| `ZenVersionSelector.exe` | `%LOCALAPPDATA%\Zen\Bin\` | しない | Setup(`install`) | 選択ツール本体(全エンジンで共有) |

- 人が書く設定は TOML、ツールが書く・読むデータは JSON(リポジトリの使い分けに合わせる)。
- `%LOCALAPPDATA%\Zen` は選択ツールの引数 `--local-app-dir <dir>` で差し替えられる(スクリプト用。独自の環境変数では切り替えない =
  コマンド行に残る)。ライブラリのテストは `EngineRegistry(<一時フォルダ>)` を直接渡し、各自の PC の登録に触らない。
- `.znproj` の関連付け(ダブルクリック・右クリックメニュー)だけは Windows の仕組み上レジストリ(`HKCU\Software\Classes`。管理者権限不要)。
  install 前に別の関連付けがあれば `Zen.Project` キーに覚えておき、uninstall で戻す(後から別のツールが取っていれば触らない。
  再 install で覚えた値を自分で上書きしない)。

### 2-1. Engine.json
```json
{
  "fileVersion": 1,
  "name": "zen",
  "version": "0.1.0",
  "projects": [ "Samples/Sandbox/Sandbox.znproj" ],
  "editor": [ "Engine/Sources/Editor/ZenEditor.App/bin/Release/net10.0/ZenEditor.App.exe",
              "Engine/Sources/Editor/ZenEditor.App/bin/Debug/net10.0/ZenEditor.App.exe" ],
  "generateProjectFiles": "GenerateProjectFiles.bat"
}
```
- パスはすべてエンジンのルートからの相対。`editor` は候補を並べ、存在するもののうち**いちばん新しくビルドされたもの**を使う
  (古い Release が新しい Debug に勝たない。どれも無ければ「ビルドされていない」と探した場所を出して止まる)。
- `version` はエディタの版の真実でもある(`ZenEditor.App.csproj` がビルド時に読んで埋め込む)。
- **コメント不可**。エディタのビルドは MSBuild の正規表現で `"version"` を取り出すので、コメント内の同名キーで選択ツールと
  食い違わないよう、選択ツールの読み取りはコメントを拒否し、ビルドは `"version"` キーがちょうど 1 つでなければ止まる。
  一致は `EditorVersionInfoTests.EditorVersion_ComesFromEngineJson` が JSON として読んで照合する。

### 2-2. Engines.json
```json
{ "fileVersion": 1, "engines": [ { "path": "D:/Work/Zen" } ] }
```
- 場所だけを持つ。名前・版は毎回その場所の `Engine.json` を読む(`git pull` で版が上がっても古い値が残らない)。
- 同じ場所の再登録は何もしない。場所が無くなった登録は消さずに「見つからない」と表示する(外付けドライブ等)。
- 書き込みは「ロックファイル(`Engines.json.lock`)を取る → 一時ファイルに書く → 置き換え」。同時に 2 つの Setup が走っても片方の登録が消えない。
- `fileVersion` が知っている版より新しければ、読まずに「選択ツールを更新してください」で止まる(書き戻して壊さない)。

### 2-3. Saved/EngineSelection.json(個人の上書き)
```json
{ "fileVersion": 1, "enginePath": "D:/Work/Zen" }
```

## 3. エンジンの決め方(ZenEngineSelection.EngineResolver)
1. **個人の上書き**があれば、それを使う。指す場所に `Engine.json` が無ければ止まる(別のエンジンへ黙って切り替えない)。
2. プロジェクトの**親フォルダにエンジン**(`Engine.json`)があり、その `projects` にこのプロジェクトが入っていれば、それを使う。
   入っていなければ 3 へ(エンジンのリポジトリの中に置いただけの別プロジェクトを、勝手にそのエンジンで開かない)。
3. `Engines.json` に登録されたエンジンから、`.znproj` の `EngineVersion` と**同じ版**を探す。
   - 1 つ → それを使う。
   - 複数 → 選ばせ、結果を個人の上書きに保存する(次からは聞かない)。
   - 0 → 必要な版と登録済みの一覧を出して止まる。

## 4. 選択ツール(ZenVersionSelector.exe)
| コマンド | 右クリックメニュー | 動作 |
|---|---|---|
| `open <znproj>`(既定。ダブルクリック) | Open with Zen Editor | 3 で決めたエンジンのエディタを `--project <znproj>` で起動 |
| `generate <znproj>` | Generate Project Files | そのエンジンの `generateProjectFiles` を新しいコンソールで実行 |
| `switch <znproj>` | Switch Zen Engine... | 登録済みのエンジンを一覧から選び、個人の上書きに保存(版が違っても選べる) |
| `register <engineRoot>` | — | `Engines.json` に登録 |
| `install <engineRoot>` | — | 登録 + `%LOCALAPPDATA%\Zen\Bin` へ自分をコピー(置き場のものより更新日時が新しいときだけ)+ 関連付け |
| `uninstall` | — | 関連付けを外し、install 前の関連付けに戻す(`Engines.json` と配置した exe は残す) |
| `list` | — | 登録済みのエンジンを表示 |

- 失敗はダイアログで出す(`--no-ui` なら stderr + 非ゼロ終了。スクリプト・テスト用。一覧から選ぶ操作は `--no-ui` では
  できないので、`switch` は `--engine <root>` / `--clear` が要ると理由付きで失敗する)。
- `Saved/EngineSelection.json` が新しい形式なら、`switch` でも上書きせず止まる(知らない情報を消さない)。壊れているだけなら書き直す。
- Setup.bat は `dotnet publish` で `Engine/binaries/tools` に作り、CI でないときだけ `install` を呼ぶ(CI のマシンの関連付けを書き換えない)。

## 5. エディタとの関係
- エディタは選択ツールが無くても今まで通り `--project` で起動できる(選択ツールは無いと動かない入口にしない)。
- エディタの版 = `Engine.json` の `version`(ビルド時に埋め込み)。スプラッシュ画面右上に `V <版> (<コミット>)`。

## 6. 参考にしたもの
- O3DE: 共有の `project.json` には使うエンジンの名前と版の条件だけ、場所はユーザーのホームの manifest と Git 管理外の
  `user/project.json`(`engine_path`)に置く分け方。`engine.json` の `projects` と親フォルダ探索。
- Visual Studio のバージョン選択: ダブルクリックの入口を版に依らない 1 つにする。反面教師として、開いただけで共有ファイル(.sln の先頭行)が書き換わる挙動は採らない。

## 7. テスト
`Engine/Tools/ZenEngineSelection.Tests`(xUnit。`dotnet test`)。決め方の各段・`Engines.json` の登録とロック・新しい形式の拒否・
リポジトリの `Engine.json` と同梱 `.znproj` の版が一致していること。
