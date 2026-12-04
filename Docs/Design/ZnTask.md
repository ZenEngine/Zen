# ZnTask(シミュレーションが所有する構造化 async)

作成: 2026-09-29。状態: **実装済み(2026-09-29。`ZenManaged/ZnTask.cs`・`TaskScope.cs`。§11)**。
関連: `GameplayScriptingModel.md` §3(async の契約。本書で改訂)・`StateMachine.md` §4.4・§4.6・§6(状態のタスク)・
`PlayPause.md`(デバッグ Pause)・`GameTime.md`(時計・凍結)・`GameVerificationLoop.md`(決定性)。

## 1. 目的

**ZnTask = ゲームのシミュレーションが所有する、構造化された async。** 軽量な汎用 Task ではない。

- 継続は**シミュレーションのスレッド**の**決まった位相**で再開する(現行どおり)。
- すべてのタスクは**ちょうど 1 つのスコープ**に属し、スコープより長生きしない(§2)。
- 止め方は 2 つ: **Cancel**(後始末を走らせて終える)と **Abort**(何も走らせずに捨てる)(§4)。
- 時間は**スコープの時計**で進み、時計が止まれば止まる(§3)。タスク単位の一時停止は持たない。
- await できるものを限る(§5)。どこで待っているかを runtime が全部知っている状態を保つ。

**境界**: ゲームのシミュレーション = ZnTask。エディタ・IO・ネットワーク・ツール = .NET の `Task` / `ValueTask`。
別スレッドの結果をシミュレーションへ入れるときは、スレッド安全な受け箱に置き、処理点(シミュレーションのスレッド)で取り出す。
ZnTask の runtime 自体はスレッド安全にしない。

## 2. スコープの木

```
WorldScope(プレイのセッション)
├ ComponentScope(スクリプトの取り付けごと)
│   ├ タスク(OnBegin・Forget したもの・…)
│   └ StateMachineScope
│       └ StateScope(段ごと)
│           ├ 段のメインタスク
│           └ その中から起動した子
├ ComponentScope
└ SessionScope(GameSession・GameRules など Entity を持たない主体)
```

- **`TaskScope` は汎用の構造**で、Component・状態機械・Entity の型を知らない。持つのは:

  | 項目 | 意味 |
  |---|---|
  | `Parent` / `Children` | 木。子は登録順を保つ |
  | `State` | `Active` / `Canceling` / `Canceled` / `Aborted`(`Canceled` と `Aborted` は終端) |
  | `Clock` | 時計の解決(§3)。無ければ親から継ぐ |
  | `Lifetime` | 持ち主の世代込みハンドル(任意)。世代が合わなくなったら `Aborted` として扱う |
  | `Label` | 診断用の名前(`script.tasks`・Trace) |

- **誰がどのスコープを作るかは上位の責任**: `ScriptHost` が WorldScope・ComponentScope・SessionScope を、状態機械が StateMachineScope・
  StateScope を作る。`TaskScope` の側からは作らない。
- **タスクの所属 = 起動した時点の現在のスコープ**(`TaskScope.Current`)。`async ZnTask` メソッドのビルダーが `Start` で記録する。
  現在のスコープは、スクリプトの呼び出しの周り(`ScriptHost`)・状態の `Enter` などの周り(状態機械)・継続の再開時(記録したスコープ)で設定される。
  現行の「発行元の所有者(`CurrentOwner`)」はこれに置き換わる。
- 明示して子を作るときは `scope.Run(() => FooAsync())`(ラムダの実行中だけ `Current = scope`)。
- **await は所有を移さない。** 別のスコープで起動されたタスクを await してもよいが、そのタスクの寿命は起動したスコープのまま。
  1 つの ZnTask は 1 回しか await できない(現行どおり)ので、1 つのタスクを複数の待ち手が共有することは起きない。
- `Canceled` / `Aborted` のスコープでタスクを起動すると、その場で `OperationCanceledException`(起動しない)。

