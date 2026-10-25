# エディタの性能計測(レベルを開く・cook)

状態: 実装済み(2026-10-02。§6 の 1〜4。5 = BenchmarkDotNet は未着手)。結果は §8。

## 1. 目的
- 「Bistro を未 cook で開くと約 1 分」を 10 秒台へ縮める作業の**物差し**を先に作る。
- 断続的に何度も測る(変更の前後・日ごと)ので、プロファイラを毎回起動する方式ではなく、
  **コードに常駐する計測点 + コマンド 1 回で同条件の内訳を出すベンチマーク**を主にする。
- プロファイラ(dotnet-trace / VS / dotTrace / WPR)は「遅い段階を掘る」ときの補助。同じ計測点がそのまま見える形にする。

非目標: 計測結果による自動の合否判定(しきい値)。まず数字を溜める。CI への組み込みは後段。

## 2. 計測点: `System.Diagnostics.ActivitySource`
- 段階(span)は `ActivitySource` + `Activity`。リスナーが居なければ `StartActivity` は null を返すだけ(常駐させる)。
- 量(回数・バイト数)は `System.Diagnostics.Metrics.Meter` のカウンタ。span の数を爆発させない(コンポーネント単位の
  span は作らず、段階 span + カウンタにする)。
- 名前: ソースは `Zen.Editor.Level` / `Zen.Editor.Cook` / `Zen.Editor.SceneSync`。Meter は `Zen.Editor`。
  ソース名と span 名は `ZenEditor.Core.Diagnostics.EditorTelemetry`(新設・静的)に 1 か所で定義する。

### 2.1 置く場所(span)
| span | 場所 | 備考 |
|---|---|---|
| `Level.Open` | `ISceneService.OpenSceneAsync` 全体 | tag: level id |
| `Asset.Read` | `AssetManager` の `AssetSerializer.Read`(Task.Run 内。レベル以外の読み込みでも出る) | ZTFS(reflection)decode |
| `Level.Hydrate` | `EntityAssetPersistence.Hydrate` | カウンタ: component 数 |
| `Level.BuildDocument` | `EntityDocument` 構築 | 子: `Level.Extension`(tag: 拡張名)× 拡張数 |
| `SceneSync.Snapshot` | `SceneSyncService.SendSnapshot` | カウンタ: 送信メッセージ数・バイト数・`SceneObjectIndex` 構築回数 |
| `Cook.Resolve` | `AssetPathResolver.TryResolve` 1 回 | tag: asset type, 結果(hit/memory-hit/ddc-restore/cooked/fail) |
| `Cook.StaticKey` | `CookManifest.BuildStaticKey` | |
| `Cook.FreshCheck` | `CookManifest.IsProductFresh` / `DependenciesStillMatch` | |
| `Cook.Ensure` | `CookService.EnsureCooked` 全体 | 子に以下の内訳 |
| `Cook.WaitLock` | ロック待ち。tag `kind=asset`(`AssetPathResolver` のアセット単位 `_cookLocks`。別要求が同じ依存を cook 中だと合流してここで待つ)/ `kind=output`(`CookService` の出力単位 `OutputGate`) | 並列 cook の詰まりを見る |
| `Cook.DdcRestore` | `DerivedDataCache.TryRestore` | |
| `Cook.Run` | `AssetCookDriver.Cook`(実 cook) | tag: asset type。native DLL / シェーダコンパイラ子プロセスはこの中 |
| `Cook.Verify` | cook 後の bulk 検証・product ハッシュ | |
| `Cook.Publish` | product の atomic 公開・`.cookmanifest` 保存 | |
| `Cook.DdcStore` | `DerivedDataCache.Store`(`AssetCas.Store` の再読込・再ハッシュを含む) | |

`Cook.Resolve` はアセット数ぶん(Bistro で約 2000)出る。span としては許容(1 回の計測で数千)。

**ハッシュ量はカウンタ 1 本(`zen.editor.hash.bytes`、tag = 用途: src / dep / product / cas)**に集約し、
`BuildStaticKey` / 鮮度確認 / cook 後の product ハッシュ / CAS 格納のすべての読み込みハッシュで足す
(ハッシュ関数の呼び出し口 = `CookManifest.HashFileHex` 等で数える。呼び出し側ごとに数え漏れが出ないように)。

タグやカウンタの値を作る処理は `activity?.SetTag(...)` / `if (counter.Enabled)` の内側に置き、リスナーが無いときに
文字列生成などをしない。「リスナー無しでほぼゼロ」は主張にとどめず、§3 のベンチに `--no-telemetry`(リスナーを付けない)を
用意して warm の全体時間を比べ、差が誤差内であることを実測して記録する。

