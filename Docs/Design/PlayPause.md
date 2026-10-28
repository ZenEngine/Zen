# Play の一時停止と Step(Pause / Step)

状態: **段階 1 実装済み**(2026-09-26。GameTime.md §9 の段階 1。実機での目視確認は未)。実装の対応は §14。
関連: [GameFramework.md](GameFramework.md) §4(起動の契約・WorldGameplayGate)、[GameplayScriptingModel.md](GameplayScriptingModel.md)(ZnTask・ライフサイクル)、[Input.md](Input.md)。

## 0. 目的と範囲

Play 中のゲームを**デバッグのために**止め、1 刻みずつ進める。止めている間もエディタ操作・描画・Eject(F8)での自由カメラは動く。

本書の本体は「ボタン」ではなく **何を止め、何を動かし続けるかの境界** である。境界は「呼び出しの入口」単位で定義する(§3)。

非目標:

- **結果の再現性は保証しない。** Step は「毎回同じ量だけ進める」までを保証する。Jolt のマルチスレッド、ロード完了のタイミング、実時間に依存するコードがあるため、同じ操作で同じ結果になるとは限らない。
- ゲーム内のポーズメニュー(ゲームが自分で時間を止める)とは別物。そちらは将来の時間倍率(C# 側)で扱う。本書の Pause はエディタ(開発者)のためのもの。
- 時間倍率(スローモーション)・Play を Pause 状態で開始するオプションは後回し(§13)。

## 1. 用語

| 用語 | 意味 |
|---|---|
| ゲーム時計 | World ごとの時計(`WorldGameClock`・WorldSubsystem)。GameWorld だけが持つ。持たない World(編集用・プレビュー)は実時間で動く |
| Pause 要求 | エディタ/コンソールが立てるフラグ。Play 中だけ意味を持ち、Stop で消える |
| **実効 Pause** | `Pause 要求 && WorldGameplayGate が開いている`。止めるかどうかは常にこれで判定する |
| **予約 Pause** | `Pause 要求 && 門が閉じている`(起動準備中・World 切り替え中)。まだ止めない(§5) |
| 進めるフレーム | 実効 Pause でないフレーム、または Step を消費するフレーム |
| 止まったフレーム | 実効 Pause で、Step を消費しないフレーム |

WorldGameplayGate の書き手は GameSession だけ、という契約(GameFramework.md §4)は変えない。Pause はゲーム時計が持ち、門には書かない。

## 2. 状態と判定のタイミング

- ゲーム時計の状態: `pauseRequested`、`pendingSteps`(未消費の Step 数)。
- **Step の消費はフレーム先頭(FrameBegin)で 1 回だけ確定する**(`stepThisFrame`)。1 フレームに消費する Step は 1 つまで。複数要求はフレームをまたいで 1 つずつ消費する(各 Step の結果が 1 回ずつ描画される)。
- **実効 Pause は各消費者が「その時点で」評価する**(フレーム先頭で固定しない)。門はフレームの途中(C# の Update の中)で開き得るため(§5)。
- 各消費者に渡すゲーム用の dt は次の 1 つの関数だけで決める(個別に計算しない):
  `GameDelta = 実効 Pause ? (stepThisFrame ? stepWidth : 0) : 実時間の dt`
  `stepWidth`(Step 幅)は §8。GameDelta は「ゲーム時間」の delta で、ワールド時間や時間グループはここに倍率を掛けて進む(GameTime.md §1)。
- C# には FrameContext で「このフレームは進めるか」と dt を渡す(interop の版を上げる)。C# はネイティブと同じ判定を自前で持たない。ただしフレーム途中に門が開く場合(§5)は、C# 側がその時点で停止へ切り替える。

## 3. 止める入口と動かす入口

**原則: 止まったフレームでは、下表で「止める」とした入口を呼ばない。** 「ゲームのコードを一切実行しない」という抽象的な約束ではなく、入口の一覧で定義する。一覧に無い入口を追加するときは、本表に行を足すことを実装の条件とする。

### 3.1 C#(ZenManaged / ScriptHost)

| 入口 | 中で走るもの | 止まったフレーム |
|---|---|---|
| `UpdateExport` の先頭 | `ZTime` の更新 | **動かす**。ただし `ZTime.DeltaSeconds = 0`。`FrameNumber` は進めない(ゲームのフレームとして数えない) |
| 〃 `PumpUnloadCheck` | 旧 ALC の回収確認(ユーザーコードなし) | **動かす** |
| 〃 `PumpReload` | ホットリロード(ユーザーコードあり) | **保留**(§4) |
| 〃 `ZLoadRequest.PumpPending` | ロード完了コールバック(**ユーザーコード**) | Play 中は**止める**(§6)。edit 中は今までどおり動かす |
| 〃 `Input.BeginFrame` | 入力の前回状態の更新 | **止める**(§9。前回状態を「最後に進めたフレーム」のまま保つ) |
| 〃 `GameSession.Pump` | 操作中 Body の消失検出 → GameRules(ユーザーコード) | **止める** |
| 〃 `ZnTaskScheduler.Pump(Update)` | 継続の再開(NextFrame/Delay/WaitUntil) | **止める**。Delay の残り時間も減らさない |
| 〃 自前の固定ステップ(物理が無い World) | `[Update(FixedStep)]` | **止める** |
| 〃 `DispatchPhase(Update)` | `[Update(Update)]` のメソッド | **止める** |
| `LateUpdateExport` | ZnTask(PreRender)+ `[Update(PreRender)]` 配信 | **止める** |
| `FixedStepExport` | ZnTask(FixedStep)+ `[Update(FixedStep)]` | 物理が進まないので**呼ばれない**。呼ばれても無視する(防御) |
| `OnScriptAttachedExport`(実行中の attach) | `descriptor.Create()`(ユーザーのコンストラクタ)→ `OnAddedToWorld` → `OnBeginSimulation` → `OnSimulate` | **生成ごと保留**。記録(型名+blob)だけ作り、生成とライフサイクルは次の進めるフレームで行う(既存の「型未解決なら記録のみ」と同じ扱い) |
| `OnScriptDetachedExport` / `OnEntityDestroyedExport` | `OnEndSimulation` / `OnRemovingFromWorld` / ZnTask キャンセル(finally) | 止まったフレームでは**ゲームワールドの構造変更を起こさない**(§6)ので、原則として呼ばれない。例外は Stop(次行) |
| `SetPlayModeExport(0)` ほか Stop 経路 | `OnEndSimulation`・`CancelAll`(finally)・`DetachGameInstances` | **動かす**。Pause 中の Stop は通常どおり後始末のユーザーコードを走らせる |
| ZnTask の完了 → 待ち手の再開(`ZnTaskPromise.Complete`) | 待っている async メソッドの続き(**同期的に呼ばれる**: ZnTask.cs `Complete`) | **止める**。停止中に完了した場合は、続きをスケジューラの保留キューへ積み、進めるフレームで再開する(§5 の割り込みで必要) |

### 3.2 ネイティブ

| 消費者 | 使う時間 | 止まったフレーム |
|---|---|---|
| 物理(`WorldPhysicsAttachment` の固定ステップ) | ゲーム時計 | 進めない(繰り越し時間も増やさない)。結線の完了(`PollBindings`)は動かす |
| アニメ(`WorldAnimationAttachment::EvaluatePoses`) | ゲーム時計 | dt = 0 で評価(姿勢は維持) |
| カメラ(`GameViewportClient::LateUpdate` → `CameraDirector::Advance`) | ゲーム時計 | dt = 0(ブレンド・補間が進まない)。**Eject 中の自由カメラは実時間**(エディタ側の client) |
| ゲーム UI(`UiSystem::DispatchInput` / `Update`) | ゲーム時計 | 入力配送を止め、アニメを dt = 0 で進める |
| ゲーム用の入力評価(`PlayerInput::Tick`) | — | **止める**(§9) |
| `KeyboardMouseBridge::EndFrame` | — | **動かす**(フレームごとの移動量・ホイールは毎フレーム捨てる) |
| 描画の時刻・差分(エフェクト・海・雲・マテリアル Time・風・フォグ) | シーン時計(§7) | 差分 0 |
| ゲームワールドへの構造変更の適用(ストリーミングのセル適用・ランタイムの生成) | — | **保留**(§6) |

### 3.3 止めずに動かし続けるもの

- アセット(Resource)の非同期ロードと登録(`ResourceManager::PumpLoads`)。テクスチャ・メッシュの差し込みで見た目が変わることはある。
- エディタとの同期(SceneSync は編集用ワールドだけを触る)、エディタ用サブシステム、プレビュー窓、サムネイル。
- 描画そのもの・TAA・自動露出(実時間)・コンソール・ImGui・統計表示。
- PlaySession のコマンド受け付け(Pause/Resume/Step/Stop)。
- ホットリロードの**変更検知**(適用は §4)。

## 4. ホットリロード

- ホットリロードの適用(`ReloadGameAssembly`)は、候補アセンブリのロード・型登録(ユーザーアセンブリの static コンストラクタや登録コードが走り得る)と、インスタンスの作り直し(ユーザーのコンストラクタ・`OnRemovingFromWorld`・`OnAddedToWorld`・`OnBeginSimulation`・`OnSimulate` の開始)を含む。**全体をユーザーコードの実行として扱う。**
- 止まったフレームでは適用しない。要求(`_reloadRequestedAtMs`)は保持し、エディタへ「Pause 中のためホットリロードを保留しています(再開/Step で適用)」と通知する。
- 次の進めるフレームの**先頭**(入力・継続の再開より前)で適用する。Step で適用した場合、そのフレームは「リロード適用 → 通常の 1 刻み」になる(直したコードを 1 刻みで確かめられる)。
- edit 中(Play していない)のリロードは今までどおり即時。

## 5. 予約 Pause が効く時点(準備完了の瞬間)

準備完了は 2 か所で起きる(どちらも C# の Update の途中 = ZnTask の継続の中):

- 起動: `GameSession.MarkReady` → `SetGameplayOpen(true)` → `ScriptHost.OnGameplayReady()`(保留していた `OnSimulate` を**その場で同期的に**開始)→ `Ready` イベント(購読者 = ユーザーコード)
- World 切り替え: `BeginWorldAsync` 内の `SetGameplayOpen(true)` → 呼び出し元の `await` が**同期的に再開**(ユーザーコード)

予約 Pause 中にここへ来たら、**門が開いた時点で実効 Pause に切り替わり、以後そのフレームでは何も進めない**:

1. `SetGameplayOpen(true)` でネイティブの門が開く。以後、ネイティブの消費者は実効 Pause と判定する(同じフレームの物理の固定ステップ = Update 位相の priority 100 もここで止まる)。
2. C# は同じ呼び出しの中で停止フラグ(`ScriptHost.Halted`)を立てる。
3. `OnGameplayReady`: 実効 Pause なら `OnSimulate` を**開始しない**。`_pendingSimulation` に残す。
4. `Ready` イベントの発火も保留する。
5. ZnTask の完了による待ち手の再開(§3.1 最終行)は保留キューへ積む。World 切り替えを待っていた呼び出し元は、ここで止まる。
6. 実行中の `ZnTaskScheduler.Pump` は、いま再開している継続が戻った時点で打ち切る。まだ処理していない継続は**順序を保ったまま**保留へ戻す。
7. `UpdateExport` は Pump の後で停止フラグを見て、固定ステップと `DispatchPhase(Update)` を飛ばす。同じフレームの `LateUpdateExport` も止める。

最初の進めるフレーム(Resume または Step)では、次の順で再開する。準備完了の瞬間に本来走るはずだった順序を保つ:

1. 保留したホットリロードの適用(§4)
2. `Input.BeginFrame` → `PumpPending` → `GameSession.Pump`
3. 保留した `OnSimulate` の開始 → 保留した `Ready` の発火
4. 保留した待ち手の再開 → ZnTask の Update 位相
5. 固定ステップ → `DispatchPhase(Update)`

予約中(門が閉じている間)はゲームを止めない。これは「準備中の World はまだ始まっていない」ことによる。World 切り替え中は、切り替え前から動いているスクリプトの Update も予約中は走り続ける。これは既知の制約として受け入れ、エディタは「Pause 予約中(準備完了で停止)」と表示する。

構成の無い World(GameSession が門を閉じない)では、門は最初から開いているので、Pause 要求は即時に実効になる。

## 6. Pause 前に始まった処理が Pause 中に完了した場合

| 処理 | Pause 中に起きること | 再開時 |
|---|---|---|
| アセットロード(`LoadAsync` / `ScriptDataRef.LoadAsync` / `ZLoadRequest`) | ネイティブのロードは進み、`IsComplete` は true になり得る。コールバック(`OnCompleted`)と待ち手(`WaitUntil` として登録済み)は**呼ばない** | 進めるフレームの通常の順序(§5 の 2 と 4)で呼ぶ。Step 1 回で複数の完了がまとめて再開し得る |
| 起動準備(`StartupAsync`) | 門が閉じているので Pause は予約のまま。準備は進む | 準備完了の瞬間に §5 で止まる |
| World 切り替え(`BeginWorldAsync`) | 開始時に門が閉じる → 実効 Pause だったものは予約に戻る。切り替えは進む | 門が開いた瞬間に §5 で止まる。待っていた呼び出し元は保留され、進めるフレームで再開する |
| ストリーミング(World Partition のセル読み込み・破棄) | **要求の判定を止める**(Eject のカメラで飛び回っても読み込み・破棄が起きない)。要求済みのセルのデータ読み込みは進むが、ゲームワールドへの適用(エンティティの生成・破棄 → スクリプトの attach/detach)は保留 | 進めるフレームで適用する |
| ランタイムの生成(Prefab の Spawn 等) | 呼び出し元がゲームのコードなので、止まったフレームでは新たに起きない | — |

**確認結果(2026-09-26)**: 実行時のストリーミング(セルの読み込み・破棄)はまだ無い(World Partition はエディタ側のセル設定・表示のみ)。段階 1 で保留する対象は無い。**ストリーミングを実装するときは、この行の規則(止まったフレームでは判定を止め、ゲームワールドへの適用を保留する)を守る。**

## 7. 描画時刻の基準

### 7.1 現状の問題(コードで確認済み)

- エフェクト(`EffectFeature`)と海(`OceanSimulation`)は **RenderScene 単位**で、雲(`VolumetricCloudsPass`)は**ビューポートのパイプライン単位**。どれも「描画時刻の差」から dt を自前で計算している(エフェクトは 0〜0.1 秒へ丸める、海は負や 0.5 秒超を「時間が飛んだ」として扱う、雲は 0〜0.1 秒へ丸める)。
- ビューポートの時刻は `EngineLoop` の実時間の累計を全ビューポートへ一律に配っている(`ViewportContext::SetTimeSeconds`)。
- このまま時刻の出どころだけを差し替えると、Play 開始・終了・再開始や、ビューポートが映すシーンの切り替えで、差分が負になったり急に大きくなったりする。

### 7.2 決めること

**原則: 描画の時刻と差分はシーン(= World)が持つ。ビューポートや描画処理は、時刻の差から dt を計算しない。**

時計の全体構造(実時間・ゲーム時間・UI 時間・ワールド時間・時間グループ・環境時計)と、マテリアルの Time ノードをオブジェクトごとの時計で動かす仕組みは [GameTime.md](GameTime.md) で定義する。本節の `sceneTime` / `sceneDelta` は、その時計表のうちワールド時間(環境の現象は環境時計)の行に当たる。

- World ごとに、フレームの同期点で `sceneTime`(double・単調非減少)と `sceneDelta`(float)を確定し、その World の RenderScene へ渡す。
  - GameWorld: `sceneTime = 基準 + ゲームの経過時間`。**基準は EnterPlay 時点の編集用ワールドの sceneTime**(Play 開始で値が巻き戻らない。マテリアル Time 等の見た目が連続する)。`sceneDelta` = ワールド時間の delta(止まったフレームは 0、Step はワールド倍率 × Step 幅)。
  - 編集用ワールド・プレビューのシーン: 実時間。`sceneDelta = clamp(実時間の dt, 0, 0.1)`。
- ビューポートの時刻は、そのビューポートが映しているシーンの `sceneTime` にする(全ビューポート一律をやめる)。
- dt を使う描画処理は `sceneDelta` を使う: エフェクトのシミュレーション(`effect.FixedDeltaTime` の上書きは残す)、海の位相と泡、雲の天候。海の「時間が飛んだ」検出は保険として残す。
- 時刻そのものを使う処理(マテリアル Time・風・フォグ・雲の模様)は `sceneTime` を読む。
- 動きベクトル用の「前フレームの時刻」は、シミュレーションの前時刻(`time - delta`)ではなく、**そのビューの履歴画像を描いたときの時刻**をビューごとに持って使う(GameTime.md §4.2)。Pause 直後の最初の描画では、前回描いた時刻から止まった時刻までの動きが正しく出る。
- 時計は巻き戻さず double で積算し続ける。GPU への表し方は用途ごとに決める(周期が分かるものは CPU の double で剰余を取る。GameTime.md §4.3)。

### 7.3 各場面での振る舞い

| 場面 | 振る舞い |
|---|---|
| Play 開始 | GameWorld と RenderScene は新しく作られる = シーン単位の状態は初期状態から始まる。メインビューポートはシーンの差し替えでテンポラル履歴を無効化する(既存の `SetScene`)。差分をビューポート側で計算しないので、切り替えで負や急増は生じない |
| Play 終了 | メインビューポートは編集用ワールドのシーンへ戻る。編集用ワールドの sceneTime は Play 中も実時間で進んでいる |
| 再開始(Stop → Play) | 新しい GameWorld。基準をその時点で取り直す |
| 描画されなかったフレーム(ビューポートが隠れている等) | シーンは未消費の `sceneDelta` を貯め、次にシミュレーションしたときにまとめて使う。**上限 0.1 秒**(今の丸めと同じ結果。取り戻しはしない)。止まったフレームは 0 を足すだけ |
| シーンの切り替え(ペインの開閉・分割・表示先の変更) | ビューポートは差分を持たないので影響しない |

保証: `sceneDelta ∈ [0, 0.1]`(Step 幅が 0.1 を超える設定のときはその値)、`sceneTime` はシーンごとに単調非減少。異なるシーン(時計)の間で差を取る経路を作らない。

## 8. Step の定義

**定義: 1 Step = ゲームの 1 フレーム。そのフレームは「ゲーム時間」を Step 幅だけ進め、その下の時計(UI・ワールド・時間グループ)は、それぞれの倍率に従って進む**([GameTime.md](GameTime.md) §1)。

- Step のフレームでは、Update・LateUpdate・描画がそれぞれ 1 回ずつ走る(倍率 0 で凍結中のグループは除く。GameTime.md §2.1)。
- **Step 幅**: 既定は物理設定の `fixedDeltaSeconds`(`WorldPhysicsAttachment::Settings`。ゲーム時計は値を持たず、そこから読む)。切り替えで「直前の実行時の dt(実フレーム時間)」も選べる。後者は「フレームレートが低いときだけ起きる」種類の不具合を実行時と同じ条件で追うためのもの。
  - 「直前の dt」= **最後の通常実行フレーム(Pause していないフレーム)で採用した dt**。Pause 中・Step のフレームでは更新しない。Step のフレームの実時間で更新すると、ボタンを押す間隔が次の Step 幅に混ざるため。
  - 実行履歴が無い場合(Play 開始直後から予約 Pause で止まり、まだ通常実行のフレームが無い): 既定の Step 幅(固定刻み)を使う。
  - 直前が大きな処理落ちだった場合: 上限で打ち切る。上限は、物理が 1 フレームで進められる最大量(固定刻み × 1 フレームあたりの最大ステップ数)。これを超える dt は通常の実行でも物理側で切り捨てられるため、それ以上を渡しても実行時の再現にならない。
- 物理は特別扱いしない。ワールド時間の delta を普段どおり繰り越し時間(accumulator)に足し、固定ステップを 0 回以上進める。
  - **物理がちょうど 1 回進むのは、Step 幅 = 固定刻み かつ ワールド倍率 = 1 のときに限る。** 条件: フレームの終わりで常に `0 ≤ 繰り越し時間 < 固定刻み`(上限回数で打ち切ったときは 0 に戻す = 既存の実装)。この不変条件の下で、固定刻みちょうどを足すと 1 回だけ進む。テストで固定する。
  - ワールド倍率が 0.5 なら 2 Step に 1 回、0 なら進まない。**Step は演出の時間停止・ヒットストップを勝手に解除しない。** 演出中のゲームの挙動を、そのまま 1 コマずつ確かめられる。
  - C# の `[Update(FixedStep)]` は、今と同じく物理の 1 ステップの直前に 1 回呼ばれる(`_onPreStep`)。
- 物理を持たない World: C# ホストの `FixedDeltaSeconds` を使う。2 つの正本が並ぶのは既存の状態で、一本化は §13。
- Pause を解除した最初のフレームの dt は実時間の dt(Pause していた時間は含めない)。
- 保証は「ゲーム時間が毎回同じ量だけ進む」まで(§0)。

## 9. 入力

- **止まったフレーム**: ゲーム用の入力評価(ネイティブの `PlayerInput::Tick` と C# の `Input.BeginFrame`)を行わない。押した瞬間の判定に使う前回状態は、どちらも「最後に進めたフレーム」の値のまま残る。
- **フレームごとの量**(マウス移動・ホイール): `KeyboardMouseBridge::EndFrame` を毎フレーム回して捨てる。Pause 中の移動量を貯めると、再開した瞬間にゲームのカメラが飛ぶため。
- **進めるフレーム(Step を含む)**: 「最後に進めたフレーム」と「今」のデバイス状態の差で判定する。
  - Pause 中に押し始めたキーは、そのフレームで「押した」と判定される。
  - 押しっぱなしのキーは押している扱い。
  - Pause 中に離したキーは「離した」と判定される。
  - 長押し(Hold)の経過時間は、そのフレームの dt(Step ならそのグループの時計で Step 幅 × 倍率)だけ進む。
- **失われるもの(仕様)**: Pause 中に押して離した短い入力。Step の間隔より短い操作は Step では再現できない。
- Eject 中の自由カメラ・ギズモ・コンソールはエディタ側の入力なので影響しない。

## 10. 操作とエディタ

- ランタイムのコンソールコマンド: `play.pause` / `play.resume` / `play.step [n]`。受け付けは `play` / `stop` と同じく次のフレームの FrameBegin で反映する。Pause していないときの `play.step` は、Pause してから 1 Step 進める。
- 状態はランタイムが真実。エディタへは状態通知(Play 中か・Pause 要求・実効か予約か・保留中のリロードの有無)を送り、エディタはそれを写す。
- シェルフの ▶/■ の右に ⏸(Pause/Resume)と ⏭(Step)を置く。Play 中だけ押せる。予約中は ⏸ を「予約中」の見た目にする。
- キー割り当ては Pause キー(Pause/Resume)と、Pause 中の F10(Step)を候補にする(キーマップのコマンドとして登録)。

## 11. 変更箇所(見積もり)

- ネイティブ(10〜12 ファイル): `WorldGameClock`(新規)、EngineLoop(dt の配布・シーン時計・ビューポート時刻)、PlaySessionSubsystem(コマンド)、WorldPhysicsAttachment(ワールド時間での判定・繰り越し時間の不変条件のテスト)、WorldAnimationAttachment、GameViewportClient、UiSystem、入力(PlayerInput の呼び出し側)、ScriptHost.cpp(FrameContext・interop 版)、EffectFeature・OceanSimulation・VolumetricCloudsPass(`sceneDelta`)、RenderScene(時刻の受け取り)、World Partition の適用保留(§6 の要確認次第)
- C#(4〜5 ファイル): ScriptHost.cs(入口の組み替え・停止フラグ・保留キュー)、ZnTask.cs(Pump の打ち切りと保留・完了時の再開の保留)、GameSession.cs(`Ready` の保留)、Input.cs、FrameContext の定義
- エディタ(4 ファイル): PlayModeService、MainWindowViewModel、MainWindow.axaml、キーマップの登録
- 状態通知のメッセージ(EditorLinkMessages.h)

## 12. テスト計画

- ネイティブ(EngineTests / PhysicsTests)
  - GameDelta: 止まったフレームは 0、Step は Step 幅、解除後は実時間。
  - 物理: Pause 中に N フレーム回しても位置と繰り越し時間が変わらない。Step 幅 = 固定刻み・ワールド倍率 1 なら、Step 1 回で固定ステップがちょうど 1 回(繰り越し時間が残っていても)。ワールド倍率 0(ヒットストップ中)なら Step しても進まない。
  - 予約: 門が閉じている間は止まらず、門が開いたフレームで物理が進まない。
- C#(ScriptingTests)
  - 止まったフレームで `[Update]`(Update / PreRender / FixedStep の各位相)/ ZnTask の再開 / ロード完了コールバックが 0 回。Delay の残り時間が減らない。
  - 準備完了の瞬間(予約あり): `OnSimulate` の開始・`Ready`・World 切り替えの待ち手・同じフレームの Update が走らない。最初の進めるフレームで §5 の順序で走る。
  - Pause 中に完了したロードの待ち手が、Step で 1 回だけ再開する。
  - Pause 中の attach で、ユーザーのコンストラクタが呼ばれない。進めるフレームで呼ばれる。
  - ホットリロード: Pause 中は適用されず、Step の先頭で適用される。
  - 入力: Pause 中に押したキーが Step で「押した」になる。Pause 中のマウス移動量が再開時に届かない。
- 描画(RendererTests)
  - シーン時計: Play 開始・終了・再開始・シーン切り替えで `sceneDelta` が [0, 0.1] に収まり、`sceneTime` が減らない。
  - エフェクト: 止まったフレームでシミュレーションが進まず、Step で 1 回進む(`effect.simulate` / `dump` の仕組みを使う)。
- 実機: Play → ⏸ → ⏭ で、キャラクター・エフェクト・海・雲・カメラのブレンドが 1 コマずつ進むこと。Pause 中に Eject して飛び回っても、ストリーミングの読み込み・破棄が起きないこと。

## 13. 未決事項・後回し

- 時間倍率(スローモーション・ヒットストップ・時間停止系の技)は [GameTime.md](GameTime.md) の時計の階層で扱う。デバッグ用 Pause は「ゲーム時間」だけを止め、演出の倍率とは独立。
- Play を Pause 状態で開始するオプション。
- 固定刻み幅の正本の一本化(物理設定と C# ホストの `FixedDeltaSeconds`)。
- 予約中(World 切り替え中)も既存スクリプトを止めるか。止めるには、継続を「起動用」と「ゲーム用」に分ける仕組みが要る。持ち主(Owner)では分けられないことを確認済み(準備の `OnPrepareAsync` とリスポーンの `Delay` が同じ `_worldOwner`、ロード待ちも `WaitUntil`)。
- Play 中のアウトライナ同期(実況表示)は別設計として扱う。Pause と組み合わせる前提。

## 14. 実装(段階 1・2026-09-26)

| 項目 | 実装 |
|---|---|
| ゲーム時計 | `ZnEngine/Gameplay/WorldGameClock.h`(GameWorld だけが持つ。EnterPlay で登録し、固定刻み = 物理設定・時刻の基準 = 編集用ワールドの時刻)。`IsGameAdvancing` / `WorldDeltaSeconds` / `UiDeltaSeconds` が時計の無い World では実時間を返す |
| コマンド | `play.pause` / `play.resume` / `play.togglepause` / `play.step [n]` / `play.stepmode fixed\|last`(EngineLoop.cpp。FrameBegin の後・時計の BeginFrame の直前に反映) |
| フレームの順序 | FrameBegin → コマンド反映 → `BeginFrame` → 入力(止まったフレームは評価しない。`EndFrame` は毎フレーム)→ ゲーム UI の入力 → Update(C# → 物理)→ LateUpdate(カメラ)→ `EndSimulation` → 状態通知 → ビューポートの時刻(映しているシーンの時計) |
| 物理・アニメ・カメラ・ゲーム UI | `WorldDeltaSeconds` / `UiDeltaSeconds`(止まったフレームは 0。準備完了の瞬間も同じフレームから 0) |
| C# | FrameContext に `Advancing` / `PauseRequested`(interop v30)。`ScriptHost.Halted`・`HaltIfPauseRequested`(`GameSession.SetGameplayOpen(true)` が呼ぶ)・`RunDeferredStarts`(attach の生成 → OnSimulate → Ready)・`ZnTaskScheduler.Pump` の打ち切り・`InvokeOrDeferContinuation`(async 完了時の再開の保留。停止では実行せず捨てる) |
| 描画 | ビューの時刻 = そのシーンの時計(GameWorld は環境時計)。雲の周期の剰余を double で取り、履歴の世代が変わったら差を取らない。植生の風の前時刻はビューごと(`ViewportHistory::foliageWind`) |
| エディタ | `PlayStateMsg`(ランタイム → エディタ。変化時のみ)。シェルフの ⏸ / ⏭、キーは Pause / F10(ランタイム側のショートカットにも同じ割り当て)。**`playing` も写す**(`PlayModeService.IsPlaying`): Play の真実はランタイムの `PlaySessionSubsystem` で、ゲームビューポートの Escape(Stop)・console の `play` / `stop`・`--play` はランタイム側だけで状態が変わるので、エディタの ▶/■ はこの通知を鏡にする(2026-10-27 まで Pause しか写しておらず Escape 後にボタンが戻らなかった)。キーをエディタへ転送して編集側で止める形は採らない(スタンドアロン・ヘッドレスでも Escape が効く必要がある = 決定の場所はランタイム 1 つ) |
| テスト | EngineTests `WorldGameClockTest`(5)、PhysicsTests `DebugPauseHoldsAndStepAdvancesExactlyOneFixedStep`、ScriptingTests `ReservedPauseStopsAtReadyAndStepResumes` / `PauseHoldsContinuationsAndWorldSwitchCompletesIntoPause` |

未実装・未検証: エディタ側の受信(`PlayStateMsg` → ボタン表示)の自動テスト、ホットリロード保留の自動テスト、植生の風の前時刻の描画テスト(2 ビュー)、実機での目視確認。