### 2.1 用語の分担: TaskScope = 所有、CancellationToken = 伝達

| | 役割 | 誰が触るか |
|---|---|---|
| `TaskScope` | 寿命を**所有し、終わらせる**(`Cancel()` / `Abort()`)。Zen の実行モデルの正本 | 寿命を所有する側だけ(`ScriptHost`・状態機械・`Race`) |
| `System.Threading.CancellationToken` | 寿命の終わりを**子へ伝え、観測させる** | ゲームコード(普段見るのはこちらだけ) |

- ゲームコードの見た目は普通の C# にする: `async ZnTask AttackAsync(CancellationToken cancellationToken)`・
  `await ZnTask.Delay(0.2f, cancellationToken)`。独自のトークン型(`ZnCancellationToken` のような名前)は作らない。
- トークンの入手口: `scope.Token`(所有側)・`StateContext.CancellationToken`(状態)・Component の寿命のトークン
  (`Component.OnBegin(CancellationToken)` の引数 = その Component の ComponentScope の `Token`)。どれも対応するスコープの `Token`。
- **トークンは寿命の仕組みそのものではない。** タスクは起動時のスコープに自動で属する(§2)ので、トークンを**渡し忘れても**スコープの終わりで止まる。
  トークンは (1) 見慣れた書き方、(2) .NET の `Task` 側(IO など。§1 の境界の外)へ寿命を渡す口、(3) 利用者が自分で作った
  `CancellationTokenSource` による局所的な中断(タイムアウト・入力での取りやめ)のためにある。
- `Abort` はトークンからはできない(`CancellationToken` は Cancel の意味しか表さない)。Abort はスコープの所有者だけが呼ぶ。

**トークンの扱いの規則**:

- **ZnTask の待ちは、トークンのキャンセルを位相のポンプで読む**(`IsCancellationRequested`)。`token.Register` のコールバックで再開しない。
  `CancellationTokenSource.Cancel()` は呼んだスレッドで登録済みのコールバックを同期実行するので、IO スレッドからのキャンセルで継続が
  別スレッドで走るのを防ぐため。トークンで待ちが取りやめになった await は、次の同じ位相のポンプで `OperationCanceledException` を受ける。
- 利用者のトークン(自分の CTS)で取りやめになるのは**その await だけ**(タスクは例外として巻き戻る)。スコープは終わらない。
  寿命を終わらせるのは常にスコープ。
- スコープの `Token` は、求められたときに初めて CTS を作る(求められなければ確保ゼロ)。キャンセル済みの CTS は `TryReset` できないので
  使い回さない(求めたスコープごとに 1 つ)。止まったスコープの `Token` はキャンセル済みのトークンを返す。
  子スコープのトークンは親の終わりでも取りやめになる(連結は Zen のスコープの木で行い、`CreateLinkedTokenSource` は使わない)。
- **Cancel では**スコープの CTS を同期でキャンセルしてよい(`token.Register` された利用者のコールバックも走る。Cancel はユーザーコードを走らせてよい)。
- **Abort では**スコープの CTS のキャンセルを**次のポンプまで遅らせる**(Abort はユーザーコードを同期で走らせない。§4.3)。遅らせる間も
  ZnTask の側はスコープの State で止まっているので、トークンの遅れは .NET 側の観測者にしか影響しない。

## 3. スケジューリングと時計

スコープが持つ時間の情報は 2 つに分ける。

| 概念 | 答える問い | 使う await |
|---|---|---|
| **時計**(Clock) | 何秒進んだか(double の時刻と delta。倍率・凍結を反映済み) | `Delay`(と状態機械の `After`) |
| **再開の時点**(ProcessPoint の提供元) | いつ継続を再開してよいか(位相のポンプ) | `NextFrame` / `NextFixedStep` / `NextPreRender` / `WaitUntil` |