### 2.2 UI スレッドの扱い
- span の時間は「経過時間」であって UI の占有時間ではない(`Level.Open` は背景の `Asset.Read` を await する間 UI を手放す)。
  文書・出力では **`Level.Open` = UI 起点の経過時間** と呼ぶ。
- UI の占有時間が必要なのは「同期で走る区間」= `Level.Hydrate` / `Level.BuildDocument` / `SceneSync.Snapshot` /
  同期経路の `Cook.Resolve`。ベンチは**これらのうち UI 文脈(§3 の単一スレッド文脈)で走った span を、親子の重複を除いて**
  合計し `uiOccupiedMs` として出す(重複除去 = 同じスレッド上の区間の和集合)。
- 「応答停止(入力が何 ms 処理されなかったか)」はこの計測の対象外(第 2 段のエディタ内計測で扱う)。

## 3. ベンチマーク: `zen bench level-open`
```
zen --project Samples/Sandbox/Sandbox.znproj bench level-open /Game/Bistro/PL_Bistro --cold|--warm [--repeat N] [--out <file>] [--timeline <file>]
```
- ヘッドレス(UI 無し)で、エディタがレベルを開くときと**同じ部品**を順に呼ぶ:
  読み込み → Hydrate → EntityDocument(拡張含む)→ SceneSync スナップショット(送信先 = 何もしない bridge。
  メッセージ数とバイト数だけ数える)→ 参照アセットの解決(cook-on-resolve と同じ経路)を全部終わるまで待つ。
- **計測は毎回、専用の子プロセスで行う**(`--repeat 1` でも)。コマンドを受けたプロセス(CLI / `zen mcp` のサーバー)は
  cook キャッシュの置き場を差し替えず、cook も走らせない。子は zen.exe の全体オプション `--bench-child` で自分が子だと知り、その中で 1 回測る
  (operation の引数ではなく起動引数なので、MCP などから子の動作を直接呼べない。環境変数では渡さない = 子のコマンド行に全部残る)。
  親は自分の cook 用ツールの構成も `--cook-tools-config` で子へ渡す(§9)。理由: 計測中の cook は止める手段が無く、同じプロセスで測ると時間切れや例外の後も
  cook が残り、差し替えを戻した途端に既定のキャッシュへ書く / サーバーに差し替えが残る(Codex 実装レビュー)。
- **`--cold`**: 親が空の一時フォルダを作り(`Saved/Bench/tmp/<guid>`)、子に全体オプション `--bench-cold-cache <dir>` で渡す。子はそこへ
  cook のキャッシュ置き場を差し替えて測る(既存の `Intermediate/Cooked` と `DerivedCache` は触らない)。親は**子の終了を確かめてから**
  一時フォルダを消す(`--keep` で残す)。終了を確かめられなければ消さずに残し、失敗理由に書く。
- **時間切れ**(`--timeout-seconds`、既定 1800)とキャンセル: 親が子を**プロセスツリーごと**止め、その回は失敗。止めた回の
  結果ファイルは書きかけかもしれないので読まない。
- **子孫の寿命は Job Object で握る**(Windows。`ZenEditor.Platform.Windows.ProcessJob`、kill-on-close)。Windows は親が終わっても
  子を止めないので、子が例外で終わった・止めた、どの場合も最後に Job ごと止めて**中が空になったことを確かめてから**一時フォルダを
  片付ける(確かめられなければ残す)。制限: 子の起動から Job へ入れるまでの間に子が孫を起動すると入らない(zen の起動は数秒
  かかり、その間に cook は始まらない)。
- **`--warm`**: 既存のキャッシュをそのまま使う。初回で cook が走ったら「warm ではなかった」と結果に記録する(数字は出す)。
- `--repeat N`: N 回とも新しいプロセス(プロセス内メモリキャッシュの影響を除く)。中央値を報告。
  子の結果ファイルは回ごとに一意な名前にし、「結果がちょうど 1 回分ある ∧ 成否と終了コードが整合する」ときだけ採用する。
- **差し込み口(DI)**: runner は resolver(`ISyncAssetPathResolver`)とプロジェクト設定(`IGameSettingsSource`)を、登録されて
  いればそれを使い、無ければエディタと同じ実装を作る。テストやプロファイルは失敗する・遅い resolver などを登録して runner 全体を通せる。
- 出力: `Saved/Bench/level-open/<日時>-<cold|warm>.json`(`--out` で変更)+ 標準出力に要約表。
  - 環境: マシン名は入れない。論理コア数・構成(Debug/Release)・git の HEAD と dirty か否か・レベル id。
  - 結果: 全体の壁時計 / span 名ごとの {回数, 合計 ms, 最大 ms} / `Cook.Run` と `Cook.Resolve` を asset type 別に集計 /
    カウンタ(ハッシュしたバイト数・メッセージ数…)/ プロセス CPU 時間 / `GC.GetTotalAllocatedBytes` / GC 回数 / ピーク作業セット。

