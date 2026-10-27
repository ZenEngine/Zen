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
| 逐次/時間(遅延・シーケンス・カットシーン) | **async / `ZnTask`**(入口は `OnBegin`) | edge(フロー) |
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
   `[Update]` Scheduler 登録 + 統一 GetComponent + `OnBegin` + `[RequireComponent<T>]`。
4. **POCO ドメイン + 合成をロジックの既定に**(ドキュメント/サンプルで誘導)= engine 作業ゼロ、ただの plain C#。
5. ❌ **System(DOD)経路は作らない(YAGNI)**。必要になれば engine 側 C++/GPU(§1 参照)。gameplay-C# には足さない。

---

## 6. 宣言的コンポーネントモデル(2026-07 改訂)

**方針改訂**: 従来は「基盤は ①② で完成・新規道具なし」としていたが、オーサリング面を Verse 型の
「時間軸をコードの上下として書く」体験へ寄せるため、コンポーネントモデルを宣言的に再設計する。
仮想 `OnUpdate` 中心 → **async ループ(`OnBegin`)を将来の第一級**とし、毎フレーム処理は明示 opt-in に降格する。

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
    public override void OnRemovedFromWorld() { }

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
- ライフサイクル: `OnAddedToWorld` / `OnEnable` / `OnDisable` / `OnRemovedFromWorld`(低頻度=virtual)。
- **重なりのイベント**(OverlapEvents.md §9): `OnOverlapBegin / OnOverlapEnd(in OverlapEvent)`(virtual。override しない型はコストゼロ)。
  受け手 = `ColliderComponent.NotifyOverlaps` の Collider。届くのは次の固定ステップの最初(スクリプトの `FixedStep` の前)で、受け手の Entity と
  相手の Entity の両方のスクリプトへ。全体の列は `Physics.OverlapEventsThisStep`。

### フェーズ 2〜4(実装済)

2. ✅ **Native proxy 統合** — `Entity.GetComponent<T>` / `AddComponent<T>` / `GetComponents()` が
   Native/Managed 同形(backend は NativeComponentRegistry 登録有無で分岐・公開型に漏れない)。
   作法: **proxy はフィールドに保持**(毎フレーム Get しない)。
   **API の入口の決まり**(#102 / #103): 特定のコンポーネントへの操作はそのコンポーネントのメソッド
   (例 `CharacterControllerComponent.Teleport`。生成ラッパーは partial なので、手書きの partial で操作を足す)。
   ワールド全体・ビューへの問い合わせだけを静的サービスにする(`Physics.CastRay` / `Navigation.FindPath`)。
   `Entity` を引数に取る静的サービスは作らない。操作が効かない(相手が外れた・結線されていない)ときは例外にし、
   黙って何もしない経路を作らない(失敗が普通にある問い合わせだけを `Try*` / `bool` で返す)。
3. ✅ **`OnBegin(CancellationToken)`**(2026-08-03。2026-10-26 に `OnSimulate(ComponentLifetime)` から改名し、引数を
   .NET 標準のトークンへ)— play スコープの async ライフサイクル(Verse の `OnBegin<suspends>` / Unity のコルーチンの `Start` に相当)。
   play 開始/play 中 attach で OnEnable の後に起動。引数はその Component の ComponentScope(`ZnTask.md` §2)の `Token` で、
   play 停止=CancelAll・detach=Cancel で取り消される(待機中の await に OperationCanceledException が入る=破棄後 await を
   構造的に封じる)。本体の ZnTask は起動時のスコープに属するので、トークンを渡し忘れても止まる。ループは
   `while (!cancellationToken.IsCancellationRequested)`(await の無い区間で自分を消した後も抜けられる)。独自のトークン型は作らない
   (`ZnTask.md` §2.1)。override しない型は起動コストゼロ(型ごとキャッシュ判定。descriptor へ焼く移行は ScriptHost.HasBegin
   が単一の差し替え点)。同期の初期化は OnEnable、確実な後始末は OnDisable(async の末尾が実行される保証は無い。置換ではなく併存)。
4. ✅ **`[RequireComponent<T>]`** — descriptor.RequiredComponents + attach 時の自動解決
   (OnAddedToWorld の前。C++ ZNCLASS(RequireComponent) と同じ意味論)。

---

## まとめ(1 行)

> **engine は C++ で「tick 位相 + awaitable 契約 + プリミティブ」を出し、C# は「宣言的 `Component` アダプタ /
> `ZnTask` フロー(edge)/ Pure C# ドメイン(core)」の 3 つを問題の形で使い分けて合成する。
> `ZnTask` を await するかどうかが core⇄edge の境界。毎フレーム処理は `[Update]` の明示 opt-in、
> 逐次ロジックは async(入口は `OnBegin`)。engine が唯一の所有モデルを強制しないことが、
> Unity の Update/MonoBehaviour 両方の轍を踏まない道。大量シミュは gameplay-C# ではなく engine の
> C++/GPU system(YAGNI まで作らない)。**
