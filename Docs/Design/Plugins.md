# プラグイン(エンジン本体と同じ形式の機能単位)

- 状態: 段階 1 実装済(2026-09-28)・段階 2 実装済(2026-09-29。エディタでの実機の目視は未)。段階 3 以降は未着手。
- 真実: このファイル。実装 = `Engine/Zen.Plugins.sharpmake.cs`(定義の読み込み・解決・生成)と `Engine/Zen.Architecture.sharpmake.cs`(依存の検査)。試行例 = `Engine/Plugins/XeSS/`。

## 1. 決定

1. **エンジン本体もプラグインも同じ形式にする。** 違いは「どのプロジェクトで採用されるか」「同梱か持ち込みか」だけで、置き方・定義・読み込み・検査は 1 つの仕組みで扱う。
2. **三つの境界を混ぜない。**

   | 境界 | 決めること | 正本 |
   |---|---|---|
   | フォルダ(パッケージ) | 関連するものをどこにまとめるか | 機能ごとのフォルダ(`Engine/Plugins/<Name>/`) |
   | モジュール依存 | どのコードが何を参照できるか | Sharpmake の依存宣言 + 役割(§4) |
   | プロセス | どこで読み込まれるか | `.zplugin` のモジュールの `target`(Game / Editor / Cook / Test) |

   同じフォルダに置くことは、同じモジュールにすることでも、互いに依存させることでもない。例: `Physics/` に Physics と PhysicsIntegration を同居させても、`Physics → Core`・`PhysicsIntegration → Engine + Physics` はそのまま保つ。
3. **C++ / C# でトップを分けない。** 言語の違いはプロセスと配布物の違い(ランタイム / 別プロセスのエディタ / cook ホスト)と一致するので、単位の**中**で分ける。
4. **`.zplugin` を第 2 のビルドシステムにしない。** モジュール間の依存・レイヤー・ビルド条件は書かない(知らないキーは読み込みエラー)。コード依存の正本は Sharpmake だけ。
5. **採用はプロジェクトが決める。** `.zplugin` の `defaultEnabled` は既定値にすぎない。
6. **採用する集合はビルド前に確定し、1 つの解決結果から全消費者へ配る。** 出荷物は実行時にプラグインを探し回らない([[closed-set-over-generic-runtime]])。
7. 単位の名前は **Plugin**、定義は **`<Name>.zplugin`**。

## 2. 形式

```
Engine/Plugins/<Name>/
├ <Name>.zplugin          定義(下表)。フォルダ名 = name
├ Native/<Module>/        C++ モジュール(<Module>.sharpmake.cs + Public/ + Private/)
├ Tests/<Module>/         テスト exe
├ Managed/                C# のゲーム API(段階 4)
├ Editor/<Module>/        エディタ(C#)のモジュール(<Module>.csproj → Binaries/Editor/<Module>.dll)
├ Binaries/Editor/        Editor モジュールのビルド出力(.gitignore)
├ Shaders/ Content/       シェーダー / コンテンツ(段階 3)
```

`.zplugin`(JSON, `formatVersion` 2):

| キー | 意味 |
|---|---|
| `formatVersion` | 2 |
| `name` | プラグイン名。フォルダ名と一致 |
| `description` | 説明 |
| `defaultEnabled` | 省略時 false。プロジェクトが選ばなかったときの既定値 |
| `platforms` | 対応プラットフォーム(Sharpmake の `Platform` 名) |
| `modules[]` | `{ "name", "target" }`。target = 読み込むホスト: `Game`(ランタイム = Zen-Entry)/ `Editor`(エディタのプロセスと zen CLI)/ `Cook`(段階 5)/ `Test` |

- Game / Test: モジュール名 `X` ⇔ Sharpmake のプロジェクト型 `Zen.XProject`。`.sharpmake.cs` は `Plugins/*/*/*/` に置く。
- Editor: モジュール名 `X` ⇔ `Editor/X/X.csproj`(アセンブリ名も X)。共通設定は `Engine/Plugins/Directory.Build.props`(出力 = `Binaries/Editor/`・参照先はすべてエディタ本体同梱なので `Private=false` / `ExcludeAssets=runtime` を既定にし、間接参照の DLL もコピーしない)。`Engine/Sources/Editor/ZenEditor.slnx` の `/Plugins/` に載せて全部ビルドし、読むかどうかは解決結果で決める。
- `target` と `.sharpmake.cs` の役割(§4)が食い違えば生成エラー(Game ⇔ Game / Integration、Test ⇔ Test …)。
- `platforms` とプロジェクトの `AddTargets` は揃えること。
- **プラグイン間の依存は書かない。** モジュール依存から導く(§4)。コードに現れない依存(他プラグインのコンテンツ・シェーダー include・エディタ拡張・importer・ランタイムサービス)が本当に必要になったら、そのとき別の概念として足す。