### 3.1 前提として要る変更
1. **cook のキャッシュ置き場を 1 か所で差し替えられるようにする**: `EditorPaths.CookCacheDir`(既定 = `IntermediateDir`)を新設し、
   `Cooked`(`AssetPathResolver` / `CookHandler` / `CasGcHandler` / `PlacementTerrainCook`)・`DerivedCache`(`DerivedDataCache.Root`)・
   `DerivedCache/Slang`(`MaterialBake`)をここ基準にする。リフレクションスキーマ・AssetIndex など cook 以外は `IntermediateDir` のまま。
   ベンチの `--cold` だけが一時フォルダへ向ける(プロセス内の静的設定。テストは既存どおり)。
2. **cook-on-resolve の本体を Core へ移す**: `AssetPathResolver`(現在 `ZenEditor.App`)は UI 依存が無ければ Core(または
   CLI から参照できる層)へ移し、エディタとベンチが同じ実装を使う。CLI の `CookHandler`(closure)とは経路が違うので、
   ベンチは `CookHandler` ではなく `AssetPathResolver` を使う(= ユーザーが体験する経路を測る)。
   UI 依存があればその部分だけ interface で切る。
3. **エディタと同じ並列経路を通す**: `SceneSyncService` は `_resolveContext`(UI の `SynchronizationContext`)が null だと
   同期・直列の経路に入る(`SceneSyncService.cs:440`)。ベンチは**単一スレッドの `SynchronizationContext`(メッセージループ)**を
   自前で回し、その上で開く処理を走らせて `resolveContext` に渡す。これで cook 要否の判定・`Task.Run` + `_resolveSlots` +
   `ResolveDepsFirst` の波並列・結果の `Post` までエディタと同じ経路になる。
4. **完了の定義**: 「未完了の解決数が 0」かつ「全 `Post`(`RegisterAssetPath` の送信)を文脈上で処理し終えた」時点。
   `SceneSyncService` に未完了数の変化通知(テスト/計測用の内部 API)を足し、ベンチは文脈のループでそれを待つ。
5. **失敗を成功に混ぜない**: 現状 `ResolveDepsFirst` は解決失敗・例外を黙って除外する(`SceneSyncService.cs:557-571`)。
   ベンチは resolver を包んで**試行ごとの成否・例外・失敗した asset id と理由**を集計し、1 件でも失敗があれば
   その回を `failed` として JSON に残し、**中央値の計算から外し、終了コードを非ゼロ**にする。
6. **前提条件を先に検証する(fail-loud)**: リフレクションスキーマ(`TypeRegistry` / `EntityFactory`)・resolver・
   レベル拡張(Prefab 等)が揃っていなければ測らずに失敗する(スキーマが無いと Hydrate とコンポーネント送信・参照解決が
   黙って省かれ、速く見えるだけになる:`CliComposition.cs:43` / `ISceneService.cs:138` / `SceneSyncService.cs:258`)。
   結果には component 数・送信メッセージ数・解決したアセット数を必ず出し、桁違いの減少で気付けるようにする。

### 3.1.1 実装上の注意
- UI 文脈の判定はタグでなく**スレッド id**(ベンチのループスレッドで止まった span = UI 文脈。`Level.Open` は await を含むので除外)。
- CLI はヘッドレスなので `ModuleKind.Editor` のモジュールが載らない(例: WorldPartition のレベル拡張)。レベルに
  未登録の拡張データがあれば、その回は failed にする(拡張の Hydrate が黙って省かれた測定を正常値にしない)。
- warm でも鮮度切れのアセットはその場で cook される(結果の `cookedAssets` と要約の note に出る)。C# の cooker は
  アセンブリの内容が版スタンプに入るので、エディタのコード(ZenEditor.Core 等)を変えた直後の warm は実質 cold になる。

### 3.2 測らないもの(第 1 段)
- ランタイム側(C++)の適用・アセット読み込み・初回描画。ランタイムは cook しない(読むだけ)ので、未 cook で開く 1 分の主因では
  ないと見ている(未確認)。第 2 段で `--runtime`(Zen-Entry を起動し、全 `RegisterAssetPath` の読み込み完了までを測る)を足す。
- エディタ UI(Avalonia)の描画・アウトライナーの populate。第 2 段でエディタ内コマンド(計測点を listener で集めて同じ JSON を出す)を足す。

