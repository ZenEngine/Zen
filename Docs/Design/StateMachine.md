# ステートマシン(Zen.StateMachine)

作成: 2026-09-28。状態: **v1 実装済み(2026-09-29。実行器・定義の検証・アナライザ・[SimState]・Trace・E2E。Operations とエディタ表示は未。§16)**。関連: `GameplayScriptingModel.md`(ロジック 3 分類・`ZnTask` の契約)・
`GameVerificationLoop.md`(`[SimState]`・同期点ハッシュ・更新順)・`PlayPause.md`(Pause の実効)・`AnimationModel.md`
(アニメの状態機械は非目標)・`CutsceneModel.md`(時間軸の再生)・`Random.md`(値型 + 派生キーの作法)。

ゲームプレイの「今、何の状態か」を C# で書くための、エンジン同梱の状態機械。対象はキャラクターの行動状態・
インタラクション・攻撃・AI の行動単位など、**外部イベントで途中から別の遷移を取る**もの。

> **実行モデル(本書の芯)**: 各処理点で、機械は保留中の仕事の**有界なスナップショット**を決定的な順で消費して
> **安定した構成**に達し、`Update` を**高々 1 回**実行し、もう一度**安定した構成**に達する。(§5)

---

## 1. 方針

- **C# が正典(canonical)。** C++ 版を作って binding しない。状態機械はゲーム固有の組み立て(`GameplayScriptingModel.md` の
  「再利用物=C++ / ゲーム固有の合成=C#」)であり、条件・Enter・イベントのたびに managed/native を往復する構造に利点が無い。
  C++ 側に状態機械が要るときは、同じ Trace/ID 規約に従う別の実行器として考える(本書の範囲外)。
- **役割を混ぜない。**

  | 層 | 問い |
  |---|---|
  | ステートマシン | 今、何の状態か |
  | `ZnTask` | その状態の中で、何を順番にするか |
  | Animator | どうポーズを作るか |
  | Sequence Player | 時間軸上の演出をどう再生するか |

- **定義は共有・不変、状態オブジェクトは状態を持たない、個体データはすべてインスタンス側。**
  1 つの定義を 1000 個体で共有できることを前提にする(§3)。
- **完了はイベント。** 特別な戻り値や親への自動伝播にしない(§5.2)。
- **遷移は選んだら即確定する。** 保留中の遷移・退出の交渉(「まだ抜けられない」)を持たない。待ちが要るなら待つ状態(タスク)で表す(§5.9)。
- **異常は回復しない。** 例外・予算超過・容量超過は機械全体を Faulted にする。ゲームコードのバグを状態機械が取り繕わない(§5.11)。
- **v1 の構造は Atomic とネストした状態機械だけ。** Sequence 合成・並列領域は作らない(§11)。
- **観測できることが価値の半分。** 遷移・イベント・完了・拒否・異常を Trace に出す(§9)。

### 1.1 State と ZnTask の使い分け(判断基準)

> **外部イベントによって途中から異なる遷移を取る必要があるものは State。単に順番に進む処理は ZnTask。**

- `Approach → Align → Open → PassThrough` しか無いなら、`DoorInteraction` という 1 状態の中の `ZnTask`。
- `Attack` が「被弾 → Hit / 回避入力 → Dodge / 死亡 → Dead / 終了 → Locomotion」を持つなら State。
- 途中段階を**ゲームプレイ上の状態として観測・遷移対象にしたい**場合に限り、その段階を State に昇格する。

### 1.2 ネストは残す

`Locomotion { Grounded { Idle, Move }, Airborne { Jump, Fall } }` は「順番」ではなく状態空間の階層化であり、
`ZnTask` では代わりにならない。v1 に含める。

### 1.3 モジュール(別アセンブリ)

状態機械は **ZenManaged に入れず、独立した csproj(アセンブリ)にする**。使うゲームだけが参照する(Unity のパッケージと同じ単位)。

```
Engine/Sources/Managed/
├ ZenManaged/                                  既存。状態機械を知らない
├ ZenManaged.SourceGen/                        既存
├ Zen.StateMachine/
│   └ Zen.StateMachine.csproj            実行器・API(→ ZenManaged を参照)
├ Zen.StateMachine.SourceGen/
│   └ Zen.StateMachine.SourceGen.csproj  アナライザ(ZENSM001。§3.3)
└ Zen.StateMachine.Tests/
    └ Zen.StateMachine.Tests.csproj      実行器の単体テスト(§14)
```

- **名前**: アセンブリ・名前空間とも `Zen.StateMachine`(エンジンの管理モジュールは今後 `Zen.<機能>` で揃える。ZenManaged 本体の名前は変えない)。
  出力は ZenManaged と同じ `Engine/binaries/managed/`(SourceGen は `analyzers/`)。
- **型名に `Zn` 接頭辞を付けない。** 名前空間 `Zen.StateMachine` で区別できるので、型は `StateMachineDefinition<T>`・`State<T>`・
  `StateContext<T>`・`StateMachineInstance`・`StateId` のように素直な名前にする(`ZnStateMachine` のような名前は作らない)。
  既存の `ZnTask` はそのまま参照する。
- **依存の向き**: `Zen.StateMachine → ZenManaged` の一方向。ZenManaged から状態機械の型を参照しない。
  ZenManaged が状態機械のために知る必要があることは、ZenManaged 側の**汎用の受け口**(下表)として足す。
- **`InternalsVisibleTo` で ZenManaged の内部を覗かない。** 要るものは公開 API として足す(別モジュールにする意味が無くなるため)。

  | ZenManaged に足す受け口 | 使い道 | 本書 |
  |---|---|---|
  | `TaskScope`(`ZnTask.md` §2・§4): 子スコープの作成・`Cancel()`(同期で巻き戻す)・`Abort()`(再開しない)・終了の種別の受け取り・世代込みの持ち主 | 段ごとのタスクの寿命 | §4.4・§4.6・§6 |
  | 所有者のエンティティの時計の時刻を **double** で読む口 | `After` の滞在時間 | §5.6.1 |
  | `[SimState]` の値の書き出し口(`ISimStateWritable` のような、自分で正準バイト列と JSON を書く型) | 機械インスタンスをスナップショット/ハッシュへ出す | §8 |
  | シミュレーションの異常を報告する口(`playtest.run` / `game.state` が拾う) | Faulted を検証ループの失敗として見せる | §5.11 |
  | Operations のコマンド登録口(管理コードのモジュールがコマンドを足せる) | `fsm.state` / `fsm.trace` / `fsm.export` | §9・§12 |
  | テスト用に `ZnTaskScheduler.Pump` 相当を公開で駆動する口 | ランタイム無しで単体テストを回す | §14 |

  いずれも状態機械専用にしない(乱数・将来の別モジュールも同じ口を使う)。

- **ロード先 = エンジン常駐(ゲームの collectible ALC に入れない)。** ゲームの `.csproj` は ZenManaged と同じく
  `Private=false` で参照し、`ScriptHost` のゲーム ALC の解決規則(現在「`ZenManaged` はロード済みの本体へ束ねる」)を
  **エンジンの管理モジュール全体**へ広げる。理由:
  - 受け口(スナップショット・Operations)に登録した参照が collectible ALC を掴むと、ホットリロードの unload を妨げる。
  - ゲーム以外(将来のプラグインのアセンブリ)からも同じ型 identity で使える。
  - エンジン同梱のライブラリはユーザーのコードではない(リロード対象にする理由が無い)。
  どのアセンブリをエンジン常駐にするかは、`binaries/managed/` に置かれたエンジンの管理モジュールの一覧(目録)で決める。
  名前の前方一致のような暗黙の規則にしない。