## 3. 採用の解決

```
.zplugin(定義)+ プロジェクトの選択(.znproj の [Plugins] 表)
        ↓ PluginCatalog.Initialize
Engine/Intermediate/Plugins/ResolvedPlugins.json   ← 正本(enabled / enabledBy = default|project / modules / platforms)
        ├→ ソリューション(AddToSolution)
        ├→ Entry のリンク(LinkEnabledGameModules)
        ├→ 起動一覧 Engine/Intermediate/Generated/Plugins/ZenEnabledPlugins.generated.h(kEnabledGamePluginModules)
        └→(将来)C# のメタデータ / cook / パッケージ
```

- プロジェクトの選択: `.znproj` に `[Plugins]` 表を書く(`XeSS = true` / `DLSS = false`)。生成は `Sharpmake.Application.exe /sources('Engine/Zen.Main.sharpmake.cs') /project('Samples/X/X.znproj')`。`/project` が無ければ各プラグインの `defaultEnabled`。存在しないプラグイン名は生成エラー。
- 無効なプラグインのモジュールはソリューションにもリンクにも起動一覧にも載らない。
- **有効なモジュールが無効なプラグインを必要としているとき**(依存はモジュール依存から導く):
  - 黙って有効化はしない。**人がいる場所で聞き、答えを `.znproj` の `[Plugins]` に書き残す**(選択を明示的・再現可能に保つ)。
  - 生成(Sharpmake)は対話しない(CI・`Verify.ps1` からも走る)。エラーで止め、書くべき行(`B = true`、または依存元のプラグインを `= false`)を表示する。同じ内容を解決結果の `disabledDependencies`(`requiredBy` / `requiredByModule` / `plugin` / `module`)にも書き出す。
  - 聞くのはエディタがプロジェクトを開くとき(`ZenEditor.App/Plugins/PluginSelectionFlow.cs`。起動のスプラッシュ = ランタイムを起動する前なので exe / DLL を掴んでいない):
    1. 解決結果と `.znproj` の選択(`defaultEnabled` + `[Plugins]`)が違う → 「生成し直してビルド / このまま続ける」。
    2. `disabledDependencies` がある → 「B を有効にする / A を無効にする(依存元がプラグインのときだけ)/ キャンセル」。答えは `ProjectPluginSelection` が `[Plugins]` の行だけを書き換えて残す(コメント・他の表はそのまま)。
    3. `Sharpmake /project(…)` → MSBuild(エディタが起動するランタイムと同じ構成: Debug のエディタ → Debug、Release → Retail)。出力は `Saved/Logs/PluginRebuild.log`。生成が無効な依存で止まれば 2 に戻る(4 周で打ち切り)。
  - `zen` CLI は対話しない(エージェントも使う)。同じ照合結果を stderr へ警告する(`ResolvedPlugins.CompareWith(...).Describe()`)。
  - ランタイム(Zen-Entry)の起動時には有効化できない(C++ のモジュールはビルド時にリンクが決まる)。出荷物は聞かない。
- 旧 `EnabledPlugins = [...]`(CLI だけが見ていた配列)は廃止し `[Plugins]` に統合した(2026-09-29)。エディタが exe 隣 / プロジェクトの `Plugins/` の DLL を全部読んでいた探索も廃止した(選択に関係なく読んでいた)。プロジェクト固有のプラグイン(`<Project>/Plugins/`)は未対応。
- 今のエンジンのバイナリは複数のプロジェクトで共有しているので、`/project` の選択はビルド全体に効く。プロジェクトごとの出荷ビルドは段階 6 でこの仕組みに載せる。

## 4. 依存の検査

`ArchitectureValidator`(`EventPostSolutionLink`・全ソリューション構成)が Sharpmake の**直接のコード依存**を読み、違反を生成エラーにする。ビルド順だけの依存(`DependencySetting.OnlyBuildOrder`。シェーダーを先に焼く等)はコードを参照しないので対象外。

**役割**(`CommonProject.Role`。既定 = Thirdparty → External、`Tools/`・`Shaders/` → Tool、名前が `*Tests` → Test、それ以外 → Game。他は各 `.sharpmake.cs` が宣言):