## 4. 部品の速さ: BenchmarkDotNet
- 新規 `Engine/Sources/Editor/ZenEditor.Benchmarks`(BenchmarkDotNet。Release 実行専用)。最初の対象は ZTFS
  (`FieldTaggedSerializer` / `StructValueTaggedCodec` の encode/decode、`AssetReferenceScanner`)を、代表的な合成データ
  (コンポーネント 1 万個のレベル相当)で。
- テストスイート(Verify.ps1)には入れない(時間がかかり、数値が環境依存)。手動で回す。

## 5. プロファイラとの関係
- span は `Microsoft-Diagnostics-DiagnosticSource` プロバイダの `FilterAndPayloadSpecs` に `[AS]<ソース名>` を並べて購読する。
  例(形は実装時に実機で確かめてから、この節に確定版を書く):
  `dotnet-trace collect -p <pid> --providers "Microsoft-Diagnostics-DiagnosticSource:0x3:5:FilterAndPayloadSpecs=[AS]Zen.Editor.Level\n[AS]Zen.Editor.Cook\n[AS]Zen.Editor.SceneSync"`
  カウンタ(Meter)は別系統: `dotnet-counters monitor -p <pid> --counters Zen.Editor`。
- ベンチ内の集計は `ActivityListener`(対象 = 上の 3 ソース、`Sample` = `AllDataAndRecorded`、`ActivityStopped` で
  名前ごとに回数・合計・最大と区間を記録)と `MeterListener`(対象 = `Zen.Editor`、`InstrumentPublished` で購読し合計値を記録)。
- VS のプロファイラ / dotTrace / PerfView でも同じ span を時系列で見られる。
- 子プロセス(Zen-ShaderCompiler.exe)・ディスク I/O を含む全体像は WPR/WPA。
- 将来: Tracy へ span を流して C++ ランタイムと 1 本の時系列にする(後段)。

## 6. 実装順
1. `EditorTelemetry`(ソース/Meter の定義)と §2.1 の計測点。
2. §3.1 の 1〜3(キャッシュ置き場の差し替え・resolver の移動・完了通知)。
3. `zen bench level-open`(cold / warm / repeat / JSON)。
4. Bistro で cold / warm を測り、内訳をこの文書の末尾に記録する。
5. BenchmarkDotNet プロジェクト(ZTFS)。

## 7. テスト
- `EditorTelemetry`: listener を付けたときだけ span が出る / 付けないときは `StartActivity` が null。
  (コストの小ささはテストでなく §2.1 の `--no-telemetry` 比較で実測する。)
- `CookCacheDir`: 差し替えると Cooked / DerivedCache / Slang がすべて新しい場所に出て、既定の場所に何も書かない。
- ベンチ: 小さな合成レベル(テスト用プロジェクト)で `--cold` が一時フォルダに cook し、終了後に消え、JSON に必須の
  キーが揃い、**component 数・解決アセット数が既知の値と一致**する。`--warm` の 2 回目で `Cook.Run` が 0 回。
- 並列経路: ベンチの単一スレッド文脈で開くと、cook の要る依存が `ResolveDepsFirst` 経由(非同期経路)で解決される。
- 失敗の検出: 依存 1 件の cook を失敗させる / 例外を投げさせると、その回が `failed`・終了コード非ゼロ・中央値から除外。
- 前提条件: スキーマ無しで起動すると測らずに失敗する。
- ロック待ち: 同じ依存を持つ 2 要求で一方の cooker を止めると、もう一方に `Cook.WaitLock(kind=asset)` が記録される。

**実装したテスト(2026-10-02)**: `AssetPathResolverTests`(キャッシュ置き場の差し替え・計測点の result/Run/ハッシュ量・
リスナー無しで null・`Cook.WaitLock(kind=asset)`)、`BenchLevelOpenTests`(UI 占有時間の和集合・単一スレッド文脈で
非同期経路に入り送信後に `AssetResolvesSettled`・記録用 resolver が false/例外を失敗として数える・中央値から失敗回を除く・
子の結果の採否・**runner 全体**: DI で resolver とプロジェクト設定(Experience)を差し込み、開く → スナップショット →
非同期の解決 → 完了待ち → 成否判定 を通す。成功なら登録 1 件、失敗する resolver ならその回が失敗)。
わざと壊す確認: 出力先を `IntermediateDir` に戻す / 完了通知を出さない / runner が解決の失敗を無視する → 該当テストが落ちる。
`ProcessJobTests`(子だけ止めても残る孫を、Job ごと止めて空を確かめられる。Terminate を無効にすると落ちる)。
**未自動化**: 親の処理の通し(子の起動・時間切れでの停止・一時フォルダの片付け)。Bistro での手動実行で確認した:
`--cold --timeout-seconds 30` → 失敗・終了コード 1、子のツリーが止まり(zen / Zen-ShaderCompiler の残りなし)、既定の Cooked の
最新時刻と DerivedCache のファイル数が前後で不変、一時フォルダは消えた / `--warm --repeat 2` が子プロセス 2 回で成功。