- どちらもスコープが持ち、無ければ親から継ぐ。今はどちらも 1 種類(ゲーム時間・プレイ中の位相のポンプ)だが、
  UI 時間・演出の時間・エディタのプレビュー・リプレイのように、スコープごとに差し替えられる形にしておく。
- .NET の `TimeProvider` は使わない(実時間が前提で、タイマーのコールバックがスレッドプールで走るため)。Zen の時計と再開の時点の 2 つの口にする。

- **シミュレーションのスレッドだけ。** スコープの木の変更・継続の登録・Cancel / Abort はすべてシミュレーションのスレッドで行う。
  他のスレッドから呼んだら例外(開発ビルドで検査)。登録順・停止順が決定的であることの前提。
- 位相は現行どおり(`NextFrame` = Update の冒頭、`NextFixedStep` = 固定ステップの冒頭、`NextPreRender` = PreRender の冒頭。
  `Delay` / `WaitUntil` は Update 位相)。同じ位相の中の再開順は登録順。
- **`Delay` はスコープの時計の期限で待つ。** 期限 = 登録時の時刻 + 秒数(double の時刻)。フレームごとに float の dt を引く現行方式はやめる
  (長時間で誤差が積もり、時計の違う主体を混ぜられないため)。時計は `GameTime.md` の時間グループができるまではゲーム時間。
- **止まる理由は時計だけ。** デバッグ Pause(`PlayPause.md`)と凍結(`GameTime.md` §2.1。スコープの時計の実効倍率 0)では、
  そのスコープのタスクは再開しない(`NextFrame` / `WaitUntil` も)。`Pause(scope)` のようなタスク単位の一時停止は作らない
  (「World も Component も動いているのにタスクだけ止まる」という別の時間の形を作らない)。

## 4. 止め方

### 4.1 待機登録(await registration)

**継続を後から探して消すのではなく、待つ時点で「切り離せる登録」を受け取り、スコープがそれを所有する。**

```
TaskScope ──所有── タスク(中断中の async メソッド)──所有── 待機登録 ──付いている── 待ち元
```

- 待ち元は継続を登録するとき、**待機登録**を返す。待機登録ができることは 2 つだけ:
  - `Wake(canceled)`: 待ち元から外し、`OperationCanceledException` で再開する(Cancel)
  - `Detach()`: 待ち元から外し、再開しない(Abort)
- 待ち元は 2 種類で、どちらも同じ形の待機登録を返す:

  | 待ち元 | 例 | 外すもの |
  |---|---|---|
  | スケジューラのノード | `NextFrame` / `Delay` / `WaitUntil` | ノード |
  | 別の ZnTask の完了 | `await OtherAsync()` | その完了待ちの継続(現行の promise は継続を 1 つ持つので、それを消す) |

- タスクは同時に高々 1 つの待機登録を持つ(1 つの await で止まっている)。再開・Cancel・Abort のどれでも、その登録は外れて消える。
- **不変条件: タスクが成功・失敗・キャンセル・打ち切りのどれで終わっても、そのタスクの待機登録は 0。スコープが終わったら、そのスコープと
  子孫の待機登録は 0。** 開発ビルドでスコープの終わりに検査し、残っていたら報告する(待ち元にぶら下がった継続 = 漏れ)。
- 待機登録はプールする(定常の確保ゼロを保つ)。

**現行の穴**: `CancelOwner` はスケジューラのノードだけを見るので、別の ZnTask を待っている継続は止まらない。また、再開時に
所有者を確かめるだけでは、**永遠に再開されない継続**(待ち元が終わらない)がぶら下がり続ける。待機登録の所有はこの両方を塞ぐ。

### 4.2 Cancel(正常な終わり方)