| 役割 | 例 | 依存してよい先 |
|---|---|---|
| Game | Core・Engine・Renderer・Physics・Asset・UiCore・XessUpscaler | Game |
| Integration | RenderIntegration・PhysicsIntegration・Camera・Scripting・Ui | Game・Integration |
| Editor | EditorRuntime | Game・Integration・Editor・Cook |
| Cook | MeshCook・TerrainCook・PlacementCook・TextureCook・Mesh | Game・Cook |
| Tool | cook ホスト・コンバータ・シェーダービルド | Test / App 以外 |
| App | Entry(合成ルート) | Tool / Test 以外 |
| Test | `*Tests`・Testing | すべて |

これで「エディタ専用 / cook 専用をランタイムから参照しない」「テストを製品コードから参照しない」「土台(Game)は Integration に依存しない」「Integration は結ぶ双方に依存できる」が一般ルールとして効く。Integration は「単一の層」ではなく、Camera → PhysicsIntegration のように Integration の上に Integration が立ってよい。

**Zen 固有の禁止経路**(間に何を挟んでも到達したらエラー。推移的に検査し、経路を表示する): Renderer ↛ Engine、Engine ↛ Renderer、Physics ↛ Engine、Engine ↛ Physics。Engine は RenderCore には依存している(= Engine が知らないのは Renderer の**実装**)。

**プラグインの規則**: 再利用されるエンジンのライブラリ(Game / Integration / Editor / Cook の本体モジュール)は特定のプラグインを知らない。本体に差し込み口を作り、プラグインが登録する。製品を組み立てる App・テスト・ツールは採用したプラグインを知ってよい。

**既知の違反**(`KnownViolations`): 実行時(Game / Integration)→ cook の依存 10 件(Engine → MeshCook / PlacementCook / TerrainCook / TextureCook、Renderer → MeshCook / PlacementCook / TerrainCook、PhysicsIntegration → MeshCook / PlacementCook、RenderIntegration → MeshCook)。§7 で調べて解く。**一覧は減らす方向にしか動かさない**: 新しい違反はエラー、一覧にあるのに実在しなくなった項目もエラー(消させる)。

## 5. 読み込み

- Launcher は `kEnabledGamePluginModules` を `ModuleManager::LoadModule` する(名前を手で並べない)。読めなくても起動は続く(失敗は ModuleManager が警告)。
- **1 つのプラグインを複数プロセスに配る。** Editor 用のモジュールはエディタのプロセス、Game 用はランタイムのプロセスが読む。両者が共有するのは設定の型と通信(IPC)の契約で、実行中のオブジェクトではない。例: XeSS の設定 UI(Editor)→ IPC → XeSS のコマンド受信(Game)→ XeSS の Game モジュール → Renderer。

## 6. プラグインにするかの判断と、本体側の差し込み口

判断基準: **公開 API を通して接続でき、採用・交換・配布をまとまった単位で扱う価値があるか。** 「無くても出荷できるか」は材料の 1 つにすぎない(必須の機能でも、実装側を交換可能な単位にする価値はありうる)。ただし今すぐ Physics や Renderer を交換可能にする必要はない。

| 差し込み口 | 状態 |
|---|---|
| RenderPipeline のノード登録簿 + Recipe カスタマイザ(`IRenderPipelineNode.h`) | あり(XeSS が使用) |
| 描画結線の binder 登録([[render-binding-registry]]) | あり |
| コンポーネント編集 visualizer の登録簿 | あり |
| エディタのモジュール種別(`ZenEditor.Core/Modules/ModuleAttribute.cs`)+ 解決結果に従う読み込み(`ZenEditor.Core/Plugins/PluginModuleLoader.cs`。App は Runtime + Editor、CLI は Runtime の `IModule` だけ。属性の無い `IModule` は Editor 扱い) | あり(段階 2) |
| シェーダーの探索根・コンテンツの入口(`/Plugins/<Name>/…`) | 無い(段階 3) |
| プラグインの C# アセンブリ | 無い(段階 4)。まず「別アセンブリ + 共通の Zen SDK + 起動時に登録」。個別のアンロードや依存の版分離が要るまで AssemblyLoadContext は分けない |
| cook ホスト DLL をプラグインから足す | 無い(段階 5) |

## 7. 実行時 → cook 依存の扱い(次の作業)