## 8. 結果(Bistro。2026-10-02、24 論理コア、Debug ビルドの zen)

| | 合計 | うち OpenSceneAsync | UI 占有 | cook した数 | CPU 合計 |
|---|---|---|---|---|---|
| cold(空キャッシュ) | **69.7 s** | 0.11 s | 0.08 s | 1881 | 829 s |
| warm(cook 済み) | **3.0〜3.5 s** | 0.11 s | 0.09 s | 0〜61 | 56〜62 s |

エンティティ 1300 / コンポーネント 3895 / 登録したアセットパス 1833。

- **未 cook の 1 分はほぼ全部がメッシュの cook**: `Cook.Run[StaticMeshCooker]` = 1296 個で延べ 1027 s(1 個最大 16.6 s)。
  テクスチャは 405 枚で延べ 64 s、マテリアルインスタンスは 180 回で延べ 170 s。開く処理そのもの(読み込み・Hydrate・
  スナップショット)は 0.1 s 台で、UI はほぼ止まっていない。ZTFS の高速化はこの数字にはほぼ効かない。
- **同じ依存の待ち合わせ**: `Cook.WaitLock[kind=asset]` が延べ 367 s(2487 回)、`kind=output` は 0.007 s。別の解決要求が
  同じ依存(共有のテクスチャや親マテリアルと推測。どのアセットかは未集計)の cook を待って合流している。
- **warm でもソースを 47 GB ハッシュしている**: `zen.editor.hash.bytes[purpose=src]` = 47 GB。`Cook.StaticKey` が 9584 回
  (アセット 1833 個に対して)。テクスチャは 4864 回解決され、メモリキャッシュに当たる場合も `BuildStaticKey` が毎回ソース全体を
  ハッシュする(`AssetPathResolver.TryResolve` → `CookManifest.BuildStaticKey`)。warm の 3.5 s の大半はこれ。
- **warm でもマテリアルインスタンスが cook し直されることがある**: cold 相当の直後の warm で 61 個、次の回で 33 個、その次から 0 個。
  数回で収束するが、1 回で新鮮にならない理由は未調査(親や依存の解決順と鮮度記録の関係を疑っている)。
- **計測自体のコスト**: warm を 3 回ずつ(別プロセス)。テレメトリあり 3.45 / 3.23 / 2.99 s(1 回目は 33 個 cook)、
  なし 2.96 / 2.84 / 2.10 s。中央値の差は 0.38 s だが、回ごとのばらつき(2.1〜3.0 s)と同程度で、まだ判定できない。
  回数を増やして測り直すまで「誤差内」とは言わない。

### 8.1 メッシュ cook が遅い原因(2026-10-02 調査)

一時的にネイティブ側(`ZenCookStaticMesh`)へ段階別の時間計測を入れ、cold の 1296 メッシュで集計した(延べ 1335 s =
書き出し 849 / MikkTSpace 254 / メッシュレット・LOD 231 / 読み込み・コリジョン ≈0)。1 個の中央値は 21 ms で、重いのは一部。

- **並列にすると 1 個が 27 倍遅くなる**: Paris_Building_08(19542 三角形)は単体 0.58 s、ベンチ中は 15.7 s。
  同じメッシュを**別プロセスで 12 本同時**に cook すると各 0.85 s(1.5 倍)= CPU の取り合いではなく、プロセス内の共有物の取り合い。
- **cdb でスタックを採ると、プロセス全体で 1 つのロックを 2 か所で取り合っていた**:
  1. `zen::Memory::Allocate/Deallocate` の追跡リスト(`LinkAllocation` / `UnlinkAllocation`)を守る**スピンロック 1 個**
     (`Sources/Core/Private/Memory/Memory.cpp`。待機中に CPU を明け渡さない。構成による `#if` が無いので全構成・ランタイムでも同じ)。
     1 回目の採取でネイティブのスレッド 27 本中 22 本がここで回っていた。
  2. それを外す実験をすると、詰まりが **Debug 版 STL のイテレータ検査のグローバルロック**(`std::_Lockit` → `_Mtxlock`)へ移り、
     合計時間は変わらなかった(76 s)。ツール(`Zen-MeshCookHost.dll` ほか)は Debug 構成でしか配備されない
     (`CommonTarget.GetWin64HostToolTargets`)ので、イテレータ検査が常に有効。