```
scope.Cancel():
    State = Canceling(以後、このスコープと子孫での新しい await・起動は、その場で OperationCanceledException)
    子スコープを深い順に、同じスコープの中は登録と逆の順に:
        中断中の各メソッドについて: 待機登録の Wake(canceled)(待ち元から外す → OperationCanceledException で同期的に再開。finally / using が走る)
    巻き戻しの後、まだ終わっていないタスクが残っていれば: そのタスクを Abort し、CancellationIgnored を報告する
    State = Canceled
```

- **Cancel はユーザーの継続(`finally` など)を同期的に実行する。** 呼び出し元は、呼び出しの中でユーザーコードが走り、再入が起き得る
  ことを前提にする(状態機械は「退出中」の印で再入を封じる。`StateMachine.md` §4.6)。
- **キャンセルされたタスクは、同期的な後始末だけを行って終わらなければならない。** 後始末の中の await は §5 でコンパイルエラー。
  キャンセルを握りつぶして待ち続けたタスクは Abort され、`CancellationIgnored` として報告される(`Cancel()` の戻り値と Trace)。
- 実行中のタスクが自分のスコープを Cancel した場合、そのタスク自身は次の await で `OperationCanceledException` を受ける。
- 完了済みの結果を受け取る直前だった継続(デバッグ Pause 中に待ち元が完了し、保留されていたもの)も、Cancel では
  `OperationCanceledException` で再開する(結果を読ませない)。現行の「再開せずに捨てる」から変える: 後始末が必ず 1 回走ることを優先する。

### 4.3 Abort(異常時・ホットリロード)

```
scope.Abort():
    State = Aborted
    子スコープを深い順に、同じスコープの中は登録と逆の順に:
        中断中の各メソッドについて: 待機登録の Detach()(待ち元から外して参照を切る)。再開しない
    このスコープのタスクの完了を待っている「スコープの外の」待ち手には、次の同じ位相のポンプで OperationCanceledException を届ける
```

- **Abort はユーザーコードを一切同期的に実行しない**(`finally` も走らない)。Faulted の機械・ホットリロードの旧 ALC のコードのため。
- スコープの外の待ち手を放置すると永遠に待つので、キャンセルとして届ける。ただしその場では走らせず、次のポンプ(= 別の時点)で走らせる。
- 捨てた async メソッドの実行体(プールの runner)はプールへ戻さない。頻発しない前提で許容する(`script.tasks` で数を出す)。

### 4.4 どのライフサイクルでどちらを使うか

| きっかけ | 対象 | 使うもの | 現行 |
|---|---|---|---|
| スクリプトの取り外し・Entity の破棄 | ComponentScope | Cancel | `CancelOwner`(同じ意味。追跡の穴だけ塞ぐ) |
| プレイ停止 | WorldScope | Cancel | `CancelAll` |
| ホットリロード | 旧 ALC の ComponentScope | **Abort** | `CancelOwner`(旧 ALC の `finally` が走っていた。やめる) |
| 状態の正常な退出・Stop | StateScope | Cancel | —(`StateMachine.md` §4.6) |
| 状態機械の Faulted | StateMachineScope | Abort | — |

## 5. await してよいもの

`async ZnTask` / `async ZnTask<T>` メソッドの中では、次だけを await できる:

- `ZnTask` / `ZnTask<T>`
- `ZnTask.NextFrame()` / `NextFixedStep()` / `NextPreRender()` / `Delay()` / `WaitUntil()`(それぞれ `CancellationToken` を取る版を持つ)
- `ZnTask.WhenAll(...)` / `ZnTask.Race(...)`(§6)

**アナライザ(SourceGen と同じ配布)のエラー**:

- 上以外の awaitable(`Task` / `ValueTask` / 任意の `GetAwaiter()`)の await。継続がスレッドプールや別の同期文脈で再開し、スコープの外へ出るため。
- **`finally` と `catch` の中の await**。後始末は同期に限る(§4.2 の契約をコンパイル時に保証する)。
- `ConfigureAwait` の使用(意味を持たない)。

