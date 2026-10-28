# Zen ゲームプレイ・プログラミングモデル(C# = Blueprint / engine = C++)

Unity の 2 大論争(「Update をやめて UniTask」「MonoBehaviour から Pure C#」)は、実は
**「ゲームロジックを誰が所有するか」という 1 つの問い**に還元できる。本ドキュメントは、Zen が
その両方の轍を踏まないためのゲームプレイ層の設計を定める。

---

## 0. 根本原則

- **engine = C++ のみ・C#-agnostic。C# = Blueprint 相当のゲームプレイ層。** engine は C# を一切知らず、
  C# は C++ を消費するだけ(拡張はしない)。
- **道具を提供する・結合を強制しない。** engine は道具(プリミティブ)を出し、app プログラマが合成する。
  「ロジックは必ずエンジン結合オブジェクトに置け」と**強制しない**のが肝。
- **再利用可能なもの → C++ / ゲーム固有の合成 → C#。** CharacterController の教訓(ソルバ=C++、移動モード=C#)
  と同じ切り分けを全体へ適用する。
- **IoC の向き**: 「エンジンがコードを所有する」(継承・Update で呼ばれる)を**唯一のモデルにしない**。
  「自分のコードが所有しエンジンを呼ぶ/待つ」(POCO・async)を一級市民として並置する。

---

## 1. ロジックの 3 分類(問題の形で道具を選ぶ)

app プログラマは、ロジックの性質で道具を選ぶ。**唯一のハンマー(Unity=Update+MonoBehaviour)にしない。**

| 性質 | 道具 | 層 |
|---|---|---|
| 連続(1 個の挙動・毎フレーム) | `[Update]` メソッド(Scheduler 登録・薄いアダプタ) | edge |
| 逐次/時間(遅延・シーケンス・カットシーン) | **async / `ZnTask`**(入口は `OnSimulate`) | edge(フロー) |
| 複雑なゲームルール(戦闘/AI/インベントリ) | **Pure C# ドメイン(POCO・同期)** | **core** |

- 逐次ロジックを `OnUpdate`+状態フラグに寸断しない → **async へ**(Unity の一番の痛みの回避)。
- **この 3 つで実アプリの gameplay はカバーできる。** AAA でも gameplay は OOP(UE `AActor`/`Tick`)であり、
  gameplay 全体を ECS で書くのは普通ではない。

### 大量シミュ(数千 entity)= gameplay-C# の道具にしない(YAGNI)

DOTS 型の「System(DOD)経路」を **gameplay-C# の 4 つ目の道具としては作らない**。理由:

- DOD が本当に効くのは狭い(群衆/boids・パーティクル・RTS ユニット・破壊片・弾幕・foliage)。汎用 gameplay ではない。
- **Zen ではその手のホットパスは既に engine 側(C++/GPU)**: 物理=Jolt / スキニング=GPU compute /
  meshlet cull=GPU。「C# script で数千体を毎フレームループ」自体がレア。
- もし将来 **本当に** 必要になったら、DOTS 型 ECS を C# に足すのではなく、**その処理を engine の C++ system
  (+必要なら GPU)にする**(物理/スキニングと同じ棚)。**gameplay-C# の API は増やさない。**
- DOTS の教訓は「別世界・all-or-nothing・複雑さ」を継がないこと。統一エンティティモデルを壊してまで
  gameplay に持ち込む価値はない。

---

## 2. 層構造: core(POCO)⇄ edge(adapter / flow)

### core = 純粋・同期の POCO ドメイン
ゲームルール/状態遷移/判断。**engine 非依存・`await` しない・決定的・単体テスト可。**
例: `combat.Resolve(a, b) -> Result` / `inventory.TryAdd(item) -> bool`。

### edge = engine 結合の薄い層
- **`Component`(アダプタ)**: 入力読み・entity/transform・物理など engine 結合が要る境界**だけ**。
  MonoBehaviour 相当だが **god-base にしない** — serialization(schema 出力)は `[ZnProperty]` opt-in、
  毎フレーム処理は `[Update]` opt-in(§6)。「継承すれば不可分に付いてくる塊」を作らない。
- **`ZnTask` フロー**: 時間で並べる(`await MoveTo(x); domain.OnArrived(); await Delay(2); domain.Next();`)。

### 境界線 = 「`ZnTask` を await するか / entity に触るか」
- **await する / entity・transform に触る = edge(結合)。**
- **await しない / engine 型に触らない = core(POCO)。**
- **合成 > 継承**: `Component` はドメインを**持つ**(has-a)だけで、全ロジック**である**(is-a)にしない。
- **「POCO」は純度チェックではなく「結合を縁に閉じ込める」こと。** ゲームプレイで結合ゼロは不可能。
  目標は「コア(ルール)は純、時間/フレーム/IO は縁へ」。backend の clean architecture(domain=同期純・
  async は application 層)と同型。

> **重要な帰結**: `ZnTask` を await した時点でそのコードは POCO ではない(フレーム/時間=engine 結合)。
> これは矛盾ではなく、`ZnTask` が **core⇄edge の境界そのもの**だから正しい。domain は await しないので汚れない。

---

## 3. async の設計: プリミティブ(engine 契約)と ライブラリ(同梱・差し替え可)を分ける

> **2026-09-29 改訂**: ZnTask の寿命の意味(スコープの木・Cancel / Abort・await してよいもの・`Race`)は `ZnTask.md` で確定した。
> 寿命の契約は「entity/world 寿命の CancellationToken」ではなく**スコープの木**になる。差し替えるライブラリもこの契約を満たす必要がある。

Unity は awaitable フックだけ提供し、まともな組み込みを何年も出さず、**コミュニティが UniTask を作らざるを
得なかった**。教訓は「フックだけにしろ」ではなく **「フック(契約)をクリーンかつ完全に出せ」**。

| | 中身 | 置き場 |
|---|---|---|
| **awaitable プリミティブ(契約)** | ① continuation を**指定 tick 位相・ゲームスレッド**で再開 ② **entity/world 寿命に紐づく `CancellationToken`** ③ frame/time 取得 | **engine(ZenManaged コア。C++ tick 位相が裏)。必須・安定** |
| **エルゴノミクス(ライブラリ)** | `ZnTask` 型 + `Delay/NextFrame/Until/WhenAll`、cancel ヘルパ | **プリミティブの上の C# ライブラリ。first-party 同梱・差し替え可** |

- **プリミティブは engine が持つしかない**(C++ ループ + managed pump + 寿命→cancel の対応が要る)。
  これが**あらゆる async ライブラリが刺さる port(契約)**。小さく安定。
- **`ZnTask` はこの契約だけを消費する薄いライブラリ**。UniTask 移植でも自作でも engine 無改造で差し替え可能。
- **"plugin" = Yes(分離・契約の上・差し替え可)だが、"third-party を探しに行かせる" = No(箱に同梱)。**
  Unity との差は**探させない**こと。
- 条件: **ループ統合**(スレッドプール async は禁止=非決定的でゲーム状態が壊れる)、**アロケーションフリー**
  (`System.Threading.Tasks` の GC スパイク回避)、**寿命 cancel**(`WorldObserver` の destroy で engine が
  `CancellationSource` を叩く → entity 破棄で await 自動 cancel。"破棄後 await" フットガンを構造的に封じる)。
- **AOT 副作用**: 契約を clean に保てば、`ZnTask` を AOT-hostile 実装から AOT-friendly 実装へ差し替え可
  (zen-cook / `ZenManaged.SourceGen` の reflection-free 路線と整合)。

---

## 4. Unity の轍 → Zen の回避

| Unity の過ち | Zen の回避 |
|---|---|
| `Update()` を MonoBehaviour ごとに reflection/interop 呼び(数千で overhead) | **C#↔C++ 境界を 1 フレーム 1 回でバッチ**(実装済)+ **[Update] は登録制**(持たない型はディスパッチゼロ) |
| Script Execution Order(グローバル順序設定) | `TickScheduler` の**明示 tick 位相**を C# へ公開(`[Update(UpdatePhase.X)]`) |
| ループ統合 async が標準に無く UniTask 後付け | **クリーンな awaitable 契約 + 良い既定 `ZnTask` を箱に**(探させない) |
| MonoBehaviour god-base にドメインまで押し込む | **`Component` を薄いアダプタに** + **POCO ドメイン + 合成**を既定に + schema/serialization opt-in |
| スレッドプール async でゲーム状態破壊 | **ループ統合・決定的**(tick 位相再開・ゲームスレッド) |
| Task のアロケーションで GC スパイク | **アロケーションフリー awaiter** |
| 破棄後の await フットガン | **entity 寿命に紐づく cancel**(`WorldObserver` 駆動) |

---

## 5. Zen の現状と差分

**既にある(強み)**:
- `TickScheduler`(4 位相・deterministic な順序)= tick 位相契約の土台。
- C#↔C++ 境界が **Update 1 回/フレームでバッチ**(Unity の per-object interop を回避済)。
- `Component`(§6 の宣言的コンポーネントモデル + `Entity.GetComponent<T>()`)。
- `WorldObserver`(entity destroy イベント)= 寿命 cancel の駆動源。
- `ZenManaged.SourceGen`(reflection-free 化・NativeAOT 布石)。

**状態(このモデルの実装)**:
1. ✅ **awaitable プリミティブ(契約)** — 実装済。`ScriptHost` が Update/FixedStep/PreRender の 3 位相で
   `ZnTaskScheduler.Pump` を駆動、`ZTime.FrameNumber`、detach で `CancelOwner` / play→edit で `CancelAll`。
2. ✅ **`ZnTask`(first-party ライブラリ)** — 実装済(`ZnTask.cs`。プール式 zero-alloc・version トークン・
   `NextFrame/NextFixedStep/NextPreRender/Delay/WaitUntil/WhenAll/WhenAny`・`script.tasks` 診断・セルフテスト)。
3. ✅ **宣言的コンポーネントモデル(§6 フェーズ 1〜4)** — 実装済。`[Component]` + `Component` 基底 +
   `[Update]` Scheduler 登録 + 統一 GetComponent + `OnSimulate` + `[RequireComponent<T>]`。
4. **POCO ドメイン + 合成をロジックの既定に**(ドキュメント/サンプルで誘導)= engine 作業ゼロ、ただの plain C#。
5. ❌ **System(DOD)経路は作らない(YAGNI)**。必要になれば engine 側 C++/GPU(§1 参照)。gameplay-C# には足さない。

---

## 6. 宣言的コンポーネントモデル(2026-07 改訂)

**方針改訂**: 従来は「基盤は ①② で完成・新規道具なし」としていたが、オーサリング面を Verse 型の
「時間軸をコードの上下として書く」体験へ寄せるため、コンポーネントモデルを宣言的に再設計する。
仮想 `OnUpdate` 中心 → **async ループ(`OnSimulate`)を将来の第一級**とし、毎フレーム処理は明示 opt-in に降格する。

### 6.1 プロジェクトのレイアウト(2026-10-27: csproj / sln / obj を Scripts/ の外へ)

Unity と同じ「ソースの置き場にはソースしか無い」形にする。`Scripts/` は Content Browser の `/Scripts` マウントなので、
ここにビルドの道具や中間物があるとそのまま見える(無視規則で隠すのではなく、置かない)。

| 場所 | 中身 | 誰が作るか |
|---|---|---|
| `<Project>/Scripts/**/*.cs` | ゲームスクリプトのソースだけ | ユーザー(New C# Script…) |
| `<Project>/<Name>.Game.csproj` | SDK 形式。`EnableDefaultItems=false` + `<Compile Include="Scripts/**/*.cs" />`(csproj が直下にあるので既定 glob は使わない。Assets/ や Saved/ を走査させない) | `ScriptWorkspace.EnsureProject`(無いときだけ。手書きは尊重) |
| `<Project>/<Name>.Game.sln` | csproj 1 つの最小 sln。IDE の作業ファイル(`.vs/` `.idea/`)もここに生まれる | `ScriptWorkspace.EnsureSolution`(無いときだけ) |
| `<Project>/Directory.Build.props` | エンジン生成(印 `zen-generated: ScriptWorkspace`)。`BaseIntermediateOutputPath` を `Intermediate/Scripts/<csproj 名>/obj/` へ。ユーザーの設定は隣の `Directory.Build.user.props`(あれば import) | `ScriptWorkspace.EnsureDirectoryBuildProps`(印があれば更新、無ければ触らない) |
| `<Project>/Binaries/Managed/Game.dll` | 出力。ランタイムが watch してホットリロード | `dotnet build` |
| `<Project>/Intermediate/Scripts/<csproj 名>/obj/` | 中間物 | `dotnet build` |

- `BaseIntermediateOutputPath` は SDK の props より前に決まっていないと効かないので csproj ではなく `Directory.Build.props` に置く
  (MSBuild はプロジェクトのフォルダから上へ最初の 1 つを拾う)。csproj の形を標準のままにでき、手書き csproj にも同じ場所が効く。
- 旧レイアウト(csproj / sln が `Scripts/` の中)は読み取りだけ互換(見つかればそれを使う)。移行は csproj と sln を直下へ動かし、
  `OutDir` / `ZenManagedDir` の相対パスを 1 段浅くして、`EnableDefaultItems=false` と `Compile` の glob を足す(サンプル 4 つは移行済み)。
- C# コンパイルは `dotnet build`(MSBuild / .NET SDK)が真実のまま。Unity が自前パイプラインなのは 2005 年の制約の名残で、
  2026 年に新しく選ぶ理由は無い(Godot 4 も SDK 方式)。見え方だけを Unity に寄せる。

### フェーズ 1(実装済): `[Component]` + `[Update]` Scheduler 登録

```csharp
[Component]
public sealed partial class Door : Component
{
    [ZnProperty] public float OpenDuration = 0.5f;

    public override void OnAddedToWorld() { }      // 低頻度ライフサイクル=virtual で十分
    public override void OnRemovingFromWorld() { }

    [Update]                                        // 毎フレームは明示 opt-in(位相指定可)
    private void Update(in TickContext context) { } // 持たない型はディスパッチコスト完全ゼロ
}
```

- **登録 = `[Component]` 明示 opt-in**(継承だけでは登録されない。generator が警告 ZENSG002)。
- **エディタの追加メニューも別途 opt-in = `[Component, AddComponentMenu("Scripts/Door")]`**(2026-09-22)。`[Component]` は
  「ランタイムに登録する」、`[AddComponentMenu]` は「エディタの追加メニューに出す」で役割が別(内部用・基底は登録だけして出さない)。
  C++ の `ZNCLASS(AddComponentMenu = "…")` と対称で、schema の `addComponentMenu` を SchemaExport / SourceGen が同じ形で出す。
  New C# Script のテンプレートは `Scripts/<名前>` を付ける。詳細は EntityReference.md「追加メニューは opt-in」。
- **descriptor(`ComponentDescriptor`)が単一の継ぎ目**: Create/Apply(ZTBS)/schema/Updates を
  `ZenManaged.SourceGen` が `ComponentRegistration` へ静的に焼く(reflection-free・NativeAOT 布石)。
- **`[Update(UpdatePhase.Update|FixedStep|PreRender)]`**: managed pump の 3 位相へ登録制ディスパッチ
  (ScriptHost の位相別 tick リスト)。仮想 OnUpdate は廃止=「全インスタンス無条件毎フレーム呼び」を構造的に排除。
- **位置の読み口は 2 つ**(PhysicsDisplayInterpolation.md §3.3): `CharacterControllerComponent.TryGetState` / `RigidBodyComponent.TryGetPose` = 物理の真実
  (固定ステップの結果。判定・移動の判断はこちら)。
  `Entity.GetLocalTransform` / `Entity.GetWorldTransform` = Transform(物理で動く Entity では固定ステップの間を補間した「画面に出ている位置」で最大 1 歩遅れ。
  カメラ追従・エフェクトの発生点・名札はこちら)。UE / Unity と同じ分担。
- `UpdatePhase.PreRender` のカメラ追従は同じフレームの視点に反映される(カメラの確定は PreRender の後。CameraModel.md §9-1)。
- private メソッドの `[Update]` は partial クラスへの生成サンクで解決(推奨形)。public/internal は直呼び。
- ライフサイクル(低頻度=virtual。2026-10-28 に Verse の Scene Graph の部品と同じ名前・同じ順序へ):

  | 順 | 関数 | いつ | 書くもの |
  |---|---|---|---|
  | 1 | `OnAddedToWorld` | 取り付けた直後(edit / play 問わず) | 値の検証・自分の中の準備 |
  | 2 | `OnBeginSimulation` | Play でゲームの準備ができたとき(GameSession の準備完了 = GameRules がある)、その後の取り付けは直後 | すぐ終わる準備(出来事の購読・参照の取得)。待てない |
  | 3 | `OnSimulate(CancellationToken)` | 2 の直後 | 時間をまたぐ処理(待てる。下の 3.) |
  | 4 | `OnEndSimulation` | Play の停止・play 中の取り外し・Entity の破棄。**3 を取り消した後** | 確実な後始末(購読の解除) |
  | 5 | `OnRemovingFromWorld` | 取り外される直前(edit / play 問わず) | 自分の中の後始末 |

  - **始まりと終わりは必ず対**: `OnEndSimulation` は `OnBeginSimulation` を呼んだ個体にだけ呼ぶ(準備完了の前に外された個体には
    どちらも呼ばない。`OnBeginSimulation` が投げても `OnEndSimulation` は呼ぶ)。
  - **同じ時機に始まる個体は、全員の 2 が終わってから各自の 3 が始まる**(Play の開始・準備完了の瞬間・同じ attach バッチ =
    Prefab の生成)。誰かの待てる処理が動き出す時点で、全員の購読が済んでいる。
  - Play の開始の瞬間(準備完了の前)に呼ばれる関数は無い。ゲームの部品はルールがある前提で書ける(UE の `BeginPlay` と同じ時機)。
  - 旧名(〜2026-10-27): `OnEnable` → `OnBeginSimulation`(呼ぶ時機も Play の開始から準備完了へ)、`OnBegin` → `OnSimulate`、
    `OnDisable` → `OnEndSimulation`(始まった個体だけへ)、`OnRemovedFromWorld` → `OnRemovingFromWorld`。
    Zen の `OnEnable` は Unity の同名(部品ごとの有効・無効の切り替え)と意味が違い、取り違えの元だった。
- **重なりのイベント**(OverlapEvents.md §9): `OnOverlapBegin / OnOverlapEnd(in OverlapEvent)`(virtual。override しない型はコストゼロ)。
  受け手 = `ColliderComponent.NotifyOverlaps` の Collider。届くのは次の固定ステップの最初(スクリプトの `FixedStep` の前)で、受け手の Entity と
  相手の Entity の両方のスクリプトへ。全体の列は `Physics.OverlapEventsThisStep`。

### フェーズ 2〜4(実装済)

2. ✅ **Native proxy 統合** — `Entity.GetComponent<T>` / `AddComponent<T>` / `EnumerateComponents()` が
   Native/Managed 同形(backend は NativeComponentRegistry 登録有無で分岐・公開型に漏れない)。
   作法: **proxy はフィールドに保持**(毎フレーム Get しない)。
   **API の入口の決まり**(#102 / #103。全体は §7): 特定のコンポーネントへの操作はそのコンポーネントのメソッド
   (例 `CharacterControllerComponent.Teleport`。生成ラッパーは partial なので、手書きの partial で操作を足す)。
   ワールド全体・ビューへの問い合わせだけを静的サービスにする(`Physics.CastRay` / `Navigation.FindPath`)。
   `Entity` を引数に取る静的サービスは作らない。操作が効かない(相手が外れた・結線されていない)ときは例外にし、
   黙って何もしない経路を作らない(失敗が普通にある問い合わせだけを `Try*` / `bool` で返す)。
3. ✅ **`OnSimulate(CancellationToken)`**(2026-08-03。2026-10-26 に `OnSimulate(ComponentLifetime)` から `OnBegin(CancellationToken)`
   へ改名し、2026-10-28 に Verse の Scene Graph に合わせて `OnSimulate` へ戻した。引数は .NET 標準のトークンのまま)— play スコープの
   async ライフサイクル(Verse の `OnSimulate<suspends>` / Unity のコルーチンの `Start` に相当)。
   `OnBeginSimulation` の直後に起動。引数はその Component の ComponentScope(`ZnTask.md` §2)の `Token` で、
   シミュレーションの終わり(play 停止・detach・破棄)で `OnEndSimulation` の前に Cancel される(待機中の await に OperationCanceledException が入る=破棄後 await を
   構造的に封じる)。本体の ZnTask は起動時のスコープに属するので、トークンを渡し忘れても止まる。ループは
   `while (!cancellationToken.IsCancellationRequested)`(await の無い区間で自分を消した後も抜けられる)。独自のトークン型は作らない
   (`ZnTask.md` §2.1)。override しない型は起動コストゼロ(型ごとキャッシュ判定。descriptor へ焼く移行は ScriptHost.HasSimulate
   が単一の差し替え点)。同期の初期化は OnBeginSimulation、確実な後始末は OnEndSimulation(async の末尾が実行される保証は無い。置換ではなく併存)。
4. ✅ **`[RequireComponent<T>]`** — descriptor.RequiredComponents + attach 時の自動解決
   (OnAddedToWorld の前。C++ ZNCLASS(RequireComponent) と同じ意味論)。

---

## 7. C# 公開 API の作法(#103〜#108。2026-10-28)

ゲームのコードが呼ぶ C# の API(`ZenManaged` の public)を、次の 4 つの決まりで揃える。公開 API は使うコードが増えるほど
変えられなくなるので、新しい API(UI など)もこの決まりの上に作る。

### 7.1 入口: 主語が持つメソッドにする

| 主語 | 入口 | 例 |
|---|---|---|
| 特定の部品 | **その部品のメソッド・プロパティ**(生成ラッパーは partial。手書きの partial で足す) | `character.Teleport(p)` / `effect.SetInput("Rate", 2f)` / `skinnedMesh.PlayAnimation(req)` / `mesh.SetMaterial(0, m)` / `rigidBody.TryGetPose(...)` |
| 実行中の何か(再生・先読み) | **ハンドル型のメソッド**(値型。世代付きの id を包む) | `handle.Stop()` / `handle.SetRate(0.5f)` / `prefetch.State` / `prefetch.Cancel()` |
| ワールド全体・ビュー | **静的サービス** | `Physics.CastRay(...)` / `Navigation.FindPath(...)` / `Camera.SetTarget(view, entity)` / `Effect.Spawn(...)` |

- 主語の Entity・部品を引数に取る静的サービスは作らない(`Animation.Play(entity, …)` / `Effect.Stop(entity)` の形)。Entity や部品が
  **値**(カメラの目標・当たった相手)として渡るのは可。
- 部品へ操作を足すのに拡張メソッドを使わない(partial に書く)。拡張メソッドは null の受け手を許す必要があるもの(`IsAlive()`)だけ。
- 作るものは作る入口から(`World.CreateEntity` / `Entity.AddComponent<T>`。EntityCreationAndValues.md)。部品付きで作る便宜の静的
  サービス(`Effect.Spawn`)は**作った部品を返す**(以後の操作はその部品のメソッド)。

### 7.2 1 つの操作に口は 1 つ

- 同じ操作の別名・別経路を置かない。統一のコンポーネント API(`AddComponent<T>` / `GetComponent<T>` / `HasComponent<T>` /
  `EnumerateComponents()` / `RemoveComponent(Component)`)が唯一の口で、managed の部品もこれで付く。
- **列挙は「全部を 1 個ずつ」だけを置き、型で絞るのは呼び手**(2026-10-28): `World.EnumerateEntities()` と
  `Entity.EnumerateComponents()`。World に型で引く口(`World.GetComponents<T>()` の類)は作らない。部品同士の連携は、型での
  全体検索ではなく出来事(重なりの通知・C# のイベント)と直接の参照で組む。全体を見るのは開始時の 1 回などに限る。
  `Entity.GetComponents()` / `GetComponents<T>()` は `EnumerateComponents()` に置き換えた(同じ操作の口を 1 つに)。
- 型の無い名前で部品を付ける口(`AddComponent(string)`)は C# に置かない(名前で付けたい道具は Operations の `level.component.add`)。
- 部品の**保存される値**(エディタで決める値)は生成ラッパーの public プロパティが唯一の口。値を 1 つ書くだけのメソッドを足さない
  (`EffectComponent.Playing = false` が止める口。`Play()` / `Stop()` は作らない。Entity ごと消すのは `Entity.Destroy()`)。
- 同じ値を返す別名を置かない(`MaterialInstanceDynamic.GetBaseMaterial()` は `Parent` と同じなので消す)。

### 7.3 失敗の伝え方は 3 種類だけ

| 状況 | 伝え方 |
|---|---|
| ホストとの取り決めの誤り(interop の関数が渡っていない) | `InvalidOperationException`(`Native.Require`)。実行時の状況では起きない = プログラムの誤り |
| 操作の相手が居ない(部品が外れた・物理などに結線されていない・Entity が無効) | `InvalidOperationException`。黙って何もしない・既定値を返す経路を作らない |
| 引数の誤り(無効な Entity・無効な資産参照・種類の違うハンドル。例: クリップの再生にブレンドの値を書く) | `ArgumentException` / `InvalidOperationException` |
| 失敗が普通にある問い合わせ・要求(レイが当たらない・経路が無い・まだ読めない・優先度で負けた再生) | `Try*(…, out …)` / `bool` / 無効なハンドル / 結果の enum。何が「普通に起きる失敗」かは各 API の doc に書く |

- 判定の順は「取り決めの誤り → 引数の誤り → 相手が居ない → 普通の失敗」。`Try*` が `false` で吸収するのは「普通の失敗」と
  「まだ読めない(結線前・物理の無い World)」まで。取り決めの誤りと引数の誤りは `Try*` でも例外。
- 寿命のあるハンドルは「もう終わっている」ことが普通にある(停止・優先度での置換・Entity の破棄)。終わらせる操作(`Stop` / `Cancel`)は
  冪等で、終わったハンドルに呼んでも何もしない。値を変える操作(`SetRate` など)は終わったハンドルでは `false` を返す。
  生きているかは `IsPlaying` / `State` で読む。
- 容量で結果を切り捨てるときは、切り捨てたことを結果で返す(黙って捨てない)。native は「全部で何件あったか」を返し、
  managed は受け取った件数と比べる(`Navigation.FindPath` / `AnimPlaybackHandle.PollEvents` / `Entity.EnumerateComponents` /
  `World.EnumerateEntities`)。

### 7.4 種類・ID は型で表す

- 素の `int` / `uint` で種類や ID を渡さない。取り違えたらコンパイルで落ちる型にする。
  - 衝突チャネル = `enum CollisionChannel`(プロジェクトのチャネル 8 以降も同じ型の値)。種別の集合 = `[Flags] enum CollisionObjectTypes`。
  - ビュー = `readonly record struct View`(`View.Main`、`View.ForPlayer(i)`)。ナビの種類 = `NavAgentType`。先読み = `CameraPrefetch`。
  - ビューが在るかは `view.Exists`(native のカメラの添付が作ったビューだけが在る。今は View 0 だけ自動で作られる)。在らないビューへの
    操作は「相手が居ない」= 例外。在るかどうかが状況で変わる呼び手(`GameSession.Possess` の視点の切り替え)は、状態を変える前に
    `Exists` で確かめ、在らなければ視点を切り替えずに進む(操作権の付け替えを途中で止めない)。記録には「視点を切り替えたビュー」を
    残し、手放す(Release・参加者の離脱)ときは、切り替えたビューが今も在る場合だけ戻す。
  - 保存される値も同じ(`SpringArm.ProbeChannel` は `CollisionChannel`)。enum のタグ付きの値は数値で保存されるので、既存の保存値は
    そのまま読める(プロジェクトのチャネル 8 以降も同じ値)。
- 名前の文字列で引く口(入力のアクション・エフェクトの Input・`World.Find`)は、Input.json などから生成する型付きの名前か資産参照へ寄せる。
  生成器が要るので別段で行い、それまでは文字列のまま(この節の 7.1〜7.3 と型の置き換えを先に行う)。

### 7.5 移行の表(この節で消す・変える口)

| 今 | 後 |
|---|---|
| `Effect.Play(e)` / `Effect.Stop(e, mode)` / `Effect.SetInput(e, name, v)` | `effect.Playing = true/false`(生成のプロパティ)/ `Entity.Destroy()` / `EffectComponent.SetInput(name, v)`。`Effect.Spawn` は `EffectComponent` を返す。`EffectStopMode` は消す |
| `Animation.Play(e, req)` / `PlayBlendSpace(e, req)` | `SkinnedMeshComponent.PlayAnimation(req)` / `PlayBlendSpace(req)`(再生の器 = スキンメッシュ) |
| `Animation.Stop/SetRate/SetBlendParameter/GetStatus/IsPlaying/PollEvents(handle, …)` | `AnimPlaybackHandle` のメソッド。ハンドルは再生源の種類(クリップ / ブレンド)を持ち、クリップのハンドルへの `SetBlendParameter` は例外。`PollEvents` は切り捨てを返す |
| `Camera.*(…, int view)` / `Screen.*(…, int view)` / `Camera.MainView` | `View` 型。`Camera.PrefetchTarget` は `CameraPrefetch` を返し、`State` / `Cancel()` はその値のメソッド |
| `RigidBodyPhysics.TryGetPose(this RigidBodyComponent)` / `MeshComponentMaterialExtensions.*` | `RigidBodyComponent` / `MeshComponent` の partial のメソッド |
| `CreateDynamicMaterialInstance` / `CreateAndSetMaterialInstanceDynamic` / `…FromMaterial` | `MeshComponent.CreateDynamicMaterialInstance(element, parent = null)` の 1 つ |
| `AddScript<T>` / `GetScript<T>` / `RemoveScript<T>` / `AddComponent(string)` | 統一のコンポーネント API |
| `CollisionChannel` の int 定数 / `ObjectTypeBit` / `uint objectTypeMask` / `PhysicsHit.ObjectChannel`(int) | `CollisionChannel` / `CollisionObjectTypes` |
| `Physics.QueryCastRay`(面の意味論 + 表示レイヤ) | `Physics.CastRayOnSurfaces`(何が違うかを名前に。`Query` は区別にならない) |
| `Physics.QueryCastBox`(表示レイヤ。開始時の重なりは fraction 0。面の意味論は効かない) | `Physics.CastBox(…, layers)`(CastRay / CastSphere と同じ族。違いは表示レイヤの引数だけ) |
| `Navigation.*(…, int agent)` / `FindAgentType(name)` → −1 / `FindPath` の黙った切り捨て | `NavAgentType` / `TryFindAgentType` / `NavPathStatus.Truncated` |
| 未結線で `false`・既定値・何もしない(`Camera` / `Screen` / `Physics` / `Navigation` / `Effect` / `MaterialInstanceDynamic` …) | 7.3 の 3 種類 |
| `Entity.Visible` が無効な Entity でも true | 例外(7.3) |
| `Entity.GetComponents()` が 64 件で黙って切り捨て | 全件を返す(足りなければ取り直す)。のちに `EnumerateComponents()` へ |
| `Entity.GetComponents()` / `GetComponents<T>()` | `Entity.EnumerateComponents()`(型は呼び手が `OfType<T>()` で絞る) |
| `MaterialInstanceDynamic.GetBaseMaterial()` | `Parent` |
| `SpringArm.ProbeChannel`(int) | `CollisionChannel` |
| `ZTime` が `Input.cs` の中 / 製品比較のコメント | 自分のファイルへ / コメントは機能を直接書く(AGENTS.md §7) |

サンプル(Samples/)、エンジンの C# の呼び手(`Gameplay/GameSession.cs`・`Camera/SpringArm.cs`)、自己試験スクリプト
(`ZenManaged/SelfTest`)も同じ変更で書き換える(旧い口は残さない)。自己試験は名前の置き換えだけにせず、新しい失敗の契約
(無効な相手で例外・終わったハンドルの値の変更は false・停止は冪等・ブレンドの値が実際に効く)を別々に確かめる形に直す。

この段で足したもの: `Entity.IsAlive`(消えているかもしれない相手へ操作する前に確かめる口。`IsValid` は空でないかだけ)、
`MaterialInstanceDynamic.HasParameter`(持たないかもしれない引数を試す口)、`AddComponent<T>` は付けられなければ例外で非 null を返す。
interop v47(`CameraViewExists`、`AnimPollEvents` の戻りを総数へ)。

### 7.7 ログ(2026-10-28)

- 口は `ZLog.Info / Warning / Error` の 1 つ。部品の中・普通のクラスのどこからでも同じ形で呼ぶ(部品のメンバーにログの別名を置かない。
  旧 `Component.Log / LogWarning / LogError` は文脈も付けない別名だったので消した)。
- 第 2 引数は**文脈**(省略可): `ZLog.Info("開いた", this)`(部品 = 型名と Entity)/ `ZLog.Warning("…", entity)`(Entity)。
  本文の前に `[型名 Entity]` が付き、ランタイムの構造化ログに `Context` / `Entity` が欄として残る(interop v48 の `log` が
  `contextEntity` / `contextLabel` を受ける。`LogScripting` の `[{Context} {Entity}] {Message}`)。
- 次の段(未実装): エディタのログ窓でそのログを選ぶと、アウトライナーでその Entity を選ぶ。要るもの = 
  (1) `EditorLinkSubsystem` の structured sink が `Entity` の欄をエディタへ送る(今は重大度・カテゴリ・本文だけ)、
  (2) エディタの `LogEntry` に Entity を持たせる、(3) Play 中の World の Entity → 編集中の World の Entity の対応(Play の World は複製なので id が違う。
  複製の時の対応表を引く口が要る)。
- 製品版で消す・絞るのは C++ のログの層(カテゴリと `CompileTimeFilter`・実行時のフィルタ)に合わせる。C# に別の仕組みを作らない。

### 7.6 まだ揃っていないもの(次の段)

| 今 | 揃える向き |
|---|---|
| 生成ラッパーのプロパティへの書き込みが、外れた部品では黙って無視される(`NativeComponents.g.cs` の setter が `SetField` の戻りを捨てる) | 生成器で例外にする(全部品に効くので単独の段で) |
| `Entity` の Transform の読み書き(`GetLocalTransform` / `SetLocalTransform` / `SetParent`)が破棄済みで `false` | `Try*` に改名するか例外にする |
| `ResCurve*.Evaluate` が未ロードで既定値・`MaterialParameterCollection.SetScalar/SetVector` / `DebugDraw.*` が `bool` | 7.3 の 3 種類へ |
| 名前の文字列で引く口(入力のアクション・コンテキスト、エフェクトの Input、`World.Find`)。`Input.SetContextActive` は文字列版と資産参照版の 2 つ | 生成した型付きの名前か資産参照へ(7.4) |
| `ZTime` / `ZLog` / `ZnRandom` / `ZnTask` の接頭辞の不揃い | #148(CoTask への改名)と一緒に決める |
| `SpringArm.ProbeChannel` の詳細パネルは enum の選択肢にプロジェクトのチャネル(8 以降)が出ない | 詳細パネルの enum 欄にプロジェクト設定のチャネル名を足す |


---

## まとめ(1 行)

> **engine は C++ で「tick 位相 + awaitable 契約 + プリミティブ」を出し、C# は「宣言的 `Component` アダプタ /
> `ZnTask` フロー(edge)/ Pure C# ドメイン(core)」の 3 つを問題の形で使い分けて合成する。
> `ZnTask` を await するかどうかが core⇄edge の境界。毎フレーム処理は `[Update]` の明示 opt-in、
> 逐次ロジックは async(入口は `OnSimulate`)。engine が唯一の所有モデルを強制しないことが、
> Unity の Update/MonoBehaviour 両方の轍を踏まない道。大量シミュは gameplay-C# ではなく engine の
> C++/GPU system(YAGNI まで作らない)。**