- **書き出しの段**: 新しい CAS チャンクごとに `Flush`(`FlushFileBuffers`)している(`AssetFile.cpp` の `StoreAssetCasChunk`)。
  単体でも書き出しが 1 個の時間の約 4 割。再生成できるキャッシュへの書き込みに強制書き込みが要るかは要検討(並列時の寄与は未計測)。

直し方の候補(未実施): ①ホストツールを Release 構成でも作って cook はそれを使う(イテレータ検査と Debug の遅さが同時に消える)
②メモリ追跡リストを既定で無効にし、リーク検査が要るとき(テスト)だけ有効にする(ランタイムにも効く。設計 = MemoryProfiling.md §3)
③CAS チャンクの強制書き込みをやめる ④メッシュ cook を別プロセスのワーカーで回す(①②を待たずに効く回避策)。
ロックが無ければ、延べ時間は単体の時間の合計程度(推定で数十 s。24 コアで割ると数 s)まで縮む見込み(推定・未計測)。

## 9. ネイティブの構成(Profile 既定)と cook の決定性(2026-10-03)

§8.1 の 2 つ目のロック(Debug STL のイテレータ検査)を避けるため、エディタ / zen.exe が使うネイティブのバイナリを **既定で Profile** にした。
**ランタイムと cook 用ツールの構成は独立に選ぶ**(UE で DebugGame Editor にしてもエンジン側の cook 処理は最適化ありのまま、と同じ考え):

| 対象 | 置き場 | 切り替え | 既定 |
|---|---|---|---|
| ランタイム(ビューポートの `Zen-Entry`) | `binaries/win64/<debug\|profile>/` | Preferences › Runtime › Native configuration | Profile |
| cook 用ホストツール | Debug = `binaries/tools`、Profile = `binaries/tools/profile` | エディタ = Preferences › Runtime › Cook tools configuration、zen.exe = 全体オプション `--cook-tools-config debug\|profile` | Profile |

- ゲーム / エンジンを追うときはランタイムだけ Debug にする(cook は Profile のツールのまま = cook し直さない)。cook 用ツールを Debug に
  するのは cooker 自体を追うときだけ。環境変数では切り替えない(2026-10-05 廃止。出どころはエディタの設定か zen.exe の引数だけ。
  エディタが起動する zen.exe = Standalone Game の cook には、エディタが自分の構成を `--cook-tools-config` で渡す。知らない名前は失敗)。
  選んだ構成のバイナリが無ければ、別の構成へ黙って替えずに失敗する
  (`EngineTools.MissingToolMessage`)。
- cook 用ホストツール(`CommonTarget.GetWin64CookToolTargets` = Debug + Profile。Fbx2Asset(Host)・Gltf2Asset・MeshCookHost・
  PlacementBakeHost・PrefabCookHost・TerrainCooker(Host)・TextureCooker(Host)・UiLayoutCookHost)は構成ごとに並べて置く。Profile の
  ホスト DLL は Core 等を内蔵した自己完結 DLL。ビルド時に使うツール(HeaderTool・ShaderBuild・ShaderCompiler)は Debug のみ。
  メイン sln の Debug / Profile のフルビルドがそれぞれの構成のツールも作る。
- **cook キャッシュの鍵にはツールの構成を入れる**(`EngineTools.ComputeToolSourceStamp` の target = プラットフォーム|構成|ツールチェーン)。
  理由 = エンジンは `/fp:fast` でビルドされており、Debug と Profile で cook の出力が変わる。普段は全員 Profile のツールで cook するので鍵は割れない。

### 9.1 cook の決定性(構成をまたいだ一致)
検査 = `zen bench cook-determinism <asset> [--closure]`(両構成のツールで別々の空キャッシュへ cook し、product と CAS の実体を比べる。
不一致なら非ゼロ終了・両方を残す。子プロセスへは zen.exe の全体オプション `--cook-tools-config <構成>` と `--cook-cache-dir <置き場>` で渡す)。Bistro(closure)の結果:
- テクスチャ 405・マテリアルインスタンス 132・その他: **一致**。ただし最初はテクスチャの sRGB の mip が 1 ずれていた
  (`std::pow(float)` が最適化で変わる)→ 変換を定数表(`SrgbTables.inl`。生成 = `Engine/Tools/Python/gen_srgb_tables.py`)にして一致。
- **メッシュ 1296 中 1295 が不一致**(既知の制限)。接線・簡約・量子化・バウンディング等の浮動小数点が `/fp:fast` の下で最適化により変わる。
  直すには cook の DLL に入る自前ライブラリ(Core のインライン数学を含む)を `/fp:precise`(+ `/fp:contract` 無効)にする必要があり、
  ヘッダのインライン関数は COMDAT でどちらの版が残るか任意なので部分的な切り替えは効かない。ビルド済みの MikkTSpace / meshoptimizer の
  Debug / Release の設定も未確認。構成をまたいだ共有(cook サーバー等)をするなら、そのときに取り組む。