現状のゲームコード・ZenManaged で ZnTask の中から `Task` を await している箇所は無い(2026-09-29 確認)ので、既存コードの移行は発生しない。

**すり抜けた await の安全網(2026-10-23)**: アナライザをすり抜けた `Task` の await(ZnTask の外の `async void` / `async Task`、
外部ライブラリの呼び戻し、ZnTask の中の取りこぼし)の続きは、シミュレーションのスレッドの `SynchronizationContext`
(`GameSynchronizationContext`。Boot で設定)の受け箱に入り、**次の進めるフレームの Update の冒頭(ZnTask の再開の直前)**に
シミュレーションのスレッドで走る。スレッドプールでゲームの状態(ブリッジを通らない C# のフィールド)に触る壊れ方を防ぐためで、
本来の道は ZnTask のまま(スコープで止められない・順序は完了の順で決定的でない)。

- 続きの例外はエラーログに出して残りを続ける。
- まだ走っていない続きは **play の停止・ゲームのアセンブリの解放(ホットリロード)・Shutdown で捨てる**(その async メソッドは完了しない。
  旧アセンブリを掴まないため)。捨てた数は警告に出す。
- `Send`(同期で待つ)はシミュレーションのスレッドからだけ。他のスレッドから待つのはデッドロックの元なので例外にする。
- 境界の外のスレッド(スレッドプール・ファイナライザ)で起きた異常は `ManagedFaultReporter` がエンジンのログへ出す
  (`AppDomain.UnhandledException` = この後プロセスが落ちるのでログを書き切ってから戻る / `TaskScheduler.UnobservedTaskException`)。

## 6. 組み合わせ

- **`WhenAll(tasks)`**: 借りたタスクの完了をすべて待つ。**借りたタスクは止めない**(所有していないため)。待っている側のスコープが
  キャンセルされたら、`WhenAll` は待ち元から外れて `OperationCanceledException` になる(借りたタスクは自分のスコープの寿命のまま)。
- **`Race(factories)`**: `ZnTask.Race(() => FooAsync(), () => BarAsync())`。**Race が子スコープを作り、その中で各タスクを起動して所有する。**
  最初に終わったものが勝ち(成功でも失敗でも)。勝者が決まったら子スコープを Cancel(負けたタスクの後始末は同期で走る)→ 勝者の結果を返す
  (勝者が失敗ならその例外を投げる)。戻り値は勝者の番号(値版は番号と値)。
- **`WhenAny` は廃止し、`Race` に置き換える。** 現行の `WhenAny` は負けたタスクを止めずに結果だけ捨てており、構造化の原則に反する。
  借りたタスクを止めてよいかは借り手に判断できないので、「止めてよい = 自分で起動した」形(`Race`)だけを持つ。使用箇所は現在 0 件。
- `Forget()` は「待たない」だけで、寿命は起動したスコープのまま(スコープの終わりで止まる)。失敗はログ(現行どおり)。

## 7. タスクの終わり方

| 終わり方 | 待ち手に届くもの | 備考 |
|---|---|---|
| 成功 | 結果 | |
| 失敗 | その例外 | 誰も待っていなければログ(現行どおり) |
| キャンセル | `OperationCanceledException` | 後始末は済んでいる |
| 打ち切り(Abort) | スコープの外の待ち手にだけ、次のポンプで `OperationCanceledException` | 後始末は走っていない |

## 8. 診断(Tracker)

観測できることを最初から runtime に組み込む(後付けの計測にしない)。

- **追跡する情報**(タスクごと): スコープ・親タスク(起動したタスク)・今の待ち元(種類と対象)・起動した tick・最後に再開した tick・
  時計・State(中断中 / 巻き戻し中 / 終了)・Cancel 要求の有無・起動したメソッド(async メソッドの型名から得る。ソース位置は PDB があれば)。
- **`script.tasks`**: スコープの木で表示する。

  ```
  World
  └ Player #42
     └ CharacterComponent
        └ StateMachine
           └ Attack#7
              ├ AttackAsync   待ち: Delay 0.2s(残り 0.02s) 起動 18270 / 最終再開 18284
              └ VfxAsync      待ち: ZnTask(PlayVfxAsync)    起動 18270
  ```

- **報告**: `CancellationIgnored`(どのスコープの・どのメソッドが)・スコープの終わりに残った待機登録(§4.1 の不変条件違反)・
  シミュレーションのスレッド以外からの操作・世代違いによる打ち切り・Abort で捨てた実行体の数。
- **Trace**: タスクの起動・再開・Cancel・Abort・終了を、状態機械の Trace(`StateMachine.md` §9)と同じ tick 軸に載せる。
  `Attack Enter → AttackAsync 起動 → Delay で待機 → Cancel → finally → Attack Exit` が 1 本の時間軸で読める。
- 開発ビルドで常時有効(追跡の情報は待機登録とタスクの箱に同居させ、追加の確保をしない)。出荷ビルドでは型名と State だけ残す。

## 9. テスト(状態機械より先に通す)

ZnTask 単体(ランタイム無しでポンプを駆動する口を使う):

1. `NextFrame` / `Delay` / `WaitUntil` で待っている最中の Cancel
2. 別の ZnTask を待っている最中の Cancel(**待ち元が終わらなくても**止まる)
3. 別の ZnTask を待っている最中の Abort(待ち元から参照が外れる)
4. 入れ子(A が B を、B が C を待つ)で、A のスコープの Cancel が C まで届く
5. Cancel で `finally` がちょうど 1 回走る / Abort では 1 回も走らない
6. キャンセルを握りつぶすと `CancellationIgnored`・そのタスクは Abort される
7. 破棄 → スロットが再利用された Entity の世代違いで、古いタスクが蘇らない
8. 停止順: 深い子スコープが先・同じスコープは登録と逆順(記録した `finally` の順で確認)
9. `Race`: 負けたタスクが Cancel される・勝者の失敗が伝わる・待っている側の Cancel で全員止まる
10. `WhenAll`: 借りたタスクを止めない・待っている側の Cancel で外れる
11. Abort したスコープのタスクを外から待っていた待ち手が、次のポンプで `OperationCanceledException` を受ける(その場では走らない)
12. `Canceled` のスコープでの起動・await がその場で `OperationCanceledException`
13. `Delay` が期限(double)で決まり、長時間相当の時刻からでも tick がずれない
14. デバッグ Pause 中に保留された継続が、Cancel で結果ではなく `OperationCanceledException` を受ける
15. シミュレーションのスレッド以外からの操作が例外(開発ビルド)
16. トークン: 渡し忘れてもスコープの Cancel で止まる・利用者の CTS を別スレッドでキャンセルしても継続はシミュレーションのスレッドの次のポンプで再開する・
    利用者のトークンではスコープが終わらない・Cancel で `token.Register` のコールバックが走り、Abort ではその場で走らない(次のポンプで走る)・
    トークンを求めないスコープは CTS を確保しない
17. 待機登録: 成功・失敗・Cancel・Abort のどの終わり方でも、タスクとスコープの待機登録が 0 になる(スコープの終わりの検査が通る)
18. Tracker: `script.tasks` の木に、スコープ・待ち元・起動 tick・最終再開 tick が出る

アナライザ: `Task` の await・`finally` / `catch` 内の await・`ConfigureAwait` がエラーになり、許可したものは通る。

既存のセルフテスト(`ZnTaskProbeScript` など)と `ScriptingTests` は移行後もそのまま通ること。

### 9.1 持ち込まないもの

- 反応型ストリーム(Observable・演算子群・購読 API)。ZnTask は async/await の構造化に留める。
- 「例外が出ても流れを止めない」経路。ZnTask の例外はタスクの失敗であり、状態機械では Faulted になる(非終端のエラーという区分を作らない)。
- 「次が来たら前を取りやめる」ような並行処理の方針(Latest / Switch)。必要になったら、所有の意味を名前に含む組み合わせとして `Race` と同じ規則で足す。

## 11. 実装状況(2026-09-29)

**実装済み**: §2〜§8 の全体。`ZenManaged.Tests`(29 本)・`ScriptingTests`(既存 61 本 + 状態機械の E2E 1 本)がすべて通る。

**実装で決めた点・設計から変えた点**:

- **スコープが追うのは「生きているタスク」**(実行体を作ってから終わるまで)。待機登録はタスクの側が持つ。Cancel は待機登録を持つ
  タスクを起こし、巻き戻しの後も生きている(いま実行中のものを除く)タスクを `CancellationIgnored` として打ち切る。これで ZnTask 以外の
  awaitable で待っているタスクも取りこぼさない(待機登録だけを追うと検出できない)。
- 止まっているスコープからの await は、awaiter の `IsCompleted` を真にして、その場で `OperationCanceledException` を投げる
  (キャンセルされたタスクが別の待ちへ逃げられない)。
- `Race` は、外側の Cancel で子が止められている最中に勝者が決まった場合でも、**子の後始末がすべて済んでから**完了する
  (スコープの `WhenStopped`)。先に完了すると後始末の途中で待ち手が再開してしまう(テストで検出して直した)。
- 時計は `ZnClock`(`ZnClock.Game` = ScriptHost が進めるフレームの delta を double で積算。Play 開始で 0)。スコープは `Clock` を持ち、
  親から継ぐ。「再開の時点」の提供元の差し替えは未(位相のポンプは 1 種類)。
- 持ち主の世代込みハンドル(`Lifetime`)は未。タスクはエンティティではなくスコープに属し、取り外しでスコープが止まるので、古いタスクが
  新しい個体で蘇ることは構造上起きない。エンティティから時計を引く必要が出る時間グループ(`GameTime.md` 段階 2)で足す。
- ZnTask 以外の awaitable を await したタスクは、実行時にも型ごとに 1 回警告する(アナライザ ZENSG009 の取りこぼし用)。
- アナライザ: ZENSG009(ZnTask 以外の await。`ConfigureAwait` もこれに含まれる)・ZENSG010(`finally` / `catch` の中の await)。
- 異常の報告口 `SimulationFaults`・公開のログ `ZLog`・自分で書き出す `[SimState]` の受け口 `ISimStateValue` を ZenManaged に足した
  (状態機械が使う。汎用)。
- テスト用の口: `ZenManaged.Testing.ZnTaskTestHost`(ホスト無しでポンプと時計を進める)。

**未**: §9 の 14(デバッグ Pause 中に保留された継続の Cancel)は単体テストが無い(`ScriptHost.Halted` がホストの内部状態のため)。
実装は `DeferResume` のノードを待機登録として持つので、Cancel で `OperationCanceledException` を受ける。

## 10. 実装順

1. `TaskScope`(木・State・現在のスコープ・世代・遅延生成のトークン)と、ビルダーの `Start` での所属の記録。`CurrentOwner` を置き換える。
2. 待機登録(ノードと、別タスクの完了待ちの両方が返す・スコープが所有・0 になる不変条件の検査)。Tracker の情報もここで持たせる。
3. Cancel(同期の巻き戻し・停止順・`CancellationIgnored`)。
4. Abort(取り外し・外の待ち手への遅延通知)。
5. `Race` / `WhenAll` の構造化、`WhenAny` の削除。
6. `Delay` の期限化(double の時刻)。
7. `ScriptHost` の載せ替え(WorldScope・ComponentScope・SessionScope。detach = Cancel・プレイ停止 = Cancel・ホットリロード = Abort)。
8. アナライザ(§5)。
9. その後に `StateMachine.md` の実装へ進む。
