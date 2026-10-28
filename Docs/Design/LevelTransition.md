# レベル遷移(Play 中に別のレベルへ移る)

作成: 2026-10-02。状態: **設計(未実装)**。
関連: `GameFramework.md`(GameSession・Experience・門。§9 / §11 で「レベル移動は別設計」としていたもの)・`PlayPause.md`(門と予約 Pause)・
`ZnTask.md`(スコープの木)・`EntityReference.md`(ハンドルの寿命)・`GameVerificationLoop.md`(tick・ハッシュ・PlayTest)・
`WorldPartition.md`(セルの出し入れ・資源の解放)・`SaveGame.md`・`UiFramework.md`・`StandaloneLevelLaunch.md`・`RuntimeTargets.md`。

## 0. 結論

1. **遷移は非同期の要求だけ**。同期でレベルを開く API は作らない。
2. **持ち越すのは物体ではなく状態**。遷移で World の物体は全て消え、新しいレベルの物体はセッションの状態から作り直す。
   レベルの外に置く層(セッション)はレベルのファイルに置けない。
3. **遷移ごとに game World を作り直す**。Entity ハンドルは World をまたいで解決しない(古いハンドルは必ず失敗する)。
4. **先に読み、読めてから切り替える**。遷移先の資産の閉包を読み終えてから古い World を畳む。読めなければ遷移を取り消し、今のレベルに残る。
5. **ロード画面と暗転はセッションの層**(World より長い寿命)。PIE でもスタンドアロンと同じ経路で出る。
6. **遷移は全部 UE の seamless travel 相当**。接続・プレイヤー・UI・プレイテストはセッションの層にあり、遷移で作り直さない。中継マップは要らない。

## 1. 他エンジンの事例

| 事例 | 何が起きるか | 原因 | Zen での扱い |
|---|---|---|---|
| UE `OpenLevel` | ゲームスレッドで同期に読み込み、終わるまで止まる。非 seamless の遷移は「ブロックする呼び出し」 | 古い World を捨ててから新しい World を同じスレッドで組み立てる | 同期の API を作らない。資産は非同期で先に読む(§4) |
| UE のロード画面 | ビューポートに足した UI は Controller に属し、遷移で壊れる。ゲームスレッドが止まるので別スレッド(MoviePlayer)か GameInstance の層の仕組みが要る。PIE では出ない構成がある | UI の寿命がレベルに結び付き、さらにロード中に描画が止まる | ロード画面はセッションの層。資産の読み込み中も描画は回る(§5) |
| UE の seamless travel | 中継マップが必要(新旧 2 つの巨大なマップを同時に持たないため)。持ち越す Actor の扱いを誤ると操作できなくなる。PIE では長く無効だった(5.1 から CVar で有効) | 持ち越すものを「レベルの物体(Actor)」のまま特別扱いしている | 持ち越すのは状態だけ(§3)。新旧で同時に持つのは**資産だけ**で、物体は持たない = 中継マップは要らない |
| UE のネットワーク | 非 seamless の遷移ではクライアントが一度切断して再接続する。初回の読み込み・初回の接続・試合の終了では非 seamless が必須 | 遷移のたびに接続とプレイヤーの層を作り直す | 接続とプレイヤーはセッションの層(§8)。遷移で作り直さない |
| Unity `DontDestroyOnLoad` | シーンへ戻るたびに持ち越した物体が重複する。印を外す API が無い。加算ロードしたシーンが、他からの参照で解放されない | 持ち越す物体を、シーンのファイルの中にも置いている | セッションの層はレベルのファイルに置けない(§3)。重複が構造上起きない |