- 並列 cook で Profile のツールが偶発的に「書込失敗」していた: CAS へ同じ内容(単色の小 mip 等)を同時に公開すると、付け替え中の相手の
  ファイルが一瞬開けない → `StoreAssetCasChunk` で短い間隔の再試行を入れた(Debug でも潜在。再発しないことは 1 回の検査でのみ確認)。

## 10. ソース内容ハッシュの埋め込み(2026-10-03)
warm の主因(`BuildStaticKey` が解決のたびにソース全体をハッシュ = 1 回 47〜50 GB)を、書いたときに 1 回だけ計算して封筒に入れる
形に変えた。設計の真実 = AssetSystemV2.md §6「ソース内容ハッシュの埋め込み」(Codex 設計レビュー 3 巡・7 件採用)。
計数: `zen.editor.source_identity.lookups[how=stamped|computed|file]`。記録の検査・移行 = `zen assets verify-hashes [--fix]`。

Bistro(同じ機械・Profile の cook ツール):

| | 埋め込み前 | 未記録(その場で計算) | 記録後(`--fix`) |
|---|---|---|---|
| cold | 23.4 s | 28.8 s | **17.5 s** |
| warm | 2.8 s | — | **0.61〜0.65 s** |
| `hash.bytes[purpose=src]` | 49.6 GB | 47.3 GB | **0**(11175 回すべて封筒を読むだけ) |

- 鍵の形が変わる(`src2:`・依存も `znas1:`)ので、変更直後の最初の warm は全部作り直し(実測 15.8 s、`warmWasCold`)。
- Sandbox の 3096 アセットを `--fix` で記録し、`verify-hashes` で全件一致を確認。
- cold の残り 17.5 s の内訳は未分析(§8 の残課題: 共有の依存をスレッドを止めて待つ `Cook.WaitLock`、マテリアルの Slang 直列起動、
  大きなテクスチャの BC7 が 1 スレッド)。

## 11. 解決の重複排除と非同期の待ち(案 B。2026-10-03)
**変えたこと**:
- `AssetPathResolver.ResolveAsync`: 同じ id の cook は `_inFlight`(id → Task)で 1 本にまとめ、後から来た要求はその Task を
  **非同期で待つ**(旧: per-id の `Monitor` でスレッドを止めて待っていた)。先行の失敗は合流者もそのまま受ける(失敗は残さず、
  次の要求で再試行)。合流後は自分の鍵で新鮮かを見直す(待っている間にソースが変わっていれば自分が cook する)。
- cook 本体は枠(`SemaphoreSlim`、論理コア数)を取ってスレッドプールで走らせる。待つ側は枠もスレッドも持たない。
  cook の中から(cooker が)解決を呼ぶ入れ子は**合流も枠も使わず**、その cook のスレッドでその場で cook する(枠待ちの先行に
  合流すると、枠を持つ親たちと待ち合って止まる。同じ出力への同時書き込みは `CookService` の出力ロックが直列化)。
  循環ガードは `AsyncLocal` の連鎖。先行は表から取り除いて**から**完了を知らせる(合流者の見直しが完了済みの同じ Task を掴んで
  回り続けない)。待ちはすべて `ConfigureAwait(false)`(UI スレッドの同期 `TryResolve` から合流しても UI へ継続を送らない)。
- `SceneSyncService.ResolveDepsFirstAsync`: 深さごとの `Parallel.ForEach`(波)をやめ、ノードの解決が終わった時点で子の解決を
  始める(遅い兄弟を待たない)。ルートごとの枠(`_resolveSlots`)は廃止(待つ要求はスレッドを持たないので不要)。
- `ISyncAssetPathResolver.ResolveAsync`(既定 = 同期の `TryResolve` を包む)。ベンチの記録用 resolver も非同期版を転送する。
- 計測: `Cook.WaitLock[kind=asset]` は非同期の待ち(延べ時間はスレッドを止めていない)、`Cook.WaitLock[kind=slot]` = 枠の待ち、
  `Cook.Resolve[result=joined]` = 先行に合流した解決。

**結果(Bistro cold)**: 17.8 s / 21.5 s、レビュー修正後 16.1 s(変更前 17.5 s)= **ほぼ変わらない**(warm 0.85 s)。CPU は 83 s(平均 4.7 コア)のまま、
`Cook.Run` の延べが 171 s → 378 s(1 本あたりが倍)。cold 中のネイティブスタック(cdb、2 回)= cook のスレッド 24 本のうち
**19 本が `NtFlushBuffersFile`**(MeshCookHost の `StoreAssetCasChunk` が CAS のチャンクごとに `FlushFileBuffers`)、別の瞬間は
11 本が `RenameFile`(同じく CAS の公開)。= 今の律速は**ディスクの同期書き込み**で、待ち方を非同期にしても同時に走る cook が
ディスクの待ち行列に並ぶだけ。B はスレッドを止めずに待つ構造の整備としては効いている(待ちでスレッドプールが塞がらない)が、
時間を縮めるには CAS のチャンクごとの同期書き込みを見直す必要がある(未決定。耐久性と引き換えなのでユーザー判断)。

