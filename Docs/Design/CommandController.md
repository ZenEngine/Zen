# 意図のデータ化と Controller(Participant が Body を動かす経路)

状態: **設計のみ(2026-10-25)。未実装。チケット = ZenEngine/Zen#146。** 関連: `GameFramework.md` §7(Participant / Possess)、`GameVerificationLoop.md`(記録・再生・決定性)、
`RuntimeInputActions.md`(入力アクション)。サンプルの現状 = `Samples/SpeedSter/Scripts/Runner/*`。

## 0. 動機

SpeedSter では「意図の出どころ」が 3 つ(人の入力・自動操縦・記録の再生)あり、全部が Body(`RunnerScript`)の中に同居している:
`RunnerInput.ReadFrame` が `Config.AutoPilot` で分岐し、`RunRecorder.BeginStep` が再生中は入力を上書きする。自動操縦を既定の構成に焼き込む
事故(2026-10-25)も、出どころが Body の中の bool だったことに由来する。ボット・リモート・決定性の再実行を足すたびに Body の分岐が増える。

## 1. 他エンジンの形(採用理由の記録)

| 形 | どこ | 要点 |
|---|---|---|
| Body が入力を直接読む | Unity(GameObject + `PlayerInput`)、Godot(`Input` / `InputMap`) | 仕組みとしての差し替え無し。AI・再生は利用者が Body に分岐を書く |
| **意図 = tick ごとのデータ、書き手を替える** | Unity DOTS(`ICommandData` + `CommandTarget`)、O3DE Multiplayer gem(入力を作る / 処理するの対)、Bevy エコシステム(`leafwing` の `ActionState` を AI / ネットが直接書く) | ネットと決定性を本気でやった層は全部ここに収束。Controller はデータの書き手で、オブジェクトとして前に出ない |
| 所有する Controller オブジェクト | UE(PlayerController / AIController が Pawn を Possess) | 入力・カメラ・HUD・複製の寄せ集め。Actor モデルの都合が大きい |

Zen は **意図 = データ**を契約にし、Controller はその書き手(Participant の部品)にする。名前は UE から、中身は DOTS / Bevy 型。

## 2. 設計図

```
                 Participant ──所有──▶ Controller<TCommand>(意図の書き手。Human / AutoPilot / Replay / 将来 Remote・Bot)
                      │                  │ Update(フレーム): Human だけ入力を採取して latch(押下は OR)
                      │ Possess          │ FixedStep(tick ごと): Produce(tick) で意図を 1 つ確定
                      │                  ▼
                      │              Possession(操作権。Controller・Body・CommandLog を束ねる)
                      │                  │ FixedStep: Body.Apply(command)。適用した値を CommandLog に積む
                      ▼                  ▼
                     Body(ICommandReceiver<TCommand>) ── Motor ──▶ CharacterController / 剛体

 記録 = CommandLog(実際に Apply した tick → 意図)   再生 = CommandLog を流す ReplayController
 ネット = CommandLog の単位で送る                     ボット = 別の Controller を付けた Participant(人と同じ Possess)
```

意図は **固定ステップごとに Controller が作る**(フレームごとではない)。フレームで起きること(人の入力の採取)は Human Controller の中に閉じる。
1 フレームの固定ステップは 0〜上限(managed 単独は `MaxFixedStepsPerFrame` = 4、物理に結線した World は物理の `maxStepsPerFrame`)回で、
超過ぶんの時間は捨てられる。ステップの番号は `GameSession.StepIndex`(C12)で、実際に走ったステップにだけ振る(捨てられた時間は番号に出ない =
`NotifyStepsDropped` で別に数える)。Produce がステップごとなので、ホールドも再発火も起きない。

## 3. 決定

