# ゲームフレームワーク(GameSession / Experience / GameRules / Participant / Possess)

作成: 2026-09-23。改訂: 2026-09-24(v1 設計: Experience を ScriptData に、GameRules を C# のクラスに、起動の契約・
World ごとの寿命・設定の届け方を追加)。改訂: 2026-09-24(起動の契約を強化: 設定の受信完了待ち・ゲーム用シミュレーションの
門・必須の初回 Body・「構成なし」の明示・状態の置き場所)。状態: **v0 実装済み / v1 実装中**(§12)。
関連: `ScriptData.md`(ExperienceDefinition の土台・SubclassOf・FormerName)・`GameplayScriptingModel.md`(C# の
core / edge)・`Input.md`(WorldInputAttachment)・`CameraModel.md` §12(CameraDirector)・`EntityLifecycle.md`
(Attach 方式。**未着手**で、本書はそれに依存しない)。

ゲームプレイに必要な「誰が参加していて、どの身体を操作していて、いつ始まりいつ終わるか」を扱う層。
機能の数より、**寿命・操作権・起動・後始末の契約**を先に決める。

---

## 0. 方針

- **モードの組み立てはデータ(Experience)、判断はコード(GameRules)、保証はエンジン(GameSession)。**
  値を持つクラスのアセット(C# のクラスで形を決めるデータ = ScriptData)を中心に据える。
- **寿命のスコープごとに役割を 1 つずつ置く。** 継承の階層でモードを表さない(継承は禁止しない。必須にしないだけ)。
- **操作権の付け替えは 1 つの操作(Possess)にまとめる。** 入力・カメラ・失敗時の扱いを呼び出し側に散らさない。
- **途中終了の後始末は取り消しスコープ(§8)に集める。** 汎用の初期化状態機械は作らず、起動の契約(§4)で順序を保証する。
- **既定の振る舞いは選べる方針として外に出す。** 自動リスポーンのような「サンプルが短く書ける既定動作」を内部に埋め込まない。

## 1. 概念と寿命

| 概念 | 責務 | 寿命 | 実体 |
|---|---|---|---|
| アプリ側サービス | セーブ・プロフィール・ローカルユーザー | プロセス | 未実装(対象外) |
| **GameSession** | 参加者・起動と終了・後始末 | Play 開始〜停止(World をまたぐ) | C# `GameSession` |
| **World スコープ** | その World の GameRules・Body・操作権 | World ごと | GameSession 内の子スコープ |
| **ExperienceDefinition** | このプレイで何を組み合わせるか(データ) | アセット | ScriptData(`ScriptData.md`) |
| **GameRules** | モードの判断(開始地点・初回スポーン・Body 消失時) | World ごと | C# のクラス。セッションが作る |
| **Participant** | 参加者の識別と、Body が替わっても残る状態 | GameSession | C# `Participant` |
| ローカル操作者 | 入力デバイスとビューポート | エンジン | native `PlayerInputRegistry`。Participant は番号で指す |
| **Body** | 操作される Entity(Prefab) | World | Entity / Prefab |
| Match | 対戦・ラウンドの単位 | — | 後回し(§11) |

エディタでは同じプロセスで Play を何度も開始・停止するため、GameSession はプロセス寿命に**しない**。
World と Match は一対一とは限らないので、Match は GameSession にも World スコープにも入れない。

## 2. 構成の決め方

**Experience**: 各層の指定は 3 状態 = **継承**(下の層に任せる)/ **指定**(この Experience)/ **構成なし**(明示)。
上から見て、最初に「継承」でない層で決まる。
1. 起動時の指定(スタンドアロン `--experience=<asset id>` = 指定、`--experience=none` = 構成なし。無指定 = 継承)
2. レベル設定(継承 / 指定 / 構成なし。既定 = 継承)
3. プロジェクト設定 `DefaultExperience`(指定 / 空 = 構成なし。最下層なので「継承」は無い)
4. どれでもない = **構成なし**

**構成なし** = 参加者も GameRules も作らない。描画・物理だけのテストレベル用で、通常のスクリプトはすぐ始まる。
プロジェクト既定があっても、レベル設定の「構成なし」でこれを選べる。「指定」なのに資産が空の層は起動エラー(§4)。

**GameRules の型**(Experience があるとき、先に見つかったもの):
1. `ExperienceDefinition.Rules`
2. プロジェクト設定 `DefaultGameRules`
3. エンジン標準 `GameRules`(基底クラスそのもの)

指定された型名が解決できない(旧名も含めて見つからない)/ `GameRules` の派生でない場合は**起動エラー**(§4)。
どのルールで起動したかは必ずログに出す(例: `GameRules: Game.CoopRules(Experience の指定)`)。

## 3. 設定の届け方

| 設定 | 書く場所 | スタンドアロン(cook 後) | PIE |
|---|---|---|---|
| プロジェクト設定(`DefaultExperience` / `DefaultGameRules`) | `<Project>/Config/Game.toml`(Project Settings ›「ゲーム」›「Game」ページ。`[SettingsUsage(Game)]`。EditorSettings.md) | `zen cook --runtime` が毎回 `ProjectSettingsCook.WriteFromConfig`(焼く経路の唯一の入口)で `ProjectSettingsProduct`(アセット型 `Zen.ProjectSettings`・固定の AssetId)を出力し、起動時に読む。参照先は cook の閉包の起点に入る | エディタが送る(`SceneGameSettingsMsg`)。保存時も送り直す |
| レベル設定(`Experience` = 継承 / 指定 / 構成なし + `DefaultExperience`) | レベルアセットの拡張ブロブ(種類 `"levelsettings"`・ZTFS)。Window > Level Settings で編集 | レベル専用の cook 結果 `LevelProduct { entities, defaultExperience, defaultExperienceChoice }`(`ResLevel` だけが読む。Prefab は変えない。設定を持つ前の `PrefabProduct` も読める)。参照先は Hard の依存 | 同じ `SceneGameSettingsMsg`(シーンの送信時と変更時) |

- 送信は **1 種類のメッセージで全状態**(`SceneGameSettingsMsg { levelExperienceChoice, levelExperience, projectExperience,
  projectDefaultRules }`)。スナップショットでは Entity を送り終えた後・`SceneEndLoadMsg` の前に送る。レベルが開かれて
  いなくても空のスナップショット(Begin + 起動構成 + End)を送る(ランタイムの Play の待ちを解くため)。参照する Experience のパスは先に登録する
  (依存の Body Prefab も deps-first で一緒に届く)。
- プロジェクト設定は `[SettingsFile(PerProject, FileName = "Game")]` の設定クラス `GameProjectSettings`
  (`ZenEditor.ScriptData`)。プロジェクト単位の設定は個人の層(`Saved/UserEditor.toml`)を使わず、`Config/<FileName>.toml`
  が書き込み先 = 最上位の層(人によって cook の結果が変わらない)。`DefaultExperience` = `HardAssetId<ScriptDataAsset>`、
  `DefaultGameRules` = 型参照(`[TypeReference("ZenManaged.GameRules")]`。候補は設定画面が重ねるスクリプトの型の索引から)。
- レベル設定の参照は ZTFS の `AssetRef` なので、参照索引(参照ビューア・削除時の参照置換)に載る。

- ランタイムでは、受け取った / 読み込んだ設定を **`WorldGameSettings`**(World ごとのサブシステム)に置く。
  レベルはエディタの World に展開されるので、書き込み先はエディタの World。Play 開始時に `PopulatePlayWorld` が
  game world へ写す(Entity 以外で写す唯一の状態)。
- C# は Play 開始時に native API で `WorldGameSettings` を読む。
- 設定が参照する Experience のアセットパスも、Entity の参照と同じくランタイムへ登録する。
- **受信の完了**: PIE の Play は、エディタからのシーン(Entity と起動構成)を受け終えてから始める(§4 の 0)。
  「未指定」と「まだ届いていない」を区別するため、起動構成はスナップショットの中(`SceneEndLoadMsg` の前)で送る。

## 4. 起動の契約

**設定受信完了 → 準備 → 必須スポーン成功 → シミュレーション開始**、を保証する。

0. **受信の完了**(PIE): エディタと接続しているランタイムは、シーンのスナップショット(`SceneBeginLoadMsg` ..
   `SceneEndLoadMsg`。起動構成を含む)を受け終えるまで Play を始めない(`play` は保留され、完了後に始まる)。
   エディタは開いているレベルが無くても空のスナップショットを送る。スタンドアロンは起動時に同期で読むので待たない。
0'. **資産の閉包と物理の結線**(2026-10-27。`PlayPathUnificationPlan.md` D2): 編集中の World の全コンポーネントが参照する資産
   (`CollectWorldAssetRoots`。スクリプトの値の中の AssetRef も)が Hard 閉包まで Ready になり、物理の結線の待ち
   (`WorldPhysicsAttachment::PendingBindingCount`)が 0 になるまで GameWorld を作らない(`PlaySessionSubsystem`)。エディタ接続中は
   「場所の未着」(cook-on-resolve の `RegisterAssetPath` が後から届く)も待つ。上限 = CVar `play.ReadyTimeoutSeconds`(既定 120 秒。
   `--cvars` で変えられる)。超えたら Play を始めず `PlayStartState::Failed` + Error(未到着の資産名)。読めなかった資産は待たない(Warning)。
   `game.reset` は失敗理由をそのまま返す。スタンドアロンはレベルの閉包を同期ロード済みなので数フレームで通る(結線の要求が処理される間だけ)。
1. Play 開始時(ScriptHost の play 遷移)に、GameSession が状態 = `Starting` にし、その World の
   **ゲーム用シミュレーションの門**を閉じる。構成を決める(§2)。構成なしなら 6 へ。
2. ExperienceDefinition を読み込む(未ロードなら待つ。依存の Body Prefab も一緒に読み込まれる)。
3. GameRules の型を解決し、World スコープを作ってインスタンスを作る。準備(`OnPrepareAsync`)を待ち、`OnStart` を呼ぶ。
4. ローカル参加者を用意する(既にいれば作らない = World をまたいでも重複しない)。
5. 各参加者の開始(`OnParticipantReadyAsync` → 既定は §6 の初回スポーン)。結果が**失敗なら起動失敗**
   (初回の Body が必須の Experience で Body を出せなかった等)。
6. 状態 = `Ready`。門を開き、ScriptHost が通常のスクリプトを始める(保留していた `OnSimulate` を起動し、Update の配信を開く)。

**ゲーム用シミュレーションの門**(World ごと。`WorldGameplayGate`): 閉じている間は、物理の固定ステップ(スクリプトの
FixedStep を含む)・アニメーションの時間・通常のスクリプトの `OnSimulate` / `[Update]` / PreRender が進まない。
描画・エラー表示・資産のロード・起動処理の ZnTask(`OnPrepareAsync` など)・エディタとの同期は動く。
門を持たない World(エディタの編集中・GameSession を使わない構成)は常に開いている。

**失敗**(Experience の読み込み失敗・「指定」なのに資産が空・ルールの型の解決失敗・`OnPrepareAsync` / `OnStart` の例外・
参加者の開始の失敗): 状態 = `Failed`。理由をエラーに出し、**門は閉じたまま**(ゲームは始まらない。描画は動き、
PIE ではエラーを見せたまま止まる)。

- 準備中に付いたスクリプトは、準備完了まで開始を保留する。準備完了の後に付いたスクリプトはすぐ始まる。
- 起動処理自体の非同期待ち(ロード)は ZnTask で行い、その owner はセッション(Play 停止でキャンセルされる)。
- GameRules の各呼び出しは起動処理・セッションから直接呼ぶ(`OnSimulate` ではない)。

## 5. GameRules

```csharp
public class GameRules
{
    public GameSession Session { get; }
    public ExperienceDefinition Experience { get; }

    protected internal virtual void OnStart() { }
    protected internal virtual void OnEnd() { }

    // 開始地点を選ぶ(同期)。候補・理由・参加者は context が持つ。
    public virtual PlayerStartSelection ChoosePlayerStart(PlayerSpawnContext context) => context.ChooseDefault();

    // 地点が今使えるか(ルールの判断)。**空き空間は保証しない**(Body の形状を考慮する判定は §11 の次段階)。
    public virtual bool CanSpawnAt(PlayerStartCandidate start, PlayerSpawnContext context) => true;

    // 参加者がこの World で準備できた(既定 = Experience の初回 Body の方針に従う)。失敗を返すと起動失敗。
    protected internal virtual ZnTask<ParticipantStart> OnParticipantReadyAsync(Participant participant) { … }

    // ホットリロードで作り直された(World は続いている。OnStart は呼ばない)。
    protected internal virtual void OnReloaded() { }

    // 操作中の Body が消えた(既定 = Experience の自動リスポーン設定に従う。既定値はオフ)。
    protected internal virtual void OnBodyLost(Participant participant, Entity body) { … }
}
```

- **World ごとに 1 インスタンス。** その World の進行・モードの状態(ラウンドのフェーズ・得点など)は GameRules の
  フィールドに持ってよい。状態は寿命で置き場所を分ける:

  | 状態 | 置き場所 |
  |---|---|
  | キャンペーンの進行・World をまたいで持ち越すもの | `GameSession.GetState<T>()` |
  | 現在の World の進行・モードの状態 | GameRules(のフィールド、または GameRules が持つオブジェクト) |
  | 参加者ごとの状態 | `Participant.GetState<T>()` |

- **ホットリロード**: ゲームの型の GameRules は新しい型で作り直す。World は続いている(`OnStart` は呼ばず、参加者・Body・
  操作権はそのまま)。フィールドは**名前と型が一致するものを引き継ぐ**(値型・文字列。ゲームの型の列挙は数値で)。
  ゲームの型のオブジェクトを指すフィールドは引き継げない(古い型を掴むとアンロードできない)ので既定値に戻る。
  作り直した後に `OnReloaded()` を呼ぶ(引き継げなかった状態の再構築に使う)。`GetState<T>()` のうちゲームの型のものは
  捨てられる(参加者の状態と同じ)。
- `ChoosePlayerStart` の context: 参加者・理由(`SpawnReason.Initial` / `Respawn`)・候補(World の有効な PlayerStart
  全部。位置・向き・プレイヤー番号・その地点の Entity)。チームなどゲーム固有の条件は、ゲーム側のコンポーネントを
  地点の Entity に付けて `start.Entity.GetComponent<T>()` で読む(エンジンの PlayerStart に詰め込まない)。
- `ChooseDefault()`: 番号が一致する地点 → 誰でも可の地点、の順で `CanSpawnAt` を満たす最初のもの。無ければ `Unavailable`。
- 地点を**明示した**生成(`SpawnRequest.StartPoint`)は `ChoosePlayerStart` を通さず、その地点を検証して使う
  (無効なら失敗。別の地点へ黙って変えない)。
- 選んだ地点は、生成の直前に `CanSpawnAt` で再検証する。

## 6. スポーン

- 生成は `GameSession.SpawnBody(participant, SpawnRequest)` / `SpawnBodyAsync`。結果は理由付きの `SpawnResult`
  (`NoStartPoint` / `InvalidStartPoint` / `LoadFailed` / `SpawnFailed` / `PossessFailed` / `SessionEnded` /
  `ParticipantRemoved` / `InvalidPrefab`)。
- 位置: `SpawnRequest.Location`(座標の明示)→ `SpawnRequest.StartPoint`(地点の明示)→ GameRules の
  `ChoosePlayerStart`。**どれも無ければ失敗し、原点へは置かない。**
- 生成後に Possess できなければ Body を破棄して返す(持ち主のいない Body を残さない)。
- **初回スポーンとリスポーンは別の方針。**
  - 初回: `OnParticipantReadyAsync` の既定は `ExperienceDefinition.InitialBody` に従う:
    - `Required`(既定): `DefaultBody` を `SpawnReason.Initial` で出す。出せなければ(`DefaultBody` が空の場合も)
      **起動失敗**(理由付き)。操作キャラクターが必須のゲーム向け。
    - `Optional`: 出してみて、失敗はエラーログだけで Body なしのまま始める。
    - `None`: 出さない(観戦から始めるモードなど)。
    ルールが上書きするときは `ParticipantStart.Spawned` / `WithoutBody` / `Failed(理由)` を返す。
  - リスポーン: `OnBodyLost` の既定 = `ExperienceDefinition.AutoRespawn`(既定 false)が true のときだけ、
    `RespawnDelaySeconds` 後に `SpawnReason.Respawn` で出す。Body が無い理由(観戦・イベント中)を問わず出す
    「Body が無ければ出す」方式は採らない。

## 7. Participant と Possess

(v0 のまま)
- 参加者は Body が無くても存在する。ローカル操作者は `LocalPlayerIndex` で指すだけ(-1 = 持たない)。
- `GetState<T>()` = 参加者ごとの状態(型ごとに 1 個)。Body の死亡・乗り換え・World の移動では消えない。
- `GameSession.Possess(participant, body)` が操作権の唯一の入口。失敗なら何も変えない。新しい Body の入力を先に
  結線してから旧 Body を外す。カメラは Body 内のカメラへ向ける(**次段階で明示指定に変える**: 子孫の最初の
  CameraComponent ではなく、Body が指定したカメラ)。
- カットシーンのカメラは CameraDirector の割り込み枠が優先するので、演出中に Possess してもカメラは奪われない。
- 解放の経路(`Release` / 乗り換え / Body の消失 / 参加者の離脱 / World の終了 / Play 停止)は、すべて操作権ごとの
  子スコープを通る。
- 入力は `WorldInputAttachment` が Entity ごとの要求を調停者(`InputArbiter`。Input.md)へ宣言し、Possess は要求の持ち主の割り当て
  (`AssignPlayer` / `ReleasePlayer`)。(プレイヤー, コンテキスト)ごとの参照数は調停者が持つ。
- **Body と無関係に参加者へ積む入力**(タイトルのメニュー用 Entity、Experience の参加者用コンテキスト)は `GameSession.AttachInput(participant, entity)` /
  `DetachInput`(UE の PlayerController 側の InputComponent に相当)。操作権と同じスコープ経路(World スコープの子)で、離脱・World の終了・
  Play 停止で降りる。同じ Entity を Possess と AttachInput の両方で持つことはできない(`BodyTaken`)。
- Body の消失はポーリング(Update 冒頭で `IsEntityAlive`)で検出し、`BodyLost` の前に操作権を外す。

## 8. 取り消しスコープ(LifetimeScope)

- 解放は登録の逆順。子スコープも 1 項目。解放中の例外はログして続行する。
- 終了済みのスコープへの登録はその場で解放する(await の後に取得したものが漏れない)。
- **2 段構成**: セッションのスコープ(参加者の寿命のもの)の下に **World スコープ**(GameRules・操作権・その World の後始末)。
  World の終了では World スコープだけを畳み、参加者は残る。Play 停止ではセッションごと畳む。
- Play 停止の順序: `IsActive=false` → 始まった各スクリプトの OnSimulate(スコープ)の取り消し → OnEndSimulation → ZnTask の全キャンセル → World スコープ(GameRules の `OnEnd`・操作権)→
  セッションのスコープ → `Current=null`。

## 9. World をまたぐこと

Zen には今、Play 中にレベルを移る処理が無い(PIE の複製とスタンドアロン起動だけ)。v1 は構造だけ用意する:
- `GameSession` は World の終了 / 開始を内部 API(`EndWorld` / `BeginWorld`)で受ける。終了で World スコープを畳み、
  開始で §4 の 2〜6 を行う(参加者は作り直さない。初回スポーンは新しい World で行う)。
- 検証はテストで World の切り替えを疑似的に起こして行う。レベル移動の機能そのものは別設計 = `LevelTransition.md`(2026-10-02 設計・未実装)。

## 10. 受け入れシナリオ

| シナリオ | 確かめること |
|---|---|
| 徒歩 → 乗り物 → 徒歩 | 旧 Body の入力が外れ、共通コンテキストは途切れず、カメラが Body 内のカメラへ移る。他の参加者は奪えない |
| 死亡 → 再生成 | 消失が次フレームで検出され、操作権と入力が外れる。自動リスポーンを有効にした Experience では再生成され、参加者の状態は残る。無効なら再生成しない |
| Play 終了 → 再開 | 停止で結線が全部外れる。再開は新しいセッションで、参加者を持ち越さない |
| ロード途中で終了 | 待機中の継続は走らず、その後に Body は生成されない |
| 起動の順序 | 準備完了まで通常のスクリプトの OnSimulate / Update と物理が進まない。ルールの型が解決できなければ Failed で始まらない(門も閉じたまま) |
| 受信の完了 | シーンのスナップショットより先に `play` が届いても、受け終えてから始まる |
| 必須の初回 Body | `InitialBody=Required` で Body を出せなければ Failed。`Optional` なら Body なしで Ready |
| 構成の決め方 | 最初の「継承」でない層(起動指定 > レベル > プロジェクト)で決まる。「構成なし」の明示でプロジェクト既定を止められる。ルールは Experience > プロジェクト > 標準 |
| ホットリロード | GameRules の値型のフィールドが引き継がれ、`OnReloaded` が呼ばれる。World は始め直さない |
| World の切り替え | 参加者は重複せず、GameRules と Body は World ごとに作り直される |
| 開始地点 | 地点が無ければ原点へ置かず失敗。明示した地点が無効なら失敗 |

## 11. 後回しにしたもの

| 項目 | 理由 / 着手条件 |
|---|---|
| CanSpawnAt の形状判定 | カプセルの重なり判定を物理に足す必要がある。形状は cook 済み Body Prefab の CharacterController から読む。CharacterController の無い Body(観戦など)は判定しない。剛体の乗り物は対象外として始める |
| Possess のカメラの明示指定 | Body が「プレイヤーカメラ」を指す参照を持つ形に変える |
| `GetState<T>` の整理 | `TryGetState` / `SetState` / `GetOrCreateState` に分ける |
| Match(ラウンド・再試合)| 対戦・ラウンド制のゲームを作るとき |
| レベル移動の機能 | `LevelTransition.md`(設計・未実装。§9 は構造だけ) |
| 機能の後付け(コンポーネント注入)| Prefab の合成と Experience の差し替えで足りている間は作らない |
| ネットワーク | 権威・複製・識別子の契約が別途必要 |

## 12. 実装

**v0(2026-09-23 実装済み)**: `ZenManaged/Gameplay/`(`GameSession` / `Participant` / `LifetimeScope` / `SpawnRequest`)、
`WorldInputAttachment::BindEntity / UnbindEntity`(2026-10-26 に `AssignPlayer / ReleasePlayer` = 調停者への割り当てへ)、interop の入力結線・生存確認・子孫検索、PIE の game world の購読。
テスト = `ScriptingTests/ScriptGameSessionTest` / `ScriptHostTest.PlayWorld*`、`EngineTests/WorldInputAttachmentTest`。

**v1 の段階**(`ScriptData.md` §8 の後):
1. GameRules・起動の契約(ScriptHost の開始の保留)・World スコープ・初回スポーンとリスポーンの分離・
   `ChoosePlayerStart`。`GameExperience` コンポーネントは廃止し、ExperienceDefinition(ScriptData)に置き換える
   — **実装済み**(`ScriptingTests/ScriptGameStartupTest`)
2. 設定の届け方(§3): `WorldGameSettings`・プロジェクト設定(`Config/Game.toml` → cook / PIE)・レベル設定
   (`LevelProduct` / 拡張ブロブ / PIE)・`--experience` — **実装済み(2026-09-24)**。
   C++ = `WorldGameSettings` / `ResLevel`(`LevelProduct`)/ `ResProjectSettings` / `SceneGameSettingsMsg` の受信 /
   `--experience`。エディタ = `LevelSettingsExtension`(Core)/ `SceneSyncService` の送信 / `LevelCooker` /
   `GameProjectSettings`・`GameSettingsSource`・`ProjectSettingsCook`(ScriptData)/ Window > Level Settings
   (ScriptDataEditor)/ `ConfigService` のプロジェクト単位の保存先と `Saved`。
   テスト = `ZenEditor.Tests/GameSettingsDeliveryTests`。スタンドアロンは `PL_Calibration` を
   `zen cook --runtime --closure` → `Zen-Entry --level` で `LevelProduct` の読み込みを確認済み
   (Experience を指定したスタンドアロン起動の通し確認は、サンプルに Experience 資産ができてから)。

3. 起動の契約の強化(2026-09-24 実装済み): 受信完了まで Play を保留(`SceneSyncSubsystem::IsReadyForPlay` /
   `PlaySessionSubsystem`)・ゲーム用シミュレーションの門(`WorldGameplayGate`。物理の固定ステップとアニメーションの時間)・
   必須の初回 Body(`ExperienceDefinition.InitialBody` / `OnParticipantReadyAsync` → `ParticipantStart`)・層ごとの
   継承 / 指定 / 構成なし(`ExperienceChoice`。`--experience=none`)・状態の置き場所(`GameSession.GetState<T>`・GameRules の
   フィールドはホットリロードで引き継ぐ `GameRulesCarryOver` + `OnReloaded`)。interop v29。
   テスト = `ScriptGameStartupTest`(門・構成なしの明示・継承・空の指定・必須/任意の初回 Body・引き継ぎ)・
   `GameSettingsDeliveryTests`。スタンドアロンの `--experience=none` は実機で確認済み。
   **PIE の受信完了待ちは自動テストが無い**(EditorRuntimeTests にリンクと PlaySession を組む土台が無い)。実エディタでの確認は未。
   → 2026-10-27: PlaySession を組む土台は `EditorRuntimeTests/PlaySessionReadinessTest.cpp` にできた(資産の閉包の待ち・上限超過の
   Failed・待ちの間の Stop)。受信完了待ち自体のテストはまだ無い。

**残り(v1 の外)**: C++ の `TSubclassOf` のシリアライズと `ZNCLASS(FormerName)`、`CanSpawnAt` の形状判定(§11)、
Possess のカメラの明示指定、ScriptData のピッカーを型(ExperienceDefinition)で絞る。