Codex 実装レビュー 3 巡(トピック resolve-dedupe-async-impl): 入れ子の解決の永久待ち・UI コンテキストでの永久待ち・計測例外での枠の喪失・
テストの検出力の 6 件を採用して修正(入れ子と合流の退行は、わざと壊すとテストが落ちることを確認)。

### 11.1 CAS の同期 flush を外す試験(2026-10-03。採用せず、元に戻した)
Codex と相談(トピック cas-durability)し、まず効果だけを測った: `StoreAssetCasChunk` の `Flush()` を外した Profile の cook ツールで
cold 3 回 = **15.6 / 17.8 / 18.8 s**(flush ありと同じ範囲)。メッシュの `Cook.Run` の延べは減ったが全体は縮まない → flush は律速ではない。
同じ cold 中のマシン全体の CPU 使用率(1 秒ごと)と `Zen-ShaderCompiler.exe` の同時数:

```
20%/0  72%/11  99%/17  100%/21  100%/21  100%/18  97%/7  48%/1  3%/0  2%/0
67%/7  86%/12  19%/12  96%/10  87%/12  66%/1  22%/0  14%/0  6%/0  10%/0
```

= 前半はシェーダコンパイラのプロセスが 11〜21 本同時に走って **CPU が飽和**、途中に約 2 秒のほぼ無負荷の谷、最後に約 4 秒の低負荷の尾。
ベンチの `process.cpuMs`(80 s 前後)は自プロセスだけで、別プロセスのシェーダコンパイラを含まない(実際の CPU 消費はもっと多い)。
次に効くのは (1) マテリアルのシェーダコンパイルの回数・起動の削減(案 C)と、(2) 谷と尾で何を待っているかの特定
(現状のベンチは span の集計だけで時刻の並びを持たないので、時系列の記録が要る)。

### 11.2 シェーダコンパイルの合流と時系列(2026-10-03)
- `MaterialBake.CompileCached` に進行中のコンパイルへの合流を足した → Bistro cold のシェーダコンパイラの起動 **55 → 7 回**(必要な DXIL の種類数)。
  ただし cold は 23.4 / 19.6 / 12.7 s で縮まない(ばらつきが大きい。同じマシンで別の作業が並行している影響の可能性 = 未確認)。
- 時系列の記録: `zen bench level-open … --timeline <path>` で、子プロセスが全 span を Chrome の trace 形式で書く(Perfetto / chrome://tracing で開く)。
  `Cook.Resolve` に `id` tag。0.5 秒ごとの集計(12.7 s の回):
  - 0.5〜3.5 s: **MI の cook 約 20 本が cook の枠を握ったまま、合流先のコンパイルを待つ**(枠が他へ回らない)。
  - 5.0〜6.5 s: 公開(`Cook.Publish` / `Cook.DdcStore`)17 本が 1.5 s 動かない(I/O の詰まり。原因未特定)。
  - 8.5〜12.7 s: テクスチャの cook(依存として後から見つかり、メッシュの後ろに並ぶ)。
  → 次は MI の cook がシェーダを作らない形(Docs/Design/MaterialInstance.md)。公開の停止は別途。

### 11.3 マテリアルインスタンスを「根 + 上書きだけ」に(2026-10-03。Docs/Design/MaterialInstance.md)
- MI の cook はシェーダもブロックも作らない → Bistro cold の `Cook.Run[cooker=MaterialInstanceCooker]` 延べ **208 s → 3.9 s**(最大 1.2 s)。
  cold 15.2 s・warm 0.91 s(初回の warm は版変更で全部作り直し 12.0 s)。登録数 1833 → 1835(根のマテリアル 2 個がランタイムに載る)。
- 時系列: MI は一瞬で終わり、0〜9 s はメッシュが cook の枠(24)をほぼ使い切り、テクスチャは 5〜15 s に約 20 本並行。根のマテリアル 2 個の
  シェーダコンパイル(5.5〜12.5 s)は律速ではない。**枠がほぼ常に埋まっている = cold は cook の総仕事量 ÷ コア数に近い**。
  次は cook 1 本あたりの効率(メッシュの cook・テクスチャの BC7)か、共有の派生キャッシュ(cook サーバー)。