| # | 決定 | 理由 |
|---|---|---|
| C1 | **意図は Body 種別ごとの値型**(`RunnerCommand { Stick, JumpPressed, JumpHeld, CameraForward }`)。Body は `ICommandReceiver<T>` で受け取る型を宣言し、`Apply(in T, step)` を FixedStep で 1 回受ける。**型付きの Body は `Input` を読まない** | 出どころを Body から消す。型を隠さない(乗り物と歩行で意図が違うのは事実) |
| C2 | **Controller は Participant が 1 つ所有する C# の純オブジェクト**(Entity・コンポーネントにしない)。`Controller<T>.TryProduce(step, …)` は固定ステップの先頭で tick ごとに 1 回。`OnFrame(frame)` は Human だけが使う(採取と latch)。Possess の 3 段 = **`TryPossess(body, pending)`(準備: 資源を取るだけ。今の Body の参照は変えない)→ `OnRelease(旧 body)`(旧操作権の解放)→ `OnAttach(新 body, existing)`(確定: ここで Body・GameRules の参照を置く)**。準備で失敗しても Controller は元の Body を観測し続ける | Participant と同じく World をまたいで生きる。第 2 の参加者モデルを作らない。tick ごとに作るので再生の tick 飛ばしと押下の再発火が構造的に起きない(Codex 1 巡目 #1 / #2)。準備と確定を分けないと、乗り換えで同じ Controller の参照が新 Body → 旧 Body の解放で消える(Codex 3 巡目 #2) |
| C3 | **型付きの経路は選択制(opt-in)**。Body の Receiver を 3 つに区別する: **(a) 無い** / **(b) ある・T が一致** / **(c) ある・T が違う**。Human Controller は (a) なら**今の経路**(入力の native 結線だけ。Body が `Input` を直接読む)、(b) なら型付き、(c) は `PossessResult.ControllerMismatch`。Human 以外(AutoPilot / Replay / Bot)は (b) だけ成功し、(a) (c) は `ControllerMismatch`。どの経路を取ったかは Possess のログに出す | RPG(`HeroScript`)・Sandbox・Solitaire は Receiver を持たず `Input` を直接読む(a)。これらを無変更で通す互換経路を契約に入れる(Codex 1 巡目 #3)。(c) を (a) と同じに扱うと、型付きの Body(`Input` を読まない)が人に対して操作不能のまま成功する(Codex 2 巡目 #1)。型付きへの移行は Body ごとに任意 |
| C4 | **入力の native 結線(`BindInput`)は Human Controller の `TryPossess` だけ**が行い、失敗を `PossessResult.InputFailed` で返す。`Possess` 本体は結線しない | 自動操縦・再生・ボットは結線しない。失敗は値で返す(void にしない。Codex 1 巡目 #4) |
| C5 | **Possess の順序 = 準備 → 確定**: (1) 既存の検査、(2) 型の整合(C3)、(3) 新しい Possession の仮スコープ `pending` を作り `controller.TryPossess(body, pending)`。Controller は**取った資源をその場で `pending.Defer` に登録する**(入力結線なら結線直後に `UnbindInput` を登録)。戻り値が失敗、または例外なら `pending.Dispose()` して返す = 部分的に取った資源も戻り、旧操作権・入力・カメラは不変。(4) 旧操作権の解放(`ReleaseCore`)、(5) カメラ、(6) 確定。今の実装も Bind → Release の順なので、順序は保ったまま「仮スコープ」を足すだけ。カメラ(`Camera.SetTarget`)の失敗は今と同じく Possess の成否に含めない(任意成功。ログだけ) | 失敗経路で旧 Body を壊さない。`LifetimeScope` は登録済みの項目しか解放しないので、「成功後にまとめて登録」では途中の例外で漏れる(Codex 1 巡目 #4・2 巡目) |
| C6 | **`CommandLog<T>` は Possession が所有**し、**実際に Apply した**(`StepIndex`, command)を積む(Push した値ではない)。log は記録を始めた `FirstStep` を持つ。再生 = `ReplayController(log, replayStart)` が **相対番号**で引く: `log.TryGet(log.FirstStep + (step − replayStart))`(記録に無い番号は「意図なし」= Body の `Apply` を呼ばない)。送信も同じ単位。`RunRecorder` の buffer 部分はここへ、位置の比較は GameRules へ | 記録・再生・ネットの単位を 1 つに。記録と再生でフレームの刻みが違っても同じ列になる(Codex 1 巡目 #1)。`StepIndex` は Play 通算なので、同じ Play の中でスタートへ戻して 2 周目を再生する(`DeterminismCheck.RestartRun`)には開始番号の変換が要る(Codex 3 巡目 #1) |
| C7 | **押下(Pressed)は一度だけ届く**: Human Controller がフレームで採取した押下を latch(OR)し、`Produce(tick)` が latch を消費して消す。軸と Held は採取時点の値。`Merge` は要らない(同じ tick に Produce は 1 回) | 「0 回のフレームを跨いでも 1 回届き、続く tick には届かない」を契約にする(Codex 1 巡目 #2) |
| C8 | **どの Controller を付けるかは構成(Experience)と GameRules**: `GameRules.CreateController(participant)` が構成の値(例: `SpeedSterExperience.LocalController = Human \| AutoPilot`)から作る。`EX_SpeedSter` = Human、`EX_SpeedSter_Auto` = AutoPilot。`--experience` が選択の入口(`Zen-Entry --experience` / `zen runtime run --experience` / `zen game reset --experience`) | Gauntlet の `-gauntlet=<Controller>` と同じ向き。既定のデータに自動を焼き込まない |
| C9 | **ホットリロード**: Controller と CommandLog はゲームアセンブリの型なので、リロードで**作り直す**。Possession(Body・入力結線・カメラ)は維持し、`GameRules.CreateController` で Controller を再生成、CommandLog は捨てる(記録中の走りは終わる = ログに出す)。Receiver は Possession にキャッシュせず、Apply のたびに Body から引く。**Possession のスコープに積む解放のクロージャは Controller のインスタンスを捕まえない**: 入力結線の解放は engine 側の `UnbindInput(body)`、Controller への通知は `participant.Controller?.OnRelease(body)` を**解放時に**引く。リロードは `OnRelease` を呼ばずに差し替える(資源は Possession が持ったまま。新 Controller には `OnAttach(body, existing: true)` で「結線済みの Body を引き継いだ」と知らせる) | `GameFramework.md` の「リロードしても操作権は維持」と整合させる。旧アセンブリの型を Participant・スコープのクロージャが掴まない(Codex 1 巡目 #5・2 巡目) |
| C10 | **Controller が Body を観測する口**はエンジンでは作らない。ゲームアセンブリの Controller は Body のスクリプト・コンポーネント・GameRules を**直接読んでよい**(今の `SpeedSterRules` が `RunnerScript` を直接持つのと同じ)。`Produce(tick)` は固定ステップの先頭(Body の Apply より前)で呼ばれるので、読める状態は「その tick の開始時点」 | 自動操縦は位置・速度だけでなく `Motor.Jumping`・コースの Drone・被弾回数・身体パラメータを読む(Codex 1 巡目 #6)。エンジンが観測の型を決めると Body ごとに違う情報を表せない。Controller と Body は同じゲームアセンブリの中で結合してよい |
| C11 | Release / 乗り換え / Body 消失 / Play 停止の経路は今のとおり `LifetimeScope`。Controller の `OnRelease` も同じスコープで呼ぶ。**操作権の変更中(Possess / Release の中)にゲーム側のコールバック(`OnRelease` / `TryPossess`)から `Possess` / `Release` / `RemoveParticipant` を呼ぶのは契約違反**: `GameSession` は `_changingPossession` の印で検出し、`InvalidOperationException` で止める(黙って延期しない。`OnRelease` からの再入なら `LifetimeScope` の解放境界が捕捉してログに出す = 外側の Possess へは伝播せず、再入した操作だけが実行されない)。`ReleaseCore` の後・確定の前に参加者の生存(`Removed` / セッションの `IsActive`)を**再検査**し、変わっていれば仮スコープを捨てて `ParticipantRemoved` / `SessionEnded` を返す | 解放の経路を増やさない。`ReleaseCore` から仮想メソッドが呼ばれるようになるので「ReleaseCore 以降は失敗しない」は成り立たなくなる(Codex 2 巡目 #3) |
| C12 | **固定ステップ番号は `GameSession.StepIndex`**(Play 開始で 0、`RunFixedStep` ごとに +1。World をまたいでも続く)。CommandLog のキーはこれで、`ZTime.Tick`(フレーム単位の simulation tick)や `FrameNumber` は使わない。固定ステップの上限超過(managed の `MaxFixedStepsPerFrame`、結線時は物理の `maxStepsPerFrame`)で時間が捨てられたことは番号からは分からないので、**駆動側が `GameSession.NotifyStepsDropped(count)` を呼び**、Possession が `StepsDropped` を数える。記録再生の一致判定は `StepsDropped > 0` の走りを「未検証」として返す(欠番の推定はしない) | 既存の tick はフレームごとに 1 しか進まず、同じフレームの複数ステップを区別できない(`WorldGameClock::EndSimulation` / `ScriptHost.RunFixedStep`)。超過は累積時間を捨てるだけで番号は飛ばない(Codex 2 巡目 #2) |
| C13 | **Controller と World の寿命**: Controller は Participant 所有で World より長生きする。World の終了(`WorldScope.Dispose`)で Possession が解放されるとき `OnRelease(body)` が呼ばれ、Controller は Body・GameRules への参照をそこで捨てる義務(C10 の直接参照の代償)。次の World では `GameRules.CreateController` が作り直すので、World をまたいで同じ Controller インスタンスを使い回さない(= 参照の持ち越しが構造的に起きない) | C10 で Body を直接読むぶん、消えた Body・終わった GameRules を掴み続ける穴を閉じる(Codex 2 巡目「確認できなかったこと」) |

## 4. 擬似コード

```csharp
public interface ICommandReceiver<TCommand> where TCommand : struct
{
	void Apply(in TCommand command, in TickContext step); // FixedStep で 1 回(その tick の意図があるときだけ)
}

public abstract class Controller
{
	internal abstract bool CanDrive(Entity body, bool requireReceiver); // T の一致(Human は requireReceiver = false)
	public virtual void OnFrame(in TickContext frame) { }                 // 入力の採取(Human だけ)
	// 準備: 資源を取るだけ(取った直後に pending.Defer へ登録)。**今の Body の参照は変えない**(失敗したら元の Body を操作し続ける)
	public virtual PossessResult TryPossess(Entity body, LifetimeScope pending) => PossessResult.Possessed;
	public virtual void OnAttach(Entity body, bool existing) { }          // 確定: ここで初めて Body・GameRules の参照を置く(existing = リロード後の引き継ぎ)
	public virtual void OnRelease(Entity body) { }                         // 解放: Body・GameRules の参照を捨てる(C13)
}
public abstract class Controller<TCommand> : Controller where TCommand : struct
{
	public abstract bool TryProduce(int tick, in TickContext step, out TCommand command); // tick ごとに 1 回。false = 意図なし
}

public sealed class CommandLog<TCommand> where TCommand : struct
{
	public void Append(int tick, in TCommand applied);           // Apply した値だけ
	public bool TryGet(int tick, out TCommand command);          // 再生用
	public IReadOnlyList<(int Tick, TCommand Command)> Entries { get; }
}

// GameSession.Possess(抜粋。順序 = 準備 → 確定)
if (_changingPossession) throw new InvalidOperationException("操作権の変更中に Possess を呼んだ(OnRelease / TryPossess からの再入)"); // C11
… 既存の検査(セッション・参加者・Body の生存・他人が持っていないか)…
Controller controller = participant.Controller;
ReceiverMatch match = MatchReceiver(body, controller);                        // None / Typed / Mismatch(C3 の (a)(b)(c))
if (match == ReceiverMatch.Mismatch || (match == ReceiverMatch.None && !controller.IsHuman))
	return PossessResult.ControllerMismatch;
LifetimeScope pending = WorldScope.CreateChild($"possess:{participant.Name}");
PossessResult prepared;
using (ChangingPossession())                                                   // 再入の印
{
	try { prepared = controller.TryPossess(body, pending); }                   // Human: BindInput → 直後に pending.Defer("input", UnbindInput)
	catch (Exception e) { pending.Dispose(); throw; }                          // 部分的に取った資源は pending が戻す。旧操作権は不変
	if (prepared != PossessResult.Possessed) { pending.Dispose(); return prepared; }
	pending.Defer("controller", () => participant.Controller?.OnRelease(body)); // Controller のインスタンスは捕まえない(C9)
	ReleaseCore(participant, clearCamera: false, 0);                           // 旧 Controller の OnRelease が走る(再入は上の印で止まる)
	if (participant.Removed || !IsActive) { pending.Dispose(); return participant.Removed ? PossessResult.ParticipantRemoved : PossessResult.SessionEnded; } // 再検査
}
controller.OnAttach(body, existing: false);                                   // 確定: Controller が新 Body の参照を置く(旧 Body の OnRelease の後)
… カメラ(既存どおり。失敗は成否に含めない)…
participant.Possession = new PossessionRecord(participant, body, camera, pending, match == ReceiverMatch.Typed ? new CommandLog<T>(firstStep: StepIndex + 1) : null);

// セッションの tick(Body のスクリプトには出ない)
// Update:    Pump()(Body 消失の検出・操作権の解放)→ foreach p in Possessions: p.Controller.OnFrame(frame);
// FixedStep: ++StepIndex; foreach p in Possessions(typed, Body 生存): if (p.Controller.TryProduce(StepIndex, step, out c)) { p.Receiver(body).Apply(c, step); p.Log.Append(StepIndex, c); }
// 駆動側が上限超過で時間を捨てたら NotifyStepsDropped(n)(C12)

// SpeedSter
public readonly record struct RunnerCommand(Vector2 Stick, bool JumpPressed, bool JumpHeld, Vector3 CameraForward);
public sealed class RunnerScript : Component, ICommandReceiver<RunnerCommand> { public void Apply(in RunnerCommand c, in TickContext step) { /* 今の Step() */ } }

public sealed class HumanRunnerController : Controller<RunnerCommand>
{
	bool _pressedLatch; Vector2 _stick; bool _held; Vector3 _forward;
	public override void OnFrame(in TickContext f) { _stick = Input.GetAction("Move").Axis2D; _pressedLatch |= Input.GetAction("Jump").IsTriggered; _held = …; _forward = …; }
	public override bool TryProduce(int tick, in TickContext s, out RunnerCommand c) { c = new(_stick, _pressedLatch, _held, _forward); _pressedLatch = false; return true; }
	public override PossessResult TryPossess(Entity body, LifetimeScope pending)
	{
		int bind = BindInput(body, LocalPlayerIndex);
		if (bind < 0) return PossessResult.InputFailed;
		if (bind > 0) pending.Defer("input", () => UnbindInput(body)); // 取った直後に登録(途中の例外でも pending が戻す)
		return PossessResult.Possessed;                                // _runner / _rules はまだ触らない(OnAttach で置く)
	}
	public override void OnAttach(Entity body, bool existing) { _runner = body.GetComponent<RunnerScript>(); }
	public override void OnRelease(Entity body) { _runner = null; }
}
public sealed class AutoPilotController : Controller<RunnerCommand>   // RunnerScript / SpeedSterRules を直接読む(C10)
{
	public override bool TryProduce(int tick, in TickContext s, out RunnerCommand c) { c = new(new(AutoPilot.Steer(_runner, _rules), 1), AutoPilot.ShouldJump(_runner, _rules), …); return true; }
}
public sealed class ReplayController : Controller<RunnerCommand>      // 決定性チェックの 2 周目
{
	// 相対番号で引く(C6): 同じ Play の中で 2 周目を再生しても、記録の先頭から適用される
	public override bool TryProduce(int tick, in TickContext s, out RunnerCommand c) => _log.TryGet(_log.FirstStep + (tick - _replayStart), out c);
}
```

## 5. 順序と検証

1. `GameFramework.md` §7 に Controller を足す(本書を参照)。
2. `ZenManaged/Gameplay/Controller.cs` / `CommandLog.cs` + `Possess` の順序変更(C5)+ `PossessResult.ControllerMismatch`。既定の Human Controller は
   Receiver の無い Body に対して今の挙動(入力結線だけ)= RPG / Solitaire / Sandbox は無変更(C3。`GameSessionProbeScript` も無変更で通ること)。
3. SpeedSter を 3 Controller に分け、`RunRecorder` を CommandLog + GameRules の位置比較に分ける。`EX_SpeedSter_Auto` は `LocalController = AutoPilot`。
4. テスト(ScriptingTests。わざと壊すと落ちるものを書く):
   - 型不一致(AutoPilot を Receiver の無い Body へ)で Possess が `ControllerMismatch` を返し、旧操作権・入力結線数・カメラが不変。
   - Human の `BindInput` 失敗(存在しないプレイヤー番号)で `InputFailed`、旧操作権は不変。`TryPossess` が例外を投げても同じ。
   - 自動操縦の Possess で `WorldInputAttachment` の結線数が増えない。
   - 固定ステップ 0 回のフレームで押した `JumpPressed` が次の tick に 1 回だけ届き、その次の tick には届かない。同じフレームに 2 tick 進んでも 1 回。
   - 記録時(毎フレーム 1 tick)と再生時(毎フレーム 2 tick / 0 tick 混在)で刻みを変えても、Apply の列(`StepIndex` → command)が一致し、位置が一致する。
   - ホットリロード後も Possession が残り、Controller が作り直され、記録が終了する。解放のクロージャが旧アセンブリの型を掴んでいない(弱参照で確かめる)。
   - Human が型違いの Receiver(`VehicleCommand`)の Body を Possess すると `ControllerMismatch`(互換経路へ落ちない)。Receiver 無しなら今の経路で成功する。
   - `TryPossess` が入力結線に**成功した後**で例外を投げても、結線が戻り(結線数が元どおり)旧操作権は不変。
   - 旧 Controller の `OnRelease` から `Possess` / `RemoveParticipant` を呼ぶと `InvalidOperationException`。`ReleaseCore` の後に参加者が離脱していれば確定しない(再検査)。
   - 上限超過で時間を捨てたフレームを含む走りは `StepsDropped > 0` で、再生の一致判定が「未検証」を返す。同じフレーム内の 2 ステップが別の `StepIndex` を持つ。
   - 同じ Play の中で、`StepIndex` 1〜N の記録を N+1 から再生しても記録の先頭から適用される(相対番号。C6)。
   - 乗り換え(A → B): 準備失敗なら Controller は A を観測し続ける(`OnAttach(B)` は呼ばれない)。成功なら `OnRelease(A)` → `OnAttach(B)` の順で、確定後に B を観測する。
   - `OnRelease` からの再入は `LifetimeScope` の解放境界で捕捉されログになる(外側の Possess へ例外は伝播しない)= テストは「再入した操作が実行されていない」ことを見る。

## 6. 未決

- ネットの予測・巻き戻しは本書の外(CommandLog の単位だけ合わせておく)。
- カメラの向き(`CameraForward`)は人の意図の一部として Controller が入れる。カメラの明示指定(`GameFramework.md` §11)とは別件。
- 固定ステップの上限超過(spiral 防止)で捨てられた時間は `StepsDropped`(C12)で数え、その走りは決定性チェックの対象外(未検証を返す)。
  `GameVerificationLoop.md` のアクション入力テープ(`input.inject` の記録)と CommandLog は別物(前者はデバイス側、後者は Body へ適用した意図)。
  両者の対応付けは本書の外。

## 7. レビューの記録

Codex 設計 1 巡目(2026-10-25。6 件、すべて採用): Produce がフレーム単位だと再生で tick を飛ばす(→ tick ごとの Produce。C2 / C6)/ ホールドが
押下を再発火する(→ latch 消費。ホールド廃止。C7)/ Receiver 必須と既存ゲーム無変更が両立しない(→ 型付きは opt-in。C3)/ `OnPossess` の失敗を
返せない(→ `TryPossess` + 準備 → 確定の順序。C4 / C5)/ ホットリロード方針が無い(→ C9)/ AutoPilot の観測が位置・速度では足りない(→ 直接読む。C10)。
Codex 設計 2 巡目(5 件、すべて採用): 準備の資源を仮スコープへその都度登録しないと途中の例外で漏れる(→ `TryPossess(body, pending)`。C5)/
解放のクロージャが旧 Controller を捕まえる(→ 解放時に `participant.Controller` を引く・リロードは `OnAttachExisting`。C9)/ Human の型違い Receiver が
互換経路へ黙って落ちる(→ None / Typed / Mismatch の 3 区別。C3)/ 既存の tick はフレーム単位で、超過は番号に出ない(→ `StepIndex` + `NotifyStepsDropped`。C12)/
`OnRelease` からの再入で離脱済み参加者に確定しうる(→ 再入の印と再検査。C11)。Controller と World の寿命は C13 に明記。
Codex 設計 3 巡目(継続 1 + 新規 2、すべて採用): 擬似コードの `TryPossess` が `pending` を受けていなかった(→ §4 を C5 に合わせた)/ Play 通算の `StepIndex`
では同じ Play の 2 周目を再生できない(→ `CommandLog.FirstStep` と相対番号。C6)/ 乗り換えで同じ Controller の参照が新 Body → 旧 Body の解放で消える
(→ 準備 `TryPossess` / 解放 `OnRelease` / 確定 `OnAttach` の 3 段。C2)。C11 の再入の例外は `LifetimeScope` の解放境界で捕捉・ログ化される(外へ伝播しない)。
3 巡で Codex の「収束」判定は得ていない(3 巡目の残件は上の 3 件で、本書で閉じたと判断。次は実装レビューで見る)。