- **プラグイン形式との関係**: `Plugins.md` 段階 4(プラグインごとの C# アセンブリ)ができたら
  `Engine/Plugins/StateMachine/Managed/` へ移す。フォルダの形を合わせておき、移設はパスの変更だけで済むようにする。
  段階 4 を待たずに、ここを段階 4 の最初の例にしてもよい(その場合は目録を `.zplugin` の `modules[]` の `Managed` kind で表す)。

## 2. 用語

| 用語 | 意味 |
|---|---|
| 定義(Definition) | 状態の木・遷移表・デバッグ用メタデータ。不変・個体間で共有 |
| 状態オブジェクト | `State<TOwner>` 派生のインスタンス。定義が 1 つずつ持つ。**フィールドを持たない** |
| インスタンス(Instance) | 個体ごとの実行状態(状態・構成・ローカルデータ・キュー・実行中タスク) |
| 所有者(Owner) | 状態機械を持つ `Component`。コンテキストとして状態へ渡る(§4.3) |
| 構成(configuration) | アクティブ経路 = ルートから現在の葉までの状態の列 |
| 段 | アクティブ経路の 1 要素(深さ) |
| 入場番号(entry serial) | 状態に入るたびに進む個体内の通し番号。古い内部イベントの判定に使う(§5.2) |
| 処理点(process point) | 機械が仕事をする唯一の時点(§5.1) |
| マイクロステップ | 遷移 1 回の確定(Exit 群 → Enter 群)(§5.4) |
| 安定化(Stabilize) | 内部イベントと条件遷移が尽きるまでマイクロステップを繰り返すこと(§5.5) |
| 安定 | 内部キューが空で、成立する条件遷移が無い構成 |
| きっかけ(Trigger) | 遷移を起こした理由(イベント・条件・時間・完了・要求)(§5.10) |

## 3. データの置き場所

```
Definition<TOwner>                 ← 共有・不変(定義のインスタンス 1 つ。初めて使うときに Build を 1 回実行して組み立て・検証する)
├ StateId[]           安定 ID(§3.1)
├ ParentStateId[]
├ InitialChild[]
├ Flags[]             IgnoreCompletion など
├ Transition[]        (source, trigger 種別, eventType?, guard?, after?, target | Ignore)。宣言順を保つ
├ State<TOwner>[]     状態オブジェクト(stateless)
└ DebugMetadata       名前・ソース位置・エディタ表示用

StateMachineInstance               ← 個体ごと(所有者の Component が持つ)
├ Status              Starting / Running / Stopped / Faulted(+ FaultInfo・LastFault)(§6.1)
├ ActivePath          StateId の列(葉まで)
├ PreviousStateId
├ EntrySerial[]       各段の入場番号
├ EnteredAt[]         各段の入場時刻(ゲーム時間。滞在時間 = 現在 - 入場時刻)
├ LocalStorage        各段のローカルデータ(§3.2)
├ InternalQueue       内部イベント(§5.2)
├ ExternalQueue       外部イベント(§5.2)
└ ActiveTasks         各段の実行中 ZnTask(最大 1 本/段)
```

### 3.1 StateId

- **状態の型から決まる安定 ID**。型の正典名(`Namespace.Outer.State`)の FNV-1a 32(`AssetTypeCanonicalNames` と同じ系統)。
  宣言の並べ替え・行の追加で変わらない。改名は ID が変わる(改名の追従は §15)。
- 同じ機械の中での衝突は、定義の組み立てでエラーにする(`StateMachineDefinitionException`)。
- Trace・`[SimState]`・エディタ表示はすべてこの ID で状態を指す。

### 3.2 ローカルデータ

- 状態が個体ごとの値を要るときは、**StateId に紐づく struct** を宣言する(型でなく StateId で引く = 同じ struct を 2 状態で使える)。

  ```csharp
  struct AttackData { public int ComboIndex; public bool HitApplied; }

  // 宣言: b.State<Attack>().WithLocal<AttackData>();

  sealed class Attack : State<PlayerCharacter>
  {
      public override void Enter(StateContext<PlayerCharacter> s)
      {
          ref var d = ref s.Local<AttackData>();
          d.ComboIndex++;
      }
  }
  ```

- **生きているのはアクティブ経路の分だけ。** 入場時に既定値へ初期化し、退出で捨てる。状態をまたいで残したい値は所有者の
  Component のフィールドに置く(それが「状態」ではなく「個体の属性」だから)。
- **保証(仕様)**: ローカルデータの記憶域は個体ごとで、**個体が生きている間は移動も再確保もしない**。
  `ref s.Local<T>()` で得た参照は、その段が退出するまで同じ場所を指す(`ref` はフィールドや `await` を越えて持てないので、
  持ち越しは言語が禁じる)。実装方式(固定スロット・生成した記憶域 struct・slab・配列)は本書で決めない。
- ローカルデータの struct のフィールドは `[SimState]` と同じ値型(number / bool / string / enum / Vector / Quaternion)にする
  (スナップショットとハッシュへフィールド単位で書き出す)。この制約の静的検査は未実装(§16)。
- `s.Local<T>()` が宣言と違う型で呼ばれたら例外(黙って別領域を返さない。例外なので §5.11 で Faulted)。

### 3.3 状態オブジェクトにフィールドを置かない

アナライザ(ZENSM001)が、`State<T>` 派生の**インスタンスフィールドと自動実装プロパティ**をエラーにする(`const` と `static readonly` は可)。
「共有定義 + 個体データ混入」を規約でなくビルドで止める。

## 4. API

### 4.1 宣言

```csharp
[StateMachine]
public sealed partial class PlayerMachine : StateMachineDefinition<PlayerCharacter>
{
    protected override void Build(StateMachineBuilder<PlayerCharacter> b)
    {
        b.Machine<Locomotion>(m =>
        {
            m.Initial<Grounded>();
            m.Machine<Grounded>(g => { g.Initial<Idle>(); g.State<Move>(); });
            m.Machine<Airborne>(a => { a.Initial<Jump>(); a.State<Fall>(); });
        });
        b.State<Attack>();
        b.State<Hit>();
        b.State<Parry>();
        b.State<Dead>().IgnoreCompletion();

        // イベント遷移。同じ状態・同じイベントはガード付きを先に、ガード無しを最後に(§5.8)
        b.From<Attack>().On<Damaged>().When(static o => o.CanParry).To<Parry>();
        b.From<Attack>().On<Damaged>().To<Hit>();

        // 祖先に書いた遷移 = その下のどの状態からでも有効(Any State という特別な概念は持たない)
        b.From<Root>().On<Death>().To<Dead>();
        b.From<Dead>().On<Death>().Ignore();              // Dead では消費して Root まで届かせない

        // 条件遷移(イベントを待たない)と時間遷移
        b.From<Jump>().When(static o => o.VelocityY < 0).To<Fall>();
        b.From<Hit>().After(0.4f).To<Locomotion>();

        // 完了
        b.From<Attack>().OnCompleted().To<Locomotion>();
    }
}
```

- `Root` は機械の暗黙の根(`b` 直下の状態の親)。根は退出も再入もしない。
- `Build` は**定義のインスタンスごとに 1 回**、初めて使われたときに実行し、配列形の定義へ組み立てて検証する(`Validate()` で前倒しできる)。
  定義は `static readonly` で 1 つ持ち、全個体で共有する。毎フレームの経路でリフレクションしない。
- **ガード(`When`)は同期・副作用なし・静的ラムダ**(捕捉すると定義が個体に依存する)。評価結果をキャッシュしない(§5.8)。
  `When(guard, "CanParry")` の第 2 引数は表示名(Mermaid・エディタ)。
- `After(seconds)` は「その状態の滞在時間(ゲーム時間)≥ seconds」を条件とする条件遷移(§5.6)。`When` と併用可(両方成立で遷移)。
- `Ignore()` は遷移先の代わりに「消費する」を置く遷移。祖先への伝播を止める(§5.8)。
- `IgnoreCompletion()` は「この状態のタスクが完了しても、完了を遷移理由として要求しない」宣言(§4.5)。
- **定義の検証(組み立て時。誤りはまとめて `StateMachineDefinitionException`)**:
  - 同じ状態・同じきっかけで、**ガード無しの遷移の後ろに**ある遷移(決して選ばれない)。
  - 直接の子でない `Initial`、未宣言の状態への遷移・遷移元、同じ状態の 2 回宣言、子の無い `Machine<>`、StateId の衝突、
    `After` の秒数が 0 以下、きっかけの無い遷移、根の完了。
  - 完了の受け手が無い(タスクを起動する状態かどうかは静的に分からないので): 実行時に `EventUnhandled` を Trace に出し、
    `IgnoreCompletion()` が無ければ警告ログ(§16)。

### 4.2 状態オブジェクト

```csharp
public abstract class State<TOwner> where TOwner : class
{
    public virtual void Enter(StateContext<TOwner> s) { }
    public virtual void Update(StateContext<TOwner> s, float dt) { }
    public virtual void Exit(StateContext<TOwner> s) { }
    public virtual bool OnEvent(StateContext<TOwner> s, in StateEvent e) => false;   // true = 消費した
}
```

- 遷移は**遷移表で宣言する**のが基本。`Enter` / `Update` / `OnEvent` の中から遷移したいときは `s.Request<TTarget>()`
  (即時ではなく内部イベントとして積む。§5.2)。遷移を直接起こす API は持たない。
- `s.Complete()` はその段の `StateCompleted` を積む(タスクを使わない状態の完了)。
- `StateContext<TOwner>` は**ref struct ではない値型ハンドル**(機械インスタンス + 段 + 入場番号)。async へ持ち越せる。
  `s.Owner` で所有者を返す。入場番号が古くなったハンドル(その段を抜けた後)で `Request` / `Complete` / `Local` を呼ぶと、
  `Request` / `Complete` は無視して Trace に出し、`Local` は例外。
- `s.Trigger` はその遷移のきっかけ(§5.10)。`Enter` / `Exit` の中でだけ有効。
- `s.CancellationToken` はその段の StateScope のトークン(`ZnTask.md` §2.1)。.NET の `Task` 側へ段の寿命を渡すとき、または
  見慣れた形で書きたいときに使う。渡さなくても段のタスクは退出で止まる。

### 4.3 コンテキスト = 所有者(クラス)

コンテキストは `ref TContext` の struct ではなく**所有者のクラス**(通常は機械を持つ Component。`TOwner : class` なので
GameRules など Component 以外も持てる)。

- Zen のゲームプレイは Component 単位(`GameplayScriptingModel.md` §6)なので、状態が触りたいものは所有者から辿れる。
- 同期(`Update`)と非同期(`ZnTask`)で同じアクセス形になる。`ref` は async 境界を越えられないため、2 系統の API を持たずに済む。
- 性能のために struct コンテキスト + `ref` が要ると**計測で分かったら**足す(v1 では持たない)。

### 4.4 状態の中のタスク

```csharp
sealed class DoorInteraction : State<PlayerCharacter>
{
    public override void Enter(StateContext<PlayerCharacter> s) => s.RunTask(InteractAsync);

    static async ZnTask InteractAsync(StateContext<PlayerCharacter> s)
    {
        await s.Owner.ApproachDoor();
        await s.Owner.AlignToDoor();
        await s.Owner.PlayOpenAnimation();
        await s.Owner.PassThrough();
    }
}
```

- `RunTask` は**段ごとに 1 本**。2 本目は例外(並行が要るなら `ZnTask.WhenAll` を 1 本の中で使う)。
- **タスクの所有者 = その段の入場**(段ごとの所有トークン。§4.6)。退出(遷移・停止・破棄)で必ず止める。止め方は §4.6。
- **終わり方は 3 つで、扱いを分ける。**

  | 終わり方 | 扱い |
  |---|---|
  | 完了 | その段の `StateCompleted` を内部キューへ積む |
  | キャンセル(退出による。正常系。§4.6) | 何も積まない。Trace に `TaskCanceled` だけ |
  | 打ち切り(Faulted・ホットリロード。§4.6) | 何も積まない。Trace に `TaskAborted` だけ |
  | 例外(型を問わない) | 機械を Faulted(`Exception`)(§5.11) |

- タスク本体は `static` を推奨(アナライザ警告)。「値は `s` 経由で取る」を形で示す。
- `s.Trigger` はタスクへ持ち越せない(§5.10)。要る値は `Enter` の中でローカルデータへ写す。

### 4.5 完了と `IgnoreCompletion`

- `StateCompleted` は**普通の内部イベント**。遷移表の `OnCompleted()` / `OnCompleted<TChild>()` が受ける(§5.8 の探索に従う)。
  **完了は自動で上へ伝わらない。** 親を完了させたければ、親の遷移表で `OnCompleted<TChild>().Complete()` と明示する。
- `IgnoreCompletion()` の状態は、完了しても受け手が無いことを正常とみなす(`EventUnhandled` を警告にしない。§4.1 の警告からも外す)。
  その状態から抜けられなくなるわけではない(`Dead` → `Respawn` は普通に書ける)。

### 4.6 タスクの止め方(キャンセルと打ち切り)

段のタスクの止め方は 2 種類あり、**意味が違う**。どちらも段ごとの所有トークン(§1.3 の受け口)に対する操作。

| | キャンセル(Cancel) | 打ち切り(Abort) |
|---|---|---|
| 使う場面 | 正常な退出(遷移・Stop) | Faulted・ホットリロード |
| 継続 | await 地点へ `OperationCanceledException` を入れて**再開する** = `finally` / `using` の後始末が走る | **再開しない**。スケジューラから外して捨てる = ユーザーコードは一切走らない |
| 完了の通知 | 出さない(キャンセルは完了ではない) | 出さない |
| 走る時点 | **`Exit` の前に、その場で(同期で)** 巻き戻しを終える | その場で捨てる |

**なぜ区別が要るか(現状の ZnTask の挙動)**: 現在の `CancelOwner` は、該当する継続を**その場で同期的に再開**し、await 地点に
`OperationCanceledException` を注入する(`ZnTask.cs` の `Resume`。`finally` が呼び出しの内側で走る)。これをそのまま Faulted で使うと、
「Faulted に入るときはユーザーコードを呼ばない」(§5.11.1)が破れ、`finally` から `Send` や他の機械への操作が再入し得る。
よって Faulted・ホットリロードでは打ち切りを使う。

**正常なキャンセルを `Exit` の前に同期で終える理由**: 巻き戻しを後回し(次の安全点)にすると、旧状態の `finally` が**新しい状態の
`Enter` の後に**走り、新しい状態が始めたもの(アニメ・エフェクト・フラグ)を後始末で消してしまう。先に巻き戻しを終えれば、
`Exit` の時点で「その段のタスクは活動しておらず、後始末も済んでいる」と保証できる。巻き戻し中の再入は次で封じる:

- 巻き戻しの前に段を**退出中**にする。退出中の段から来た `Request` / `Complete` は古いものとして無視する(入場番号が古いのと同じ扱い。
  Trace に `EventDropped(stale)`)。
- 巻き戻し中の `Send`(自分の機械・他の機械)は外部キューへ積むだけ(遷移は起きない)。**`Send` は状態の寿命に属さない普通のイベント**なので、
  退出の後始末から送ったイベントは、次の状態で処理されることがある(意図した挙動)。状態に固有の因果にしたいときは `Request` / `Complete` を使う
  (これらは退出中なら捨てられる)。
- 確定の途中に `Stop()` / `Restart()` / `Start()` を呼ぶと例外(= §5.11 の `Exception`)。
- 巻き戻しで `OperationCanceledException` 以外の例外が出たら、`Exit` の例外と同じ扱い(残りの退出を続けてから Faulted)。
- キャンセル後に同じトークンで新しく await すると、その場で `OperationCanceledException`。**巻き戻しが終わった時点でタスクが終わって
  いなければ**(キャンセルを握りつぶして待ち続けている)、そのタスクを打ち切り、`Exit` の後に Faulted(`CancellationIgnored`)。

**ZnTask 側の仕様**は `ZnTask.md` に切り出した(スコープの木・待っている継続の追跡・Cancel / Abort・停止順・await してよいもの・
`Race`)。段ごとに StateScope(StateMachineScope の子)を作り、退出で `Cancel()`、Faulted・ホットリロードで `Abort()` を呼ぶ。
段のタスクの中の `finally` / `catch` での await はアナライザがエラーにする(後始末は同期に限る。`ZnTask.md` §5)。

## 5. 実行の意味(Execution Semantics)

### 5.1 処理点

処理点は**所有者 Component の `[Update]` 1 か所**(位相と priority は所有者の宣言に従う)。機械はここ以外で遷移しない。

```
ProcessPoint
│
├─ ① Stabilize()                 前回の処理点以降に確定した内部イベント(タスクの完了など)と条件遷移・時間遷移
│
├─ ② 開始時点の外部イベント数 N を数える(スナップショット)
│   ├─ External #1 → 選択・確定 → Stabilize()
│   ├─ External #2 → 選択・確定 → Stabilize()
│   └─ …… N 個まで(処理中に届いた外部イベントは次の処理点)
│
├─ ③ Update()                    構成のアクティブ経路を外側から内側へ 1 回ずつ
│
└─ ④ Stabilize()                 Update が出した Request / Complete などを同じ処理点で処理
```

- **`Update` は処理点ごとに高々 1 回。** ④ で入った状態の `Update` はこの処理点では呼ばない(次の処理点から)。
  Transition → Enter → もう一度 Update という循環を作らない。
- `Update` の中で積まれた内部イベントは ④ で処理する = `Update` 由来の遷移は**同じフレーム**に確定する。
- `Status = Starting` の機械は、処理点の ① の前に初期構成へ入り(根から `Initial` を辿って Enter)、`Running` になる(§6.1)。
  `Starting` の間に届いた外部イベントは、初期構成への入場と ① の Stabilize の**後**に、② のスナップショットとして読む。
- 何もすることがない個体は処理点を丸ごと飛ばしてよい(§5.12)。

### 5.2 内部キューと外部キュー

| キュー | 積むもの | 入場番号 |
|---|---|---|
| 内部 | `Request<T>`・`StateCompleted`(タスクの完了 / `s.Complete()` / 遷移表の `.Complete()`) | 持つ(発生元の段と番号) |
| 外部 | `machine.Send(evt)` で届くゲームのイベント(入力・被弾・他の機械から) | 持たない |

- 内部キューは**外部キューより常に先**に空にする(因果が確定しているものを先に扱う)。
- **古い内部イベントを捨てる**: 取り出したとき、発生元の段の現在の入場番号と違えば捨て、Trace に `EventDropped(stale)` を出す。
  例: `Attack#7` の完了が積まれた → 先に処理された内部イベントで `Hit` へ → `Attack#8` に再入 → `Attack#7` の完了は捨てる。
- 外部イベントは捨てない。キュー容量を超えたら Faulted(`QueueOverflow`)(§5.11)。
- ゲームのイベントは任意の型(`struct` 推奨)。`StateEvent` は型 ID と値を包む(アロケーションしない形は実装時に決める)。

### 5.3 macrostep

**外部イベント 1 個(または ① / ④ の開始)から、安定に達するまで**が 1 つの macrostep。外部イベントは macrostep の途中で取らない。

### 5.4 マイクロステップ

遷移 1 回の確定 = 選択された遷移について Exit 群 → Enter 群を実行すること(§5.9)。`Ignore` / `OnEvent` による消費は構成を変えないので
マイクロステップに数えない。

### 5.5 安定化(Stabilize)

```
loop:
    内部イベントがある   → 1 個取り出し、選択(§5.8)→ 遷移なら確定 → loop
    条件遷移が成立する   → 選択(§5.6)→ 確定 → loop
    どちらも無い         → 安定。終わる
```

- 内部イベントを条件遷移より先に扱う(`Enter` が `Request<Dead>()` を出したら、`When(Health < 50)` より先に Dead へ行く)。
- 1 回の Stabilize のマイクロステップ数の上限 = `MaxMicrostepsPerStabilize`(既定 16)。超えたら Faulted(`MicrostepLimit`)。
  上限は Stabilize ごとに数える(処理点全体の合計にしない = 外部イベントが多いフレームで正当な連鎖を落とさない)。

### 5.6 条件遷移と時間遷移

- `When(guard)` だけを持つ遷移(イベント無し)と `After(t)`(`滞在時間 ≥ t`)は、Stabilize のたびに評価する。
- 探索は §5.8 と同じ(葉から根へ、同じ状態の中は宣言順)。成立した最初の 1 本を確定し、Stabilize の loop へ戻る。
- `After` は独立したタイマーを持たない。滞在時間は入場時刻と所有者の時計から求める(§5.6.1)。Trace のきっかけは `Timer`。
- 処理点の外(フレームの途中)で条件が一瞬成立しても、処理点で成立していなければ遷移しない(ポーリングである)。

#### 5.6.1 滞在時間の数え方(`After` の時計)

- **時計 = 所有者のエンティティの時計**(`GameTime.md` §3。所有者の `[Update]` の `TickContext.DeltaSeconds` と同じ時計)。
  時間グループ(`GameTime.md` 段階 2)ができるまではワールド時間。実時間では数えない。
- **記録するのは入場時刻、数えるのは差。** 段に入ったとき、その処理点で所有者の時計が返す `time`(フレームの間は一定)を
  `EnteredAt` に記録する。滞在時間 = 評価する処理点の `time` − `EnteredAt`。
  - 時計の `time` は delta の積算なので、「処理点ごとに dt を足す」のと同じ値になる。加算を機械が持たないので、処理点を飛ばした個体(§5.12)でも滞在時間は正しい。
  - 同じ処理点の中では時刻が進まない。**入った処理点での滞在時間は 0**(①〜④のどこで入っても同じ)。最初に進むのは次の処理点。
  - Pause・凍結・スロー(倍率)は時計が反映する(止まれば進まない、遅ければ遅く進む)。機械は何もしない。
- **時計の型と単調性(前提として要求する)**:
  - 機械が読む時刻は **double の秒**(または整数 tick と固定 dt)。**float は使わない。** 現状の C# の `ZTime.TotalSeconds` は float で、
    長時間の起動で分解能が落ちる(4.5 時間でおよそ 2 ms 刻み)。エンジンの時計は double を持っている(`GameTime.md` §4.3)ので、
    所有者の時計の時刻を double で読む口を ZenManaged に足す(§1.3)。
  - **同じ個体が生きている間、時刻は後退しない**(delta ≥ 0。`GameTime.md` §1)。後退を検出したら Faulted(`InvalidRuntimeState`)。
    `game.reset` のように時計を戻す操作は、機械も作り直される(同じ個体のまま時刻が戻ることはない)前提。
  - 所有者の所属する時計が滞在中に変わる場合(時間グループの付け替え。`GameTime.md` 段階 2)は、変わった時点で
    `EnteredAt` を新しい時計に付け替え、それまでの滞在時間を保つ(`EnteredAt_new = Now_new − 滞在時間`)。付け替えの通知は段階 2 の実装で足す。
- **成立条件** = `滞在時間 ≥ t − 1e-6`(秒)。1e-6 は double の積算誤差だけのための局所的な許容差(例: 1/60 × 24 が 0.4 をわずかに下回る)。
  成立は「条件を満たした最初の処理点」で、超過分は持ち越さない(繰り返しのタイマーではない)。
- **`t > 0` のみ。** `After(0)` 以下は SourceGen のエラー(即時に遷移したいなら `When` か `Request`)。
- 数える段 = `After` を宣言した状態(遷移元 S)。祖先に宣言した `After` は祖先の滞在時間で数える(子の間の遷移ではリセットされない)。
- 再入(自己遷移を含む)で `EnteredAt` が更新され、ゼロから数え直す。

### 5.7 Update

- ③ で構成のアクティブ経路を**外側から内側へ** 1 回ずつ呼ぶ。`dt` は所有者の位相の dt。
- `Update` の中の `Request` は積まれるだけで、残りの段の `Update` はそのまま呼ぶ(途中で構成を変えない)。

### 5.8 遷移の選択と階層

イベント(内部・外部)1 個について:

```
段 = 構成の葉
loop:
    段の遷移表を宣言順に見る:
        きっかけが一致し、ガードが成立する最初の 1 本
            → 遷移なら確定(§5.9)。結果 = Transition
            → Ignore なら消費。結果 = Consumed
    段の OnEvent が true → 結果 = Consumed
    段 = 親。根を越えたら 結果 = Unhandled(Trace に EventUnhandled)
```

- **最も深い状態が優先**。同じ状態の中は**宣言順の最初の一致**(first match)。その状態のガードが全部不成立なら親へ。
- 祖先に書いた遷移はその下のどの状態からでも有効(= Any State)。祖先の遷移を子で止めたいときは子に `Ignore()`。
- **ガードは選択のその場で評価する。** 評価結果を保存して後で使うことはしない(保留中の遷移が存在しないので、古いガードで確定することは起きない)。
- `Request<T>` は選択を通らず、発生元の段から `T` への遷移として確定する(ガードで止められない。入場番号の検査だけ受ける)。
- `StateCompleted` は発生元の段から探索を始める(葉からではない)。

### 5.9 遷移の確定

遷移元 S(遷移を宣言した状態。`Request` は発生元の段)と遷移先 T について、**境界 D** を決め、D より下のアクティブな段をすべて退出し、
D から T へ降りて入る。

| 関係 | 境界 D | 結果 |
|---|---|---|
| T = S(自己遷移) | S の親 | S を退出して入り直す(入場番号が進む) |
| T が S の真の子孫 | S | S は留まる。S より下を退出し、T まで入る |
| T が S の真の祖先 | T の親 | T を退出して入り直す |
| それ以外 | S と T の最も近い共通祖先 | 共通祖先は留まる |

- 根は退出も再入もしない(根が D になる場合は根の下すべてを入れ替える)。
- **退出**: 葉から D の直下まで、1 段ずつ「段を退出中にする → タスクのキャンセル(同期で巻き戻し終える。§4.6)→ `Exit` → ローカルデータ破棄」。
  子の段の `Exit` が終わってから親の段のタスクをキャンセルする(親のタスクは子の退出中も動いていてよい)。
- **入場**: D の直下から T へ、各段で「入場番号を進める → 入場時刻を記録 → ローカルデータ初期化 → `Enter`」。
  T が子を持つなら `Initial` を辿って葉まで入る。
- `Enter` / `Exit` の中の `Request` / `Complete` は内部キューへ積むだけ(確定の途中で別の遷移を始めない)。
- **保留中の遷移も退出の交渉も無い。** 「アニメが終わるまで抜けられない」は、待つ状態(タスクで待つ・`AttackStartup` → `AttackCancelable`
  のように状態を分ける)で表す。

### 5.10 きっかけ(Trigger)の寿命

`s.Trigger` は遷移のきっかけを表す。

| `Kind` | 起こしたもの | 中身 |
|---|---|---|
| `Event` | 外部イベント | `s.Trigger.TryGet<T>(out T value)` で値のコピーを取れる |
| `Eventless` | `When` だけの遷移 | 無し |
| `Timer` | `After` | 無し |
| `Completion` | `StateCompleted` | 完了した状態の StateId |
| `Request` | `Request<T>` | 要求した状態の StateId |

- **有効なのはそのマイクロステップの `Exit` / `Enter` の間だけ。** 同じ macrostep の次の遷移からは見えない。
  それ以外で読むと例外(= Faulted)。ローカルデータやタスクへ持ち越すときは値をコピーする。
- 同じ `Kind` を Trace の `TransitionTaken` にも記録する。

### 5.11 予算と異常(Faulted)

| `FaultReason` | 起きる場所 |
|---|---|
| `Exception` | `Enter` / `Exit` / `Update` / `OnEvent` / ガード / タスクの例外 |
| `MicrostepLimit` | 1 回の Stabilize で `MaxMicrostepsPerStabilize` を超えた |
| `QueueOverflow` | 内部・外部キューが容量(既定 各 64)を超えた |
| `CancellationIgnored` | 退出のキャンセルで、タスクがキャンセルを握りつぶして終わらなかった(§4.6) |
| `InvalidRuntimeState` | 実行器自身の不整合・時計の後退(本来起きない) |

- **Faulted は遷移ではなく、機械全体の異常状態。** 回復を試みない:
  - `Exit` の例外 → 記録し、残りの `Exit` は続けてから Faulted(半分だけ退出した構成を残さない)。
  - `Enter` の例外 → 残りの `Enter` を中止して Faulted(タスクは Faulted に入るときに打ち切る)。
  - それ以外 → その場で Faulted。
- Faulted の機械: 処理点で何もしない・`Send` は `false`(Trace に `EventRejected(faulted)`)・全タスクは打ち切り済み・`Exit` は呼ばない。
- `FaultInfo` = 理由・段・例外・**直前の遷移の列**(Trace のリングから)。ZenManaged の異常報告口へ出し、
  `playtest.run` は失敗として、`game.state` は機械の状態として見せる。

  ```
  Player.StateMachine Faulted
  Reason: MicrostepLimit
  Last transitions: A → B, B → C, C → A, A → B, …
  ```

- 開発ビルドでは Faulted の時点で assert(デバッガが付いていれば止まる)。出荷ビルドはエラーログと Trace のみ。
- 明示の `Restart()` で初期構成からやり直せる(§5.11.1)。自動では呼ばない。
- キューの配送方針(最新だけ残す・重複を畳む・捨ててよい)は v1 に無い。必要になったらイベント型ごとの宣言として足す(§15)。

#### 5.11.1 Faulted に入るときの後始末と `Restart()`

**Faulted に入るとき**(この順で、ユーザーコードは呼ばない):

| 項目 | 扱い |
|---|---|
| タスク | 全段のタスクを**打ち切る**(§4.6。継続を再開しない = `finally` も走らない。何も積まない) |
| `Exit` | 呼ばない。例外の起きた `Exit` の後の残りの `Exit` だけは、Faulted に入る**前に**呼び終えている(§5.11) |
| 構成 | 異常が起きた時点のまま残す(診断用)。`Enter` の例外なら、例外を出した段まで含む。`Exit` の例外なら、退出を続けた後の構成 |
| ローカルデータ・キュー | 残す(診断用。`game.state` で見える)。処理はしない |
| 状態 | `Status = Faulted`、`FaultInfo`(理由・段・例外・直前の遷移の列)を記録し、異常報告口へ出す |
| 所有者への通知 | コールバックは持たない(異常の最中にユーザーコードへ戻らない)。`machine.Status` / `machine.Fault` を読む |

**`Restart()`**(所有者など機械の外のコードから呼ぶ。Faulted か Stopped のときだけ有効。Running で呼ぶと例外):

1. `Exit` は呼ばない(異常時の構成で `Exit` が前提を満たしている保証が無い)。`Enter` で起きた副作用(アニメの開始・物の生成など)は
   取り消されない。取り消しが要るものは所有者の側で扱う。
2. 両方のキューを空にする(Trace に件数を `EventDropped(restart)` で出す)。
3. ローカルデータをすべて捨てる。
4. **入場番号はリセットせず、そのまま進め続ける。** 異常前の `StateContext`(どこかに残ったハンドル)が、再開後の状態を指せないようにするため。
5. `FaultInfo` は `LastFault` に移して残す(診断用)。**異常報告口に出した失敗は取り消さない** = `playtest.run` は、途中で `Restart()` しても失敗のまま。
6. `Status = Starting` にし、**次の処理点**の最初に初期構成へ入る(§5.1・§6.1。その場では `Enter` しない)。

Stop の `Exit` の途中で例外が起きた場合も同じ規則にする: 残りの `Exit` を呼び終えてから、Stopped ではなく Faulted にする。

### 5.12 何もしない個体を飛ばす

次を**すべて**満たすとき、その処理点を丸ごと飛ばしてよい:

- 内部キューも外部キューも空
- 構成のどの段も `Update` を上書きしていない(SourceGen が判定)
- 構成のどの段(と祖先)にも `When` / `After` の遷移が無い

`When` を持つ状態は所有者の値がいつ変わるか分からないので眠らせない(将来、値の変化を通知する仕組みを作れば別)。
タスクの完了は内部イベントとして積まれるので、実行中のタスクは眠りを妨げない。

## 6. ライフサイクル

5 つを**混ぜない**。

**不変条件: 機械の処理点が来ない間、機械のタスクも進まない。** 「状態機械は止まっているのに、状態のタスクだけが所有者を動かし続ける」
状態を仕様として許さない。止め方は「両方を一時停止する」か「Stop で終わらせる」の 2 つだけ。

| 状態・操作 | 処理点 | `Send` | `Exit` | タスク |
|---|---|---|---|---|
| **Pause**(`PlayPause.md` の実効 Pause) | 来ない | 受け付けて保留 | 呼ばない | 進まない(Pause は ZnTask の継続も止める) |
| **凍結**(`GameTime.md` §2.1。所有者の時計の実効倍率が 0) | 来ない(`[Update]` が止まる) | 受け付けて保留 | 呼ばない | 進まない(持ち主のエンティティの時計が凍結中の継続は再開しない) |
| **Stop**(`machine.Stop()`・所有者の `OnEndSimulation`・Entity の破棄) | 以後来ない | `false`(Trace に `EventRejected(stopped)`) | **葉から根の直下まで必ず呼ぶ**(§5.9 の退出と同じ手順) | 1 段ずつ、その段の `Exit` の直前にキャンセル(§4.6) |
| **Faulted**(§5.11) | 何もしない | `false` | 呼ばない | すべて打ち切り(§4.6) |
| **HotReload**(§10) | 作り直し | — | 呼ばない(旧 ALC のコードで副作用を起こさない) | すべて打ち切り(旧 ALC の `finally` も走らせない) |

- **「Disabled(生きたまま無効)」という状態は持たない。** Zen の `Component` には個別の有効/無効の切り替えが無く、`OnEndSimulation` は
  プレイ停止と取り外しの直前にだけ来る(`Component.cs`)。よって `OnEndSimulation` は Stop として扱う。
  生きたまま一時的に止めたいときは凍結(時間グループの倍率 0)を使う。凍結は処理点とタスクを**同じ時計で**止めるので、不変条件を満たす。
  将来 `Component` に有効/無効の切り替えを足すなら、「凍結と同じく処理点とタスクを両方止める」か「Stop」のどちらかに合わせる
  (タスクだけ進む第三の形を作らない)。
- 不変条件を保つため、**段のタスクの持ち主は所有者のエンティティに解決できなければならない**(ZnTask の凍結は継続の持ち主から
  エンティティ → 時計を引く。`GameTime.md` §9)。§1.3 の所有トークンはこの解決を満たす形にする。
- 凍結・Pause が解けたら構成をそのまま再開する(`Enter` し直さない)。保留した外部イベントは、解けた後の最初の処理点の
  スナップショットに入る(容量を超えたら §5.11 の `QueueOverflow`)。
- Stop の後に `Start()` すると初期構成から入る(`Starting` を経る)。

### 6.1 Status

| Status | 意味 | `Send` | 処理点 |
|---|---|---|---|
| `Starting` | 作られた直後・`Start()` / `Restart()` の直後。まだ初期構成に入っていない | **受け付けて外部キューへ積む** | 最初に初期構成へ入り `Running` へ。積まれたイベントは入場と ① の後に ② で読む(§5.1) |
| `Running` | 通常 | 受け付ける | §5.1 |
| `Stopped` | Stop 済み。構成は空 | `false` | 何もしない |
| `Faulted` | 異常(§5.11)。構成・ローカルデータ・キューは異常時のまま | `false` | 何もしない |

- Pause・凍結は Status にしない(機械の状態ではなく、処理点が来ないという外側の事情。`Running` のまま)。
- 遷移: `Starting → Running`(初期入場の成功)・`Starting → Faulted`(初期入場の `Enter` の例外)・`Running → Stopped | Faulted`・
  `Stopped → Starting`(`Start()` / `Restart()`)・`Faulted → Starting`(`Restart()`)。`Stop()` は `Starting` でも呼べ、`Exit` 無しで `Stopped` になる。

## 7. 複数の独立した状態機械(並列領域の代わり)

`Character { Locomotion, Combat, Status }` のような直交する状態は、**同じ Entity に別々の機械(別々の Component か、1 Component に
複数インスタンス)を持たせる**ことで表す。

- 機械どうしの更新順 = 所有者の `[Update]` の priority と登録順(`GameVerificationLoop.md` §6.1 と同じ規則)。
  1 Component に複数持つときは宣言順。
- 機械どうしの連絡は外部イベント(`machine.Send(evt)`)。**受け手のキューに積むだけ**で、相手の処理点のスナップショットより後なら
  次の処理点で扱われる。この遅れは仕様。
- `Status` が `Dead` になったら `Combat` を止める、のような強い連動が頻出するなら、並列領域を検討する実例として記録する(§11)。

## 8. 検証ループとの関係(`[SimState]`)

スナップショットとハッシュに入れるのは**再構築できる意味状態だけ**。

| 入れる | 入れない |
|---|---|
| `Status`・`FaultReason` | `ZnTask` の実行状態(継続・await の位置) |
| `ActivePath`(StateId の列)・`PreviousStateId` | CancellationToken / delegate / タスクオブジェクト |
| 各段の入場番号・入場時刻 | Trace |
| 各段のローカルデータ(`[StateLocal]`) | デバッグメタデータ・`Trigger` |
| 内部・外部キューの中身(種別・型 ID・値・入場番号) | |

- 機械を持つ Component のフィールドに `[SimState] StateMachineInstance` を付けると上の表の内容を展開する。
  スナップショット(`GameStateSnapshot`)は状態機械を知らないので、`StateMachineInstance` が ZenManaged の汎用の
  書き出し口を実装して自分で書く(§1.3)。
- **タスクの進行位置はハッシュに入らない。** そのため次を作法にする:
  **ゲームプレイ上観測される事実(ダメージを与えたか・何段目か・何を消費したか)は必ずローカルデータか所有者の `[SimState]` に書く。
  タスクは「やり方」だけを持つ。** これを破ると、同じハッシュで違う未来になる(再現性の判定が効かない)。
- 状態の書き戻し(スナップショットからの復元・セーブのロード)は将来の範囲。入れるときは「構成とローカルデータを戻し、
  各段のタスクは `Resume`(§10)で作り直す」を規則にする(`Enter` は再実行しない)。

## 9. Trace

- 出すもの:
  - 構成: `MachineStarted` / `MachineStopped` / `MachineFaulted(reason)` / `MachineRestarted` / `StateEnter` / `StateExit`
  - イベント: `EventQueued` / `EventDropped(stale|restart)` / `EventRejected(faulted|stopped)` / `EventConsumed` / `EventUnhandled`
  - 遷移: `TransitionTaken(kind)`(`kind` = §5.10 の `Kind`)
  - タスク: `TaskStarted` / `TaskCompleted` / `TaskCanceled` / `TaskAborted` / `TaskFaulted`
- 時間軸は **simulation tick**(`GameVerificationLoop.md` §3)。各行は (tick, 処理点内の段階 ①〜④, Entity, 機械の型, StateId,
  入場番号, きっかけ / イベント型 ID) を持つ。名前はデバッグメタデータから表示時に引く(記録に文字列を入れない)。

  ```
  Tick 18291 ①  TaskCompleted     Attack#7
  Tick 18291 ①  TransitionTaken   Attack → Locomotion  (Completion)
  Tick 18291 ②  EventConsumed     Death @ Dead         (Ignore)
  ```

- **格納と転送は共通基盤**(C++ 側。アニメ・物理も同じ時間軸に書けるように)。v1 では C# 側のリングバッファ + Operations
  (`fsm.trace <entity>`。本モジュールが ZenManaged のコマンド登録口に足す)で取り出し、共通基盤ができたらそちらへ書き先を替える。
  書き先の差し替えで C# の API は変えない。
- 既定は**エディタ/開発ビルドで有効、1 機械あたりの直近 N 件**(既定 256)。出荷ビルドでは呼び出しごと消える(`[Conditional]`)。
  ただし `FaultInfo` の「直前の遷移の列」は出荷ビルドでも小さなリング(既定 16)で持つ。

## 10. ホットリロード

現状の `ScriptHost` のホットリロードは**スクリプトを記録(fields blob)から作り直す**(実行時の状態は捨てる)。v1 はこれに従う。

- **v1**: 機械を持つ Component は他のスクリプトと同じく作り直される。機械は初期構成から `Enter` する。
  旧インスタンスは §6 の HotReload(`Exit` を呼ばない・タスクは打ち切り)。
- **v2(引き継ぎ・必要になったら)**: `[SimState]` の範囲(§8 の表)を旧インスタンスから写し、新定義で StateId が解決できれば
  構成とローカルデータを戻す。**`Enter` は再実行しない**(弾薬の消費・アニメ開始などの副作用が二重になる)。
  各段のタスクは、状態が `Resume(StateContext)` を持てばそれで作り直し、持たなければタスク無しで残す(`StateCompleted` は来ない
  ので遷移表の他のイベントで抜ける)。StateId が消えた/ローカルデータの形が変わった段があれば、その機械だけ初期構成へ戻して警告する。

## 11. 非目標(明示)

| 持たないもの | 代わり |
|---|---|
| Sequence 合成状態 | 状態の中の `ZnTask`(§4.4) |
| 並列領域(Parallel) | 複数の独立した機械(§7)。強い連動の実例が溜まったら再検討 |
| Any State という特別な状態 | 祖先に書いた遷移(§5.8) |
| 保留中の遷移・退出の交渉(抜けられるまで待つ) | 待つ状態(§5.9) |
| 異常からの自動回復 | Faulted + 明示の `Restart()`(§5.11)。回復可能な異常が本当に要るなら `OnFaulted` を将来検討 |
| キュー溢れ時にイベントを捨てる | Faulted(§5.11)。配送方針は将来(§15) |
| 状態スタック(割り込んで元へ戻る) | 遷移先を明示する。浅い履歴は v1.1(§15) |
| レプリケーション | サーバーで動かし、状態はゲーム側の同期で送る |
| 効用値・ランダムでの状態選択 | AI 側(Behavior Tree / Utility AI)の領分 |
| アニメのブレンド・クリップ再生の順序 | Animator(`AnimationModel.md`)。状態は「意味が完了した」ことだけを知る |
| タイムライン | Sequence Player(`CutsceneModel.md`)。状態は `Enter` で再生を始め、終了イベントで遷移するだけ |
| Quest / Mission 実行器・Behavior Tree・Ability フレームワーク | 必要ならこの機械を使うゲーム側のライブラリ。AI の「行動単位」の中身を状態で書くのは可 |
| 状態機械のアセット(グラフ資産) | コードが正典。エディタは生成メタデータから**表示**する(編集はしない) |
| 完了の自動伝播 | 遷移表の明示(§4.5) |

## 12. エディタ表示と書き出し

- 生成されたデバッグメタデータ(木・遷移表・ソース位置)から、状態の木と遷移を読み取り専用で描く。
  ガード付きの遷移は `Damage [CanParry] → Parry` のように名前を出す(ガードの名前 = 静的メソッド名、ラムダなら宣言位置)。
- PIE 中は選択 Entity の構成・入場番号・滞在時間・ローカルデータ・キュー・Status を詳細パネルで見せる(`[Inspectable]` の経路)。
- Trace は tick 軸の帯で並べる。アニメ・物理の Trace が共通基盤に乗ったら同じ時間軸に重ねる。
- ノードからソース位置へジャンプできる(編集はコードで)。
- **`fsm.export <machine> [--format mermaid]`**: 定義を Mermaid の状態図で書き出す(人のレビューと AI エージェントの読み取り用)。

## 13. 使い方の作法(ゲームコード向け)

- 状態が増えて困ったらまず階層化。それでも遷移が絡むなら、その部分は State でなくタスクか、別の機械(§7)ではないかを疑う。
- ガードは所有者の値を読むだけにする(乱数を引かない・イベントを送らない)。
- 観測される事実はローカルデータか `[SimState]` へ(§8)。
- 待ちは状態で表す(§5.9)。

## 14. 実装順

**前提: `ZnTask.md` §10 の 1〜8 を先に終える**(スコープ・追跡・Cancel / Abort・`Race`・アナライザ)。

0. モジュールの枠(§1.3): 3 つの csproj・出力先・ゲーム csproj からの参照(`Private=false`)・`ScriptHost` のエンジン常駐の解決規則と目録・
   ZenManaged の受け口(所有トークン(§4.6 の Cancel/Abort・再開時の判定・世代込みエンティティ)・double の時刻・テスト用 Pump を先に。**ZnTask の仕様変更は状態機械より先に ZnTask 単体のテストで固める**。書き出し口・異常報告口・コマンド登録口は 3・4 で)。
   テスト = 空のモジュールをゲームから参照してホットリロードを 2 回回し、状態機械のアセンブリが再ロードされず型 identity が保たれること。
1. 実行器(§5 の処理点・2 本のキュー・Stabilize・選択・確定・きっかけ・予算と Faulted・§6 のライフサイクル)。
   テスト(手書きの定義)=
   - 処理点: ①〜④ の順序、処理中に届いた外部イベントが次の処理点へ回ること、④で入った状態の `Update` が呼ばれないこと、
     `Update` 由来の遷移が同じ処理点で確定すること
   - 順序: 内部が外部より先・内部が条件遷移より先・古い内部イベントの破棄
   - 選択: 最も深い状態優先・同じ状態の first match・ガード全不成立で親へ・`Ignore` で停止・`OnEvent` での消費・根を越えて Unhandled
   - 確定: §5.9 の表の 4 ケースの Exit/Enter 順と入場番号
   - 時間: 入った処理点では滞在時間 0・`After` が Pause と凍結で止まり、スローで遅れ、再入でゼロに戻る・1/60 × 24 で 0.4 秒の `After` が 24 tick 目に成立する・祖先の `After` が子の遷移でリセットされない
   - 異常: 各 FaultReason、`Exit` 例外で残りの `Exit` が続くこと、`Enter` 例外で残りが中止されること、Faulted 後の `Send` が `false`
   - タスク: 完了 → `StateCompleted`、退出によるキャンセル → 何も積まない、例外 → Faulted
   - キャンセルと打ち切り: 退出で `finally` が `Exit` より前に走る・巻き戻し中の `Request` が無視される・巻き戻し中の `Send` は積まれるだけ・キャンセルを握りつぶすと `CancellationIgnored`・Faulted とホットリロードで `finally` が走らない・別タスクの完了を await している継続も止まる・世代違いのエンティティを引かない
   - Status: `Starting` 中の `Send` が初期入場と ① の後に読まれる・`Starting` での `Stop()`
   - 時計: double の時刻で長時間(例: 10 時間相当の時刻から)でも `After` が 1 tick もずれない・時刻の後退で `InvalidRuntimeState`
   - ライフサイクル: §6 の表の各行・凍結中にタスクも処理点も進まないこと・`OnEndSimulation` で `Exit` が葉から呼ばれること
   - Restart: 入場番号が戻らない(古い `StateContext` の `Request` が無視される)・キューとローカルデータが空・次の処理点で初期構成に入る・異常報告が取り消されない・Stop の `Exit` 例外で Faulted
2. 定義の組み立てと検証(§4.1)と、アナライザ(状態のインスタンスフィールド禁止 = ZENSM001)。
3. `[SimState]` への展開と異常報告口(スナップショット・ハッシュ・`playtest.run` の失敗)。テスト = 同じ入力テープで同じハッシュ列。
4. Trace のリングバッファ + `fsm.trace` / `fsm.state` / `fsm.export` Operations。
5. サンプル: `ThirdPersonCharacterScript` の行動状態を置き換える(Locomotion / Airborne / Attack / Hit)。
6. エディタ表示(§12)。
7. ホットリロードの引き継ぎ(§10 v2)は必要になってから。

## 15. 未決・将来

- `StateEvent` の保持形(型 ID + 固定長バイトか、型ごとのプールか)。アロケーションしないことだけ先に決めている。
- 改名の追従(`[StateMachine]` に旧名 → 新名の表を持たせるか)。セーブ/スナップショットの互換性が要るようになったら決める。
- 浅い履歴(`Machine<X>(…, rememberLast: true)`)は v1.1。具体的な利用箇所が出てから。覚えた状態は `[SimState]` に入れる。
  ホットリロード・再入の規則との組み合わせテストを同時に足す。
- イベント型ごとの配送方針(`Reliable` / `CoalesceLatest` / `DropDuplicate` / `BestEffort`)。
- 値の変化を通知する仕組みでの `When` の眠り(§5.12)。
- 共通 Trace 基盤の形(C++ 側)。本書は書き先の差し替え点だけを約束する。

## 16. 実装状況(2026-09-29)

**実装済み**(`Engine/Sources/Managed/Zen.StateMachine*`):

- 実行器(`StateMachine<TOwner>`): §5 の処理点 ①〜④・内部 / 外部キュー・安定化とマイクロステップの上限・条件遷移と `After`・
  最も深い状態優先の選択・§5.9 の 4 通りの確定・きっかけの寿命・Faulted と `Restart()`・§6 のライフサイクル(Stop・Starting)・
  何もしない個体を飛ばす判定・段ごとの TaskScope とタスク(完了 / キャンセル / 例外・`CancellationIgnored`)・ローカルデータ・
  Trace(輪。`FormatTrace()`)・`DescribeState()`・Mermaid の書き出し(`ToMermaid()`)。
- 定義(`StateMachineDefinition<TOwner>`): ビルダーと組み立て時の検証(§4.1)。
- アナライザ(`Zen.StateMachine.SourceGen`): ZENSM001(状態のインスタンスフィールド・自動実装プロパティ)。
- `[SimState]`: 機械は ZenManaged の汎用の受け口 `ISimStateValue` を実装し、スナップショットとハッシュへ §8 の内容を書く。
- 異常報告: ZenManaged の `SimulationFaults.Report`(`playtest.run` は実行中の報告を失敗にする)。
- モジュール: 3 つの csproj・エンジン常駐の目録(`ScriptHost.EngineManagedModules`)・Sandbox の参照とサンプル
  (`Samples/Sandbox/Scripts/StateMachineSample.cs`)。
- テスト: `Zen.StateMachine.Tests`(47 本。§14 の項目)・`ScriptingTests` の `ScriptStateMachineTest`(実ホストで Game.dll から
  読み込み・`After` とタスクの完了で進む・ホットリロードの後も動く)。

**設計から変えた点**:

- 定義は SourceGen で生成せず、`Build` を実行時に 1 回だけ実行して組み立てる(検証はそこで行い、初回の使用で落ちる)。
  StateId は型の正典名から実行時に計算する(同じ値)。SourceGen はアナライザだけ。
- ローカルデータは `[StateLocal]` 属性ではなく `WithLocal<T>()` で状態に結び付ける。
- 所有者の型の制約は `Component` ではなく `class`。
- 所有者の `OnEndSimulation` での `Stop()` は所有者が呼ぶ(自動では結び付けない)。呼び忘れても、所有者のスクリプトのスコープが
  止まるので段のタスクは止まる(`Exit` は呼ばれない)。
- 滞在時間の時計は `ZnClock.Game`(ScriptHost が進めるフレームの delta を double で積算する。ネイティブの double の時計を
  読む口は未。`ZTime.TotalSeconds` は float のまま)。
- Trace は出荷ビルドでも消さない(輪なので上限は固定)。`[Conditional]` での削除は未。

**未実装**:

- Operations(`fsm.trace` / `fsm.state` / `fsm.export`)とそのための ZenManaged のコマンド登録口。API(`FormatTrace` /
  `DescribeState` / `ToMermaid`)はある。
- エディタ表示(§11・§12)。
- ローカルデータ・イベントの値型制約の静的検査。`RunTask` の本体を `static` にする警告。
- `ThirdPersonCharacterScript` の置き換え(§14 の 5)。ホットリロードの引き継ぎ(§10 v2)。
- 時間グループの付け替えでの `EnteredAt` の付け替え(`GameTime.md` 段階 2 を待つ)。