出典: [UE: Travelling in Multiplayer](https://dev.epicgames.com/documentation/en-us/unreal-engine/travelling-in-multiplayer-in-unreal-engine)、
[Loading Screens in Unreal Engine](https://thegabmeister.com/p/loading-screens-unreal/)、
[UE フォーラム: PIE の seamless travel](https://forums.unrealengine.com/t/seamless-travel-with-play-in-editor/394250)、
[UE フォーラム: 持ち越す Actor](https://forums.unrealengine.com/t/how-to-persist-actors-via-seamless-travel-correctly/462546)、
[Unity: DontDestroyOnLoad の重複](https://discussions.unity.com/t/objects-being-duplicated-with-dontdestroyonload/39196)、
[Unity: 持ち越しの設計](https://discussions.unity.com/t/what-is-the-best-way-to-handle-persistence-in-scene-transitions/948238)。
UE のエンジンのコードは読んでいない(公開文書とフォーラムの記述まで)。

## 2. 現状(2026-10-02 調査)

Play 中にレベルを替える処理は無い。部品はある。

| 部品 | 状態 |
|---|---|
| `GameSession`(C#) | Play の開始から停止まで。「World をまたいで続く」と定義済み。`EndWorld` / `BeginWorldAsync` で GameRules・操作権・World のタスクを作り直す(同じ native World の中での疑似テストのみ) |
| `GameSession.GetState<T>` | World をまたいで持ち越す状態の置き場(`GameFramework.md` §5) |
| `WorldGameplayGate` | 準備が整うまでゲームプレイを止める門 |
| `WorldContext` | EditorWorld(常に 1 つ)と GameWorld(Play 中だけ)。`CreateGameWorld` / `DestroyGameWorld` は EngineLoop 専用 |
| `EngineLoop::EnterPlay` / `ExitPlay` | World の生成と破棄を **Play の開始と停止に一体で**行う |
| `ScreenFade`、`UiSystem` | EngineLoop の寿命(World より長い) |
| `ResourceManager::Load` | 非同期の閉包の読み込み。ただし**正本を解放する API が無い** |
| `SpawnLevel` | 同期で World の中に展開する。部分的な失敗を巻き戻さない |

### 2.1 先に直す必要があるもの(調査で見つかった)

| 問題 | 根拠(コードを読んで確認) | 影響 |
|---|---|---|
| ~~Play 中に game World へ spawn したスクリプトは、cook した値を失う~~ **修正済(2026-10-02)** | 値を C# へ渡す役目が「Sink が World に登録されているか」に依存し、Play 用の World には Sink が無かった。バッチ(値が入るまで初期化を待つ)も同じく届かず、値の無いまま初期化が走っていた | §2.2 |
| スタンドアロンで Play 開始の処理が走らない可能性 | C# の `_playing` の初期値が `true`(`ScriptHost.cs`)で、`SetPlayModeExport(1)` は同じ値なら即座に戻る | Play 開始時の seed のリセット・時計のリセット・`GameSession.OnPlayStarted` が EnterPlay の時点で走らない可能性。**実機では未確認** |
| `ZnTask.md` の「WorldScope」と `GameSession` の World スコープの名前の衝突 | 前者はプレイのセッション、後者は World ごと | §3.2 で名前を決める |
| `SaveGame.md` の例が World ごとの GameRules を保存の参加者にしている | `GameFramework.md` §5 は進行をセッションに置く | 遷移で保存の参加者が消える。例を直す |

### 2.2 スクリプトの値の運び方(2026-10-02 修正)

**値はアンカーが運ぶ**(UE・Unity と同じく、値はデータと一緒に運ぶ。値を届ける別の部品に依存しない)。

| 項目 | 内容 |
|---|---|
| 値のありか | `ScriptComponent`(アンカー)が作った時点の値(cook / 編集の ZTFS v2 blob)を持つ(`SetFields` / `GetFields`)。実行中に変わった値は C# が持ち、アンカーへは書き戻さない |
| 届け方 | World の通知だけ: アンカーの追加(`OnComponentAdded`。新しいアンカーは値を入れてから追加する)と値の置き換え(`OnScriptValuesChanged` = `World::NotifyScriptValuesChanged`)。取り付けのバッチも World の通知(`World::BeginAttachBatch` / `EndAttachBatch` → `OnAttachBatchBegin` / `End`) |
| C# へ渡す関数 | `ScriptHost.cpp` の `DeliverScript` の 1 つだけ。編集世界の Sink も Play 用の World の購読も、これを呼ぶ |
| 入口 | 作る = `Entity::CreateComponent(ComponentClass::Script(型名))`、値 = `ReadComponentValues`(SceneSync・cooked の spawn・レベルの展開・World の複製が全て通る。EntityCreationAndValues.md)。Sink の `OnScriptAttached` はテストとツール用の直接 attach で、これらの経路は使わない |
| 意図した既定値 | 値の無いアンカー(コードからの AddScript)は既定値で作られる。区別はアンカーに値があるかで決まるので、別の検査は置かない |
| 回帰テスト | `ScriptHostTest`: 編集世界への spawn / Play の開始時の移送 / Play 中の spawn の 3 経路で cook した値が効く。レベル遷移の後は遷移の実装時に足す。EngineTests / EditorRuntimeTests の記録用 Sink は World を購読し、組み立て経路が直接 attach を使わないことも検査する。ScriptingTests のビルド前に ZenManaged / Zen.StateMachine をテスト専用の場所(`<テスト exe の場所>/managed-tests`)へ `dotnet build` で作り(`ScriptingTests.sharpmake.cs`)、テストは DLL が無い・初期化できないときは SKIP せず失敗する(リポジトリに無いサンプルの Game.dll と、配布用の自己完結版を使うテストだけは SKIP のまま) |

## 3. 寿命の層

### 3.1 3 つの層

| 層 | 寿命 | 持つもの |
|---|---|---|
| **プロセス** | 起動から終了 | `ResourceManager`(正本)・描画の共有資源(`RenderMeshSystem` 等)・`UiSystem`・`ScreenFade`・`PlayerInputRegistry`・ユーザー設定 |
| **セッション** | Play の開始から停止(`game.reset` で作り直す) | `GameSession`・参加者(プレイヤー)・`GetState<T>`・セッションの tick・乱数の根・UI の画面スタック・ロード画面・プレイテストのスコープ・(将来)ネットワークの接続 |
| **World** | 1 つのレベルの間 | Entity・コンポーネント・World のサブシステム(描画・物理・アニメ・入力の結線・カメラ・地形)・GameRules・操作権・World の ZnTask |

### 3.2 ZnTask のスコープ

`TaskScope.Root` の下を 2 段にする。

```text
Root(プロセス)
└─ Session(Play の開始から停止。game.reset で取り消して作り直す)
   ├─ GameSession のタスク・プレイテスト・ロード画面の進行
   └─ World(1 つのレベル。遷移で取り消す)
      └─ コンポーネントのスコープ・GameRules・World のタスク
```

- 今は全てが `Root` の子で、Play の停止で `CancelAll` する。これを「Play の停止 = Session の取り消し」「遷移 = World の取り消し」に分ける。
- 名前: `ZnTask.md` の「WorldScope(プレイのセッション)」は **Session** に改める。`World` は 1 つのレベルの意味に限る。
- コンポーネントのスコープは World の子にする(今は `Root.CreateChild`)。遷移でコンポーネントのタスクが必ず止まる。

### 3.3 セッションの層は物体を持たない

- セッションの層に Entity を置かない。**レベルのファイルにセッションの物は書けない**(`DontDestroyOnLoad` に当たる印を作らない)。
- プレイヤーの体(Pawn)も World の物。遷移後に、新しいレベルの開始地点へ、セッションの状態(体力・持ち物)から作り直す。
  これは既に `GameFramework.md` の「参加者はセッション・体は World」の形。
- セッションの状態は値(C# の型。`GetState<T>`)で持ち、Entity ハンドルを中に持たない(持っても遷移で必ず失効する。§6)。

## 4. 遷移の手順

### 4.1 状態

```text
Requested → Preloading → FadingOut → TearingDown → Spawning → Preparing → Opening → Done
                ↓ 失敗
             Aborted(今のレベルに残る)
```

| 段 | 中身 | 古い World | ゲームの時刻 |
|---|---|---|---|
| Requested | 同期点で要求を受ける。同時に 1 本(2 本目は失敗)。保存は禁止(`SaveGame.md` の「World の切り替え中」) | 動いている | 進む |
| Preloading | 遷移先のレベルの**資産の閉包**を非同期で読む(`ResourceManager::Load`)。PIE なら先に cook を確かめる(§7) | 動いている(既定)。ゲームが望めば門を閉じて止める | 進む(既定) |
| FadingOut | 暗転・ロード画面を出す(セッションの層)。実行状態を **Transitioning** にする(§4.5) | 止める(Transitioning) | 止める |
| TearingDown | 古い World を**バリア**で畳む: World の ZnTask を取り消す → スクリプトの detach → サブシステムの `EndPlay` / `Deinitialize` → 描画フレームの完了を待つ → World を破棄 → 古いレベルだけが使っていた資産を解放(§4.3) | 消える | 止める |
| Spawning | 新しい game World を作り(`PopulatePlayWorld` と同じ順: サブシステムの登録と初期化 → 展開)、cook 済みのレベルを展開する。スクリプトの値を持って attach する(§2.1 の修正が前提) | — | 止める |
| Preparing | `GameSession.BeginWorldAsync`(GameRules・参加者の体・`OnPrepareAsync`)。新しいカメラで `PrefetchView` → `TextureResidencyGate`。**門は開けない**(開けるのは遷移の担い手だけ。§4.5) | — | 止める |
| Opening | 遷移の担い手が Transitioning を解き、門を開ける → `FadeIn`。ここでゲームの時計とセッションの tick が再び進む | — | 進む |

- Preloading を TearingDown より前に置くのは、**読めないと分かった時点で今のレベルに残れる**ようにするため。古い World を先に畳むと、失敗したときにプレイヤーを置く場所が無い。
- 新旧で同時に持つのは**資産だけ**。Entity と World は同時に 2 つ持たない。UE の中継マップは不要。
- ただし「資産だけ」には **GPU の資源も含まれうる**: ロード済みのテクスチャに使われ方の宣言(全 mip)があると、描画の結線より前に
  GPU 実体の作成と全 mip の常駐要求が出る(`RenderSceneBinder` → `RenderResourceBridge::PrepareDeclaredTexture`)。
  重なりの見積もりは CPU・GPU・転送用のメモリを合わせて行い、Preloading では遷移先の GPU 資源の作成を保留する(読み込むのは CPU の正本まで)。
- 資産の重なりが予算を超える場合: 共通の資産は既に 1 つしか持たない(`ResourceManager` は読み込み済みを読み直さない)ので、
  「共通しない資産だけ読む」は削減にならない。選べるのは 2 つだけで、どちらにするかを**古い World を畳む前に**決める。
  判定の入力は、遷移先の閉包について cook が記録した見積もり(`VideoMemoryBudget.md` §9.4)と、今の常駐量(同 §9.2 の台帳)。

  | 手順 | 内容 | 失敗したとき |
  |---|---|---|
  | 拒否 | 遷移を `Aborted`(理由 `overBudget`)にして今のレベルに残る(既定) | 今のレベルに残る |
  | 先に畳む | 暗転 → 古い World を畳んで資産を解放してから読む | **今のレベルへは戻れない**。読めなければ `Faulted`(§4.4)。ゲームが明示して選んだときだけ |

### 4.2 同期で止まる区間

- Preloading は非同期で、ゲームと描画は止まらない。
- TearingDown と Spawning は今の実装では**ゲームスレッドで同期**(`SpawnLevel` は同期、`DestroyGameWorld` も同期)。
  止まるのはロード画面のアニメーションだけではない: **OS のメッセージ処理(`UiApplication` の Tick)・入力・終了の操作・Present** も
  その間は回らない。Windows は未処理のメッセージが約 5 秒残るとウィンドウを「応答なし」と判定する
  ([Microsoft: Preventing Hangs](https://learn.microsoft.com/en-us/previous-versions/windows/win32/win7appqual/preventing-hangs-in-windows-applications))。
  なお CPU が止まって Present しないこと自体は GPU の TDR の条件ではない(TDR は GPU の処理が終わらない場合)。

**v1 の受け入れ条件(上限を先に決める)**

| 項目 | 内容 |
|---|---|
| 測る量 | **Requested から、Opening の後の最初の通常のフレームまでの、全ての Present の間隔**の最大値。ロード画面を出す前の段(Preloading での PSO の準備など)も含める |
| 上限 | **暫定の上限 200 ms**(応答なし判定の 5 秒より十分小さい値として置く。実測した値ではない)。対象機・目標レベルの規模・測る条件とともに W0 の計測で確定する |
| 測る条件 | 目標の最大レベル規模・大量の個体・重いスクリプトの初期化・キャッシュが冷えた状態(初回の PSO 生成を含む) |
| 上限を超えたら | 分割を後回しにしない。超えた段を分割するまで出荷しない |
| 上限だけでは保証しないもの | 入力の取りこぼしと音の途切れ。時間の上限とは別に、遷移中の入力と音を確かめる試験を置く |

**粗い分割(v1 に入れる)**: フレームを返すのは**状態が一貫している点だけ**にする。途中まで組んだ World を、フレームをまたいで見せない。

| フレーム | 処理 | フレームを返す時点の状態 |
|---|---|---|
| 1 | TearingDown: 外からの新しい操作を止める(入力・コンソール・Operations)→ World の ZnTask の取り消し → スクリプトの detach(`OnEndSimulation` / `OnRemovingFromWorld`。**この間は旧 World を解決先に残す**)→ 解決先と参照を外す(下の「World の無いフレーム」)→ サブシステムの `EndPlay` / `Deinitialize` → World の破棄 | **game World が無い**(セッションは続いている) |
| 2 | Spawning: 新しい World の生成と展開・参照の解決・スクリプトの値の適用と**初期化(取り付けのバッチの終了)まで** = 今の `SpawnLevel` を 1 回で終える | 新しい World は完成しているが、描画の対象ではなく(ロード画面だけを描く)、ゲームのスクリプトは Transitioning で止まっている |
| 3〜 | 描画の結線(`FlushChangedEntities`)と GPU 資源の生成。Preparing | 同上 |

- フレーム 2 の中で `NotifyEntityReady` → 物理の結線(`WorldPhysicsAttachment::BindEntity`)も同期で走る。展開と初期化を 1 フレームに収めるので、
  途中の状態を他のフレームの処理(セッションのタスク・物理の照会・描画の同期)が観測することは無い。代わりに、フレーム 2 が最も長い区間になる。
  ここが上限を超えるなら、細かい分割で「途中の個体を誰が観測できるか」を決めてから切る(下)。
- 新しい World の描画の結線は毎フレームの同期点で進む(`RenderSceneBinder` は印を付け、`FlushChangedEntities` で結線)。Transitioning の間、
  メインのビューポートは新しい World のシーンを表示しない(ロード画面だけ)。表示に切り替えるのは Opening。
- **GPU 資源の生成と転送は、今は分割されない**: `GpuUploadManager` は要求の時点で領域の確保と全量のコピーを行い、`Flush` で全要求を一括で記録・提出する
  (`SetBudget` は将来の拡張の印だけ)。結線のループにも時間の予算は無い。フレーム 3 の停止が上限を超えるなら、結線・GPU 資源の作成・
  ステージングのコピーまで含めた予算の制御を v1 に追加する(提出だけを分けても、要求時の CPU の停止は短くならない)。

**World の無いフレーム(フレーム 1 の後)**: 「セッションは実行中で、game World が無い」を正規の状態として扱う。今の作りでは、game World が無いと
`WorldContext::Active()` が EditorWorld を返し、`IsPlaying()` が false になり、メインのビューポートは EditorWorld のシーンを描き、`GameViewportClient` は
保持した World を参照し続ける。

**順序**: 取り消しの処理(`TaskScope` の取り消しで同期に走るユーザーの処理)とスクリプトの終了コールバックは、旧 World の値を読んで後始末をする。
今の `ScriptHost::ExitPlay` も、それらを旧 World が解決先のまま実行してから購読と解決先を切り替えている。したがって:

1. **最初に**外からの新しい操作を止める: 入力の配送(下)・コンソール・Operations の World 操作。旧 World の解決先は**まだ残す**
2. World の ZnTask の取り消し・スクリプトの detach(旧 World を解決できる状態で後始末させる)
3. 後始末が終わってから、World を壊す前・フレームを返す前に:
   - `GameViewportClient` の World の参照を外す(`SetWorld(nullptr)`)
   - スクリプトの解決先(`ScriptHost` の active world)を「World 無し」にする。native API は World が無いと失敗を返す(EditorWorld へ落ちない)
   - 購読(`ScriptPlayWorldObserver` など)と、World を参照するグローバル(`g_consoleGameWorld` 等)を外す
4. `WorldContext` に「セッション中」を持たせ、World が無くても `IsPlaying()` は true、`Active()` は EditorWorld を返さない(描画はロード画面だけ)

**入力**: `PossessGameView(false)` は使わない。この関数は入力の配送先をエディタ側のビューポートへ切り替えて有効にする(`EngineLoop::PossessGameView`)ので、
PIE では遷移中のキー入力がエディタの操作(Delete で選択の削除など)として受け付けられうる。遷移中は:
- 入力の配送先を**ロード画面と終了の操作だけ**にする(ゲーム側の入力の所有を外し、エディタ側も有効にしない)
- Opening でゲーム側へ、Play の停止でエディタ側へ戻す
- Transitioning の止める対象に「エディタ側の入力の処理」を含める(§4.5)

**細かい分割(後で)**: 1 つの段が上限を超える場合に、段の中を予算で切る。`EntityLifecycle.md` の Attach 方式は「丸ごと組んで最後に 1 回
公開する」設計で、時間の分割の契約ではないので、分割の単位を別に決める必要がある:
組み立て・参照の解決・公開・初期化・描画の結線・破棄のそれぞれで、途中の個体を誰が観測できるか、取り消したときにどう撤去するか。
1 つの重いコールバック(スクリプトの初期化 1 個)や 1 つの PSO の生成はループの予算では中断できないので、
**PSO は遷移先の閉包から先に準備する**(cook で確定した PSO の集合を Preloading で温める。Preloading はゲームが動いている間なので、PSO の生成はワーカーで非同期に行うか、1 フレームの予算で区切る — 今の `MaterialShaderCache` はキャッシュに無い PSO を同期で作るので、ここは新しい実装になる。この段の停止も受け入れ条件の測る量に含まれる)・スクリプトの初期化には時間の上限を設けて超過を記録する。

**ロード画面を別スレッドで描く仕組み(UE の MoviePlayer に当たるもの)は作らない**。止まる区間を短くすれば、ロード画面以外
(メッセージ処理・入力・音)も一緒に解決するため。ただしこれは上の上限を満たせることが前提で、目標の規模で満たせないと
W0 の計測で分かった場合は、この判断を見直す。

### 4.3 資源の解放

- 遷移ごとに、古いレベルだけが使っていた資産を解放する。今は正本を解放する API が無いので、遷移を繰り返すと常駐量が増え続ける。
- 解放の順序と仕組みは `WorldPartition.md` §5.6(外す → 描画フレームの完了を待つ → lease を返す → フェンス → 破棄 → CPU の正本を解放)と同じものを使う。
  レベル遷移は「全セルを外して別のマニフェストを読む」特別な場合として扱える。
- v1 で解放が間に合わない場合も、遷移の前後で常駐量を記録する(漏れを測れる状態にする。`VideoMemoryBudget.md` §9 の台帳)。

### 4.4 失敗

| 失敗 | 扱い |
|---|---|
| Preloading で資産が読めない・cook できない | `Aborted`。古い World はそのまま。門を閉じていたら開け直す。ゲームへ理由つきで通知 |
| Spawning 以降の失敗(展開の失敗・**スクリプトの初期化の失敗**・`BeginWorldAsync` が false) | 古い World は既に無いので戻れない。途中まで作った World は畳む。セッションは `Faulted`(遷移の失敗)としてゲームへ通知し、ゲームが決める(メニューへ戻る等)。黙って欠けた World で続けない |
| 遷移中の Play 停止・`game.reset` | セッションごと畳む。進行中の読み込みは取り消し、結果は捨てる(要求の世代で棄却) |

### 4.5 遷移中の実行状態と、門を開ける責任

今の部品をそのまま組み合わせると、設計どおりに止まらない(コードで確認):

| 部品 | 今の振る舞い | 遷移で困ること |
|---|---|---|
| `WorldGameplayGate`(門) | 閉じても止まるのは simulation tick の加算だけ。ゲームの時計(`WorldGameClock` の game time)は進む | 暗転中もゲームの時間が進む |
| C# の通常の Update | 門ではなく `GameSession.State == Ready` で判定する(`ScriptHost.DispatchPhase` → `GameSession.IsGameplayOpen`) | 門を閉じても古い World のスクリプトが動き続ける(`PlayPause.md` の既知の制約) |
| `GameSession.BeginWorldAsync` | セッションが既に Ready なら、終わった時点で**自分で門を開ける** | テクスチャの準備・(将来の)全員の待ち合わせが終わる前に開いてしまう |

そこで、門とは別に**遷移中の実行状態(Transitioning)**をセッションに持たせる。

| | Transitioning の間 |
|---|---|
| 止まる | ゲームの時計(game time / world time)・simulation tick・C# の通常の Update / Fixed / PreRender・物理とアニメーション・ゲーム側とエディタ側への入力の配送(ロード画面と終了の操作だけ通す) |
| 進む | セッションのタスク(遷移の進行・ロード画面)・**準備のタスク**(下)・資源の読み込みの完了の適用・描画(ロード画面) |
| 門を開ける | **遷移の担い手だけ**(Opening)。`BeginWorldAsync` は遷移中は門を開けない(準備の完了を返すだけ) |

スコープの 2 段化(§3.2)は寿命を分けるだけで、実行の可否と時計は分けない。Transitioning は別の実装項目として段 1 に入れる。

**準備のタスク**: `GameRules.OnPrepareAsync` は World のスコープの中で走る(今の実装も World のタスクを有効にしてから呼ぶ)。
Transitioning の間も、World のスコープのうち**準備のために起動したタスクだけ**は進める(`NextFrame` で再開できる)。

| 待ち | 準備のタスクの中での扱い |
|---|---|
| `NextFrame` | 進む(フレームごとに再開) |
| ロードの完了(`ResourceRef.LoadAsync` 等) | 進む |
| 時間待ち(`Delay`) | **実時間の時計**(準備用)で数える。ゲームの時計は Transitioning で止まっているので、ゲームの時計での `Delay` は準備の中では使えない — 呼んだら即座に失敗にする(待ち続けない) |

ゲームの時計を準備の間に進めないのは、ロードにかかった時間で Opening の時点のゲームの時刻が変わらないようにするため(検証ループの決定性)。
テスト: `OnPrepareAsync` がフレームを待つ・ロードを待つ・実時間で待つ、の 3 つで Preparing を抜けること。ゲームの時計で待つと即座に失敗すること。

### 4.6 初期化の成功と失敗を集める

今は、スクリプトの `OnAddedToWorld` / `OnBeginSimulation` の例外はログに出してインスタンスを取り下げるだけで、native 側へ返らない
(`ScriptHost.StartInstance`)。`SpawnLevel` も、スクリプトの初期化の後にそのまま結果を返す。`BeginWorldAsync` の準備の例外は `false` になる。

遷移では、Spawning と Preparing の結果を集めて返す:
初期化に失敗したスクリプト(型・Entity・例外)の一覧と、`BeginWorldAsync` の結果。1 つでも失敗があれば `Faulted`(§4.4)。
「必須でないスクリプトの失敗は続行する」という区別は v1 では作らない(失敗を黙って続けない方を先にする)。

## 5. ロード画面と暗転

- ロード画面は UI の画面スタック(`UiFramework.md`)の 1 枚で、**セッションの層**が持つ。World の破棄で消えない。
- 暗転は既存の `ScreenFade`(EngineLoop の寿命)。
- PIE は別プロセスのランタイム(Zen-Entry)がスタンドアロンと同じコードで動くので、**エディタの中だけロード画面が出ない、という分岐は生じない**。
  エディタ固有の挙動にしないことを、PIE とスタンドアロンの両方で回すテストで確かめる(§10)。
- ロード画面の表示中に描画が止まる区間は §4.2 のとおり。止まる時間を計測して予算にする。

## 6. Entity ハンドル

- 遷移で World を作り直すので、古い World の Entity ハンドルは**必ず失敗**しなければならない。
  今は C# の `Entity` が `ulong` の id だけで World を区別せず、slot_map の版は新しい map ごとに 1 から始まる(調査結果。§2)。
  このままでは古いハンドルが新しい World の別の個体を指しうる。
- 対策: World ごとに**プロセスの中で単調に増える World の世代**を振り、ハンドルは「World の世代」と「slot の版」を**別々に**持って両方を照合する。
  - 版の開始値をずらす案は採らない: slot_map は削除のたびに版を増やすので、World ごとの版の範囲が重なり、古い World で版が進んだハンドルが
    新しい World の同じ slot の別の個体へ解決しうる。
  - 世代はセッションではなく**プロセス**で単調にする(`game.reset` の前後でも区別する)。再利用しない。枯渇は 64bit の id の中の割り当てで
    十分な桁を取る(具体的なビット割りは実装時に決める)。
  - C# の `Entity` は `ulong` の id だけを native へ渡すので、世代は id の中に入れる。
  - テスト: A → B の遷移に加え、slot を再利用して版が進んだ後の遷移、`game.reset` をまたいだ古いハンドル。
- 安定キー(`L:<cooked local id>`)はレベルを含まない。遷移後も同じ `L:17` が別のレベルの別の物を指すので、
  スナップショットとハッシュにはレベルの id を含める。テストでは遷移後に引き直す(`GameVerificationLoop.md`)。

## 7. PIE と遷移先のレベル

- PIE の最初のレベルは今と同じ(エディタのレベルを SceneSync で受けて複製)。
- **遷移先は cook 済みのレベル**を読む(スタンドアロン・製品と同じ経路)。SceneSync では送らない(PIE だけの経路を作らない)。
- PIE では Preloading の最初に、ランタイムがエディタへ遷移先の cook を要求し(`CookService.EnsureCooked`)、終わってから読む。
  スタンドアロンは cook 済みの閉包が前提(`zen cook --runtime --closure` が遷移先まで辿れるよう、レベルの参照を閉包に入れる。§9)。
- Play を止めると、EditorWorld(エディタで開いているレベル)へ戻る。EditorWorld は Play 中に触らないので、今の作りのままでよい。
- エディタのアウトライナーや選択は Play 中も EditorWorld を対象にする(今のまま)。遷移しても影響しない。

## 8. 将来のネットワーク

Zen にはまだネットワークの設計が無い。以下は「遷移の作りが将来のネットワークを妨げない」ための条件で、ネットワークの設計そのものではない。

- 接続とプレイヤー(参加者)はセッションの層に置く。遷移で接続を切らない(UE の非 seamless の再接続に当たるものを作らない)。
- 遷移は「全員が Preloading を終えた」ことを待って TearingDown へ進めるようにできる形にしておく(段の境で待ち合わせられる = §4.1 の段を明示的に持つ理由の 1 つ)。
- 新しい World の門は、全員の Preparing が終わるまで開けない(既存の `WorldGameplayGate` の「受信待ち」と同じ考え方)。
- UE が非 seamless を必須にしている場面(初回の接続・試合の終了)は、Zen ではセッションの開始と終了に当たる。遷移とは別の手順。
- 未確認: サーバとクライアントで遷移先の資産が揃わない場合の扱い、途中参加。ネットワークを設計するときに決める。

## 9. API

```csharp
// 要求する(同期点で受理。戻り値は遷移の識別子)
LevelTransitionTicket t = GameSession.Current.RequestTravel("/Game/Levels/Stage2",
    new TravelOptions { Preload = PreloadPolicy.BeforeFadeOut, LoadingScreen = "UI/Loading" });

// 待つ(セッションのスコープからだけ。World のスコープから待つと遷移で取り消される)
TravelResult r = await GameSession.Current.WaitForTravel(t);
```

- `RequestTravel` は **World のコンポーネントからも呼べる**(要求するだけ)。待つのはセッションの層(GameSession・セッションのタスク・プレイテスト)。
  World のスコープで待つと、遷移で自分が取り消されることを明記する(待てないのではなく、待っても結果を受け取れない)。
- 先読みだけ: `GameSession.Current.PreloadLevel(path)`(遷移を要求せずに資産の閉包を読んでおく。予算で拒否されうる)。
- 遷移の進行は `GameSession.Current.Travel`(段・進捗・失敗の理由)で観測できる。ロード画面はこれを見る。
- コンソール / Operations: `level.travel <path>`・`level.status`。
- cook の閉包: レベルが遷移先として参照するレベルは、資産の参照(Soft)として記録する(`RequestTravel` に渡すパスを文字列で書かず、
  レベルやデータ資産のフィールドに持たせる)。閉包はそれを辿って遷移先も cook する。

## 10. 検証ループとプレイテスト

- `game.reset` はセッションを作り直す(今のまま。プレイテストも取り消す)。遷移はセッションの中の出来事で、プレイテストは**生き残る**(スコープがセッションの層)。
- セッションの tick は遷移をまたいで続く。遷移中(FadingOut〜Opening)は門が閉じているので tick は進まない = ロードにかかる実時間に依存しない。
- 結果とスナップショットに、遷移が起きた tick・遷移元と遷移先のレベルを記録する。ハッシュはレベルの区間ごとに取り、区間の境界に遷移を記録する。
- PlayTest: `t.RequireEntity` は今のレベルで引く。遷移の前に取ったハンドルは遷移後に失敗する(§6)。`await t.WaitForTravel(...)` を足す。
- `GameVerificationLoop.md` §9.4 の「PlayTest はレベルを読まない」は、「PlayTest は `game.reset` を呼ばない。レベルを替えるときはゲームと同じ遷移を通る」に改める。
- テスト: 遷移の往復(A → B → A)で、持ち越した状態が一致・Entity の重複なし・古いハンドルが失敗・常駐量が頭打ち。
  PIE とスタンドアロンの両方で、ロード画面が出ること。Preloading の失敗で今のレベルに残ること。

## 11. 段階

| 段 | 内容 | 完了条件 |
|---|---|---|
| 0 | §2.1 の修正: ~~Play 中の spawn でスクリプトの値を渡す~~(済 §2.2)・スタンドアロンの Play 開始を確かめて直す・名前の整理(Session / World)・`SaveGame.md` の例 | Play 中に `SpawnPrefab` したスクリプトが cook した値を持つ。スタンドアロンでも Play 開始の処理が 1 回だけ走る |
| 1 | スコープの 2 段化(Session / World)・遷移中の実行状態 Transitioning と門を開ける責任・準備のタスクの時計(§4.5)・「セッション中で World が無い」状態(§4.2)・World の世代によるハンドルの失効(§6) | World を作り直すと、古い Entity が解決しない(版が進んだ slot・reset をまたぐ場合も)。Transitioning の間、ゲームの時計と通常のスクリプトが止まる |
| 2 | 遷移の段(§4.1)の最小版: Preloading → TearingDown → Spawning → Preparing → Opening。粗い分割(§4.2)・初期化の結果の集約(§4.6)・予算の事前判定(§4.1)。`RequestTravel` / `WaitForTravel` / `level.travel`。スタンドアロンのみ | A → B → A の往復で、持ち越した状態が一致し、重複が無い。1 フレームの最長の停止を記録する。必須スクリプトの初期化を失敗させると Opening へ進まない |
| 3 | ロード画面・暗転・失敗(Aborted / Faulted)・PIE の cook 要求 | PIE とスタンドアロンで同じロード画面が出る。読めない遷移先で今のレベルに残る |
| 4 | 資源の解放(`WorldPartition.md` §5.6 と共有)と台帳での計測 | 往復を繰り返しても常駐量が頭打ち |
| 5 | 細かい分割(§4.2)と PSO の先行準備 | 目標の規模で、1 フレームの最長の停止が上限内 |

## 12. 未決

| # | 事項 | 推奨 |
|---|---|---|
| 1 | Preloading の既定(遷移の前に読むか、暗転してから読むか) | 前に読む(失敗しても戻れる)。巨大なレベル同士で予算を超える場合だけ暗転の後 |
| 2 | ハンドルの World 番号の表し方 | 実装時に決める(要件は §6) |
| 3 | World Partition との関係 | 遷移は「全セルを外して別のマニフェストを読む」と同じ手順にできる。World Partition の W2 を作るとき、遷移と同じバリア・解放の部品を使う |
| 4 | 加算的なレベル(サブレベルを足し引きする) | 本書の範囲外。World Partition のセル・Data Layer で扱う |