依存の宣言だけから「出荷ランタイムに cook の処理が入っている」とは断定しない。Sharpmake の依存は include パスや define の伝播も兼ねるので、既知の違反 10 件それぞれについて次を調べる:

1. どのヘッダを include しているか / どのシンボルを呼んでいるか / リンクの依存はあるか / ビルド順だけか。
2. 結果ごとの対処:

   | 実際に使っているもの | 対処 |
   |---|---|
   | cook 済みデータのヘッダ・形式の版・レコード定義 | 形式のモジュールへ移す(実行時と cook の両方が参照) |
   | ロード時にも要るデコード・検証 | 実行時の処理として分ける |
   | 変換・生成・最適化などの cook 処理 | 出荷ランタイムとの依存を切る |
   | ツールを先にビルドさせたいだけ | ビルド順の依存(`OnlyBuildOrder`)にする |

- 形式のモジュールは Foundation に落とさず、その機能が持つ(`Terrain/Format`・`Terrain/Runtime`・`Terrain/Cook`)。小さな形式定義だけなら独立 DLL にしない(モジュール境界と DLL の数は別)。
- **cook 依存を無くすことと、Terrain を取り外せるようにすることは別の作業。** `Engine → TerrainFormat` が残れば Engine はまだ Terrain 固有の型を知っている。取り外せる機能にするなら、`TerrainSceneIntegration → Engine + TerrainRuntime`・`TerrainRenderIntegration → Renderer + TerrainRuntime` のように接続を外へ出す。まず cook 依存だけ直し、プラグイン化が必要になった機能でさらに結合をほどく。
- この作業とフォルダの移動は同時にやらない。

## 8. 段階

1. **形式・解決・依存検査・Game / Test・起動一覧の生成。XeSS を `Engine/Plugins/XeSS/` へ移す。** — 実装済(2026-09-28)。確認:
   - 有効: Debug 全体ビルド、Profile の Entry / XeSSTests、`Zen-XeSSTests` 3/3、Profile の Entry 起動で XeSS の登録ログ。
   - 無効(`/project` で `XeSS = false`): 解決結果 enabled=false・起動一覧 0 件・Entry のプロジェクト / ソリューションに XeSS 無し、Debug 全体ビルドと Profile の Entry が通る、Entry の依存 DLL と Profile の exe に XeSS 無し(有効時は `r.XeSS` の文字列 2 件 → 無効時 0 件)、起動しても XeSS を読まない(標準 TAA)、`RendererTests` の RenderPipeline* 15 件が通る。XeSS にはシェーダー / コンテンツが無く、パッケージの工程もまだ無いので、それらが出荷物に入らないことは段階 3 / 6 で確認する。
   - 検査: 推移的な禁止経路(Renderer → Development → Engine)と本体 → プラグイン(Engine → XessUpscaler)を一時的に足して生成が止まることを確認。
2. **`Editor` target。** — 実装済(2026-09-29)。サンプル(`Plugins/EditorSample`・旧 `Sources/Editor/Plugins/ZenEditor.SamplePlugin`)を移し、XeSS に Editor モジュール `ZenEditor.XeSS`(Tools メニューの「XeSS 超解像を有効にする / 無効にする」→ `r.XeSS 1/0` をコンソールコマンドで Game プロセスへ)を足した。確認: ZenEditor.Tests(照合・`.znproj` の書き換え・`[Plugins]` の読み込み)と UITests(依存ダイアログの選択肢)、`zen` CLI の警告(XeSS = false のプロジェクトで食い違いを表示)。**未**: エディタを起動してダイアログとメニューを実機で見ること・ランタイムで `r.XeSS` が切り替わること(確認時はエディタが起動中で App のビルド出力を上書きできなかった)。
3. `Shaders/`・`Content/`: 探索根と入口。無効時に出荷物へ入らないこと。
4. `Managed/`: プラグインごとの C# アセンブリ(§6 の最小構成)。
5. `Cook` target: cook ホスト DLL。cook も解決結果(ResolvedPlugins.json)を読む。
6. プロジェクトごとの出荷ビルド・パッケージ。CI で XeSS の有効 / 無効の 2 構成を回す。

本体モジュールの移行は 1 回に 1 機能ずつ、ビルドとテストを通してから次へ。候補の順: 末端の機能(PakExplorer・Effect・Ocean 等)→ §7 を解いた後の Terrain / Foliage / Placement → Integration → 土台(Core・Io・FileSystem・Json・Rhi・RenderCore)は最後。
