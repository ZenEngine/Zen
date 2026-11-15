# Zen カメラ制御・評価 API 設計案

作成・改訂: 2026-09-22（UE GameplayCameras 公開 API の責務分離、Zen のモジュール配置を反映。同日、§12-0 の**本体（薄い CameraDirector）を実装**）。状態: **§12-0 は実装済み。それ以外（Session / Rig / handle / domain 等）は設計案・未実装**で、既存仕様を自動的に置き換えない。

目的は、AAA 規模のゲームでカメラ要求が重なり、複数プレイヤー、ストリーミング、
カットシーン、リプレイ、エディタが共存しても、公開 API の意味を変えずに保守できること。
「10 年互換」は保証期間の宣言ではなく、互換性を評価する対象を明確にする設計目標である。

関連: [CutsceneModel](CutsceneModel.md)、[GameplayScriptingModel](GameplayScriptingModel.md)、
[DeferredDestroy](DeferredDestroy.md)、[EntityReference](EntityReference.md)、
[PostProcessRegistry](PostProcessRegistry.md)。本案で必要になる既存契約の変更は §12 に列挙する。

## 1. 採用する構造

**CameraView の制御権、CameraSession 内の Rig 選択、Rig の評価・合成を別の責務にする。**
Priority / Stack / SetViewTarget は用途に応じた選択方針や糖衣であり、公開 API 全体の土台にしない。

```text
game / sequence / tools
  └─ CameraSession（owner / bindings / parameters）
       ├─ CameraDirector → CameraPlan（Rig の選択・組み合わせ）
       └─ OwnerScope + DomainCapability → CameraRequest
                                             ↓
WorldCameraAttachment               CameraView（論理的な視点）
  source / session lifecycle          ├─ AuthorityResolver: 制御要求の裁定
  view registry                       ├─ SessionSource: Rig 群を評価・合成
                                      ├─ Transition: 制御交代の合成
                                      ├─ View modifiers / constraints
                                      └─ CameraFrame（不変の確定結果）
                                              ↓
                                      output binding × N
                                              ↓
                                 Viewport / capture / XR view family
```

カメラが存在すること、候補として要求されていること、選択されたこと、画面へ寄与していることは別である。
例えば遷移中の出側は、すでに選択されていなくても出力へ寄与する。

エンジン機能として提供する。World 非依存の実行基盤は独立した `ZnCamera`、World との接続は
`ZnEngine/Camera`、ゲーム固有の Director はゲーム側へ置く。図の WorldCameraAttachment は
CameraRuntime を所有し、World の寿命と入力を接続する。評価状態を二重に保持しない。詳細は §12-1〜3。

### 1-1. 責務と寿命

| 概念 | 責務 | 寿命・所有 |
|---|---|---|
| CameraComponent | Entity に配置する姿勢・レンズ等の定義 | Entity。制御の優先順位は持たない |
| CameraSource | 視点を評価できる定義・binding | 型付き component、rig asset、published sample、sequence 等 |
| SourceInstance | damping 等の評価状態 | View 内の実行インスタンス。定義と分離 |
| CameraView | 誰のための視点か、評価時計、出力契約 | World session に束縛。player / spectator / preview が明示作成 |
| CameraSession | 特定 owner の bindings・parameters・Rig 群を束ねる | 一つの View に束縛。OwnerScope の子として終了 |
| CameraDirector | Session 内で使う Rig と合成を選び CameraPlan を作る | ゲームの C# ロジックまたは engine の定型 selector |
| CameraRigDefinition | follow / aim / boom / damping 等の再利用可能な振る舞い | asset + compiled product。インスタンス状態を含まない |
| CameraRigInstance | 選択された Rig の実行状態 | Session + slot + activation generation で識別 |
| CameraOwnerScope | 要求・一時 source・modifier の所有権 | Entity、playback、ゲームフロー、tool session 等 |
| DomainCapability | 指定 View の指定 domain に要求できる権限 | 合成ルートが所有者へ配布 |
| CameraRequest | source の採用要求と入退場条件 | OwnerScope。ハンドルで個別解除可能 |
| CameraAuthorityResolver | 有効要求の集合から選択と理由を決定 | View ごと |
| Transition evaluator | 入出側の合成と割込み | Session 内切替と View 制御交代に別インスタンス。共通の評価器を使う |
| CameraFrame | 姿勢・レンズ・効果入力・不連続・診断の確定値 | publication 単位の不変データ |
| Output binding | Frame を描画先へ接続、projection / temporal history を管理 | Viewport 等の描画先 |

Source の共有は原則として定義の共有を意味し、damping / tracking の状態を別プレイヤーと共有しない。
要求ごとの SourceInstance を既定とし、RequestUpdate の parameters はそのインスタンスだけを更新する。
遷移の式が同じインスタンスを複数回参照する場合は評価を共有し、一評価時刻に一度だけ進める。
複数要求間で実行インスタンスを共有する場合は明示操作とし、専用 source capability の単一 writer が
parameters を所有する。その場合 RequestUpdate から共有 source の parameters は変更できない。
同じ Entity/component の外部変更が複数 source に反映されることは、明示された World 入力の共有として扱う。

### 1-2. 論理視点と描画先

- 分割画面の P1 / P2、独立した観戦カメラは別 View。
- 同じ視点の画面表示と録画、XR の左右眼は一つの View から派生できる。
- 描画先の追加、再描画、リサイズによってブレンド時間を進めない。
- 構図計算用の aspect / gate / safe frame は View の評価入力。異なる構図が必要なら別 View。
  単なる別解像度、crop、eye offset は output 側で扱える。
- jitter、eye offset、late head pose は CameraFrame の基底姿勢と別段。
  gameplay camera の snapshot に混ぜない。XR の late update は明示された output 処理だけに閉じる。
- World を跨ぐ操作は View の暗黙の付け替えにしない。新 View を作り、output を明示的に再接続する。
  seamless travel の継続映像が必要なら、値の引き渡しを専用操作として扱い runtime handle は引き継がない。

### 1-3. UE GameplayCameras から採る分離

旧案の論理 CameraContext は **CameraView**、要求集合を裁定していた CameraDirector は
**CameraAuthorityResolver** と呼ぶ。CameraDirector は「制御者の中でどの Rig を使うか」に限定する。
UE の FCameraEvaluationContext は owner・初期値・Director 等を束ねる評価環境であり、
Zen では CameraSession に近い。評価時刻の純データ CameraEvaluationInput とも区別する。

例えば P1 の CameraView には、通常 gameplay Session と一時的な会話 Session が存在する。
通常 Session の Director は Follow / Aim / Vehicle を選ぶ。Aim に変わっても通常 Session の制御要求は
取り直さない。会話 Session の終了は通常 Session の現在の出力へ戻す。
カメラ配置、Rig 選択、制御権の移譲という三つの変更を同一 SetActive 操作へ押し込めない。

### 1-4. Rig の定義・役割・インスタンス

- Rig は Entity 上のカメラだけに限定しない。CameraComponentSource、RigProductSource、
  SequenceSource、PublishedSampleSource が同じ評価境界へ入る。
- RigDefinition は authored な構成を cook した product。状態量、型付き入力・出力 schema、
  binding slot、初期化・Seek 能力を記述する。editor node の UObject 相当や C# callback を runtime に持ち込まない。
- ゲームロジックは必要に応じて `Follow / Aim / Vehicle` 等の **RigRole** を指定し、
  CameraRigSet が concrete asset へ写像する。名前文字列ではなく永続 ID を使う。
  同じ Director を別キャラクター・乗り物の別 RigSet に適用できる。
- Parameters は `CameraParameter<T>` 等の型付き key で指定し、単位・default・範囲・schema version を検証する。
  input、公開される blendable output、離散 binding/context data、Rig 私有状態を別区分にする。
- Rig インスタンスのキーは `(Session, PlanSlot, ActivationGeneration)`。
  同じ slot / role / concrete definition の反復選択は同じ instance を再利用する。
  asset が同じでも異なる slot / Session は別 instance。明示 Restart は generation を進める。
  role / definition の変更・再binding でも新 generation を割り当て、blend-out 中の旧 generation と共存させる。
- definition 変更や role の別 asset への再binding は明示的な再初期化・遷移を伴う。
  asset hot-reload で私有 state のメモリを別 schema へコピーしない。対応する版間 migration または
  再初期化規則を使い、既存 asset の映像互換性を §10 と整合させる。

UE の公開 API から確認できる対応関係と、本案独自の意味は §13-1 に分けて記録する。

## 2. 公開 API の不変条件

1. **一つの View の確定出力の書き手は一つ**。利用者は要求を更新し、出力を直接書き換えない。
2. **解除はその要求だけに作用する**。非 LIFO 終了、重複解除、所有者の一括終了が安全。
3. **登録の成功と選択の成功は別**。抑制・source 欠落・適用待ちを照会できる。
4. **通常更新で優先順を上げない**。毎フレームの Update が奪い合いを起こさない。
5. **非選択要求の更新・解除は、それ自体では遷移を発生させない**。
6. **同一評価境界の最終選択を一度だけ確定する**。検証中の候補や中間の winner を画面へ出さない。
7. **選択が変わることと出力が不連続になることは別**。ID 変更を camera cut とみなさない。
8. **選択・解除と source 実体の所有権を分ける**。遷移が Entity を延命・復活させない。
9. **一つの評価時刻に状態を一度だけ進める**。描画回数・consumer 数から独立。
10. **確定後の描画は gameplay の生状態を読まない**。Frame と必要な不変リソースを引き渡す。
11. **同じ確定入力・順序・評価状態・時刻から同じ結果を再現できる範囲を明示する**。
    異なる物理履歴や floating-point 環境まで自動的に決定的になるとは約束しない。

## 3. 所有権・ハンドル・エラー

### 3-1. スコープ付き参照

現 EntityHandle は World ローカルの index + generation である。
公開境界で裸の EntityHandle と ambient な「現在の World」を組み合わせない。

- View / Request / OwnerScope / Source の不透明ハンドルは、サービスの session identity と世代を検証できる。
  型ごとの取り違えも検出する。具体的なビット配置は公開契約にしない。
- Entity カメラの指定は、World session に束縛された **型付き CameraComponent 参照**で行う。
  Entity の最初の同型 component を探すことを長期 API にしない。
- View 破棄ではその View の要求・capability・source instance を失効させ、他 View に影響させない。
  EndPlay / World 破棄では対象 session 全体を一括失効させる。
  旧 C# continuation の Update / Dispose は新 World の要求へ届かない。
- runtime handle を保存・cook・network 複製しない。永続 binding と runtime 解決は既存 EntityReference 契約に従う。
- C++ は RAII、C# は Dispose / finally と OwnerScope の teardown を利用する。
  **GC finalizer が走る時刻を camera release の根拠にしない**。
- OwnerScope は一つの World session に属し、その中の複数 View の要求を所有できる。
  scope 終了はその scope が所有する全 View 分を解除するが、View 単体終了は scope 自体や
  他 View の要求を終了させない。World を跨ぐ scope は作らない。

### 3-2. 終了と source 欠落

| 原因 | 要求の扱い | 出力の扱い |
|---|---|---|
| Release / OwnerScope 終了 | 対象要求だけを終了 | 最終 winner が変わった場合だけ遷移 |
| source が未ロード / 一時利用不可 | 登録を維持し Unavailable | 次の有効要求を選ぶ |
| component / Entity 破棄 | 古い binding は恒久的に無効 | snapshot と source-loss 規則で移行 |
| streaming 復帰 | 永続 binding を解決し新参照を明示設定 | 通常の再利用可能化として裁定 |
| View / World 終了 | 終了範囲の要求失効・以後の command 拒否 | output detach / 新 View への明示接続 |

同じスロットに別 Entity が生成されても再接続しない。source を変更できる要求ハンドル自体は、
source がなくなっただけでは消さない。source の利用可能性と要求の寿命を分ける。

全 source が不在の場合は View 作成時に決めた fallback を使う。
既定案は、同 session の最後の検証済み出力を値として保持し、未評価なら明示 initial frame。
いずれも `Fallback` と原因を報告する。初期値もない View は作成を拒否する。

### 3-3. エラーの可観測性

- `InvalidArgument` / `WrongScope` / `StaleHandle` / `Unsupported` / `CapacityExceeded` を区別する。
- 不正な操作は他の要求を変えない。Release は冪等で、二重解除は `AlreadyReleased` 相当を返せる。
  終了履歴の保存期間後は `StaleHandle` でよい。安全性のために無制限の tombstone を保持しない。
- 受付時検証と適用時検証を分ける。受付後の owner/source 消滅を apply 時に再確認する。
- 状態は `Pending / Inactive / Eligible / Selected / Unavailable / Released` と、別軸の
  `contributing / contributionWeight / reason` で表す。Selected だけで遷移中の状態を表現しない。
- 未対応の遷移機能を黙って Cut に置換しない。作成時に拒否するか、利用者が明示した fallback を採る。

## 4. 選択方針 — 順位を誰が決めるか

View は、プロジェクトで定義した `CameraSelectionPolicy` の固定版を参照する。
domain 名・順序・許可所有者は起動時または View 作成時に確定する。
例 `Gameplay < Cinematic < Photo` はゲーム側設定であり、engine の固定 enum 順位ではない。

各 domain は一意の順位を持ち、利用可能な source を持つ有効要求から最上位 domain を選ぶ。
domain 内の標準方針は次の二つとする。

| 方針 | 用途・意味 |
|---|---|
| Exclusive | controller が一つの要求を所有し source を差し替える。追加登録は Conflict |
| LatestActivation | 有効な要求の activationSerial 最大を選ぶ。任意のハンドルを解除可能 |

LatestActivation は「終了順に依存しない、ハンドル付きの後発優先」であり、競合を消す魔法ではない。
domain は責務ごとの少数に保つ。個々のイベント名を domain にして順位表を巨大化させない。
ゲーム固有の戦闘・会話・乗り物の選択は controller / state machine が Exclusive の source を更新してもよい。

- Acquire の有効化、inactive → active、明示 Promote だけが serial を更新する。
  同値 Update、毎フレームの source parameter 更新、source の一時回復では更新しない。
- DomainCapability は View/domain に束縛し、その範囲の Acquire だけを許す。
  Request に自由な global priority 整数を渡して domain を越えられる API は設けない。
- 比較は固定 domain 順と確定済み activationSerial で全順序になる。Entity 列挙順や worker 到着順を使わない。
- 通常の mutating API はゲームスレッド限定。worker は決定順を付けた command buffer を合成ルートへ返す。
  並列受付を後から追加する場合も producer order + local serial 等を明示し、実行タイミングを順位にしない。
- Policy 差し替えは明示操作・版変更として記録する。毎フレームの任意 callback に裁定を委ねない。

Sequence 内の `(priority, playSerial)` は Sequence の責務として維持し、
**対象 View ごとに解決済みの一要求**を Cinematic 相当 domain に出す。
同じ sequence 間競合を CameraAuthorityResolver と Sequence の両方で再裁定しない。

## 5. コマンド適用と API の形

以下は意味を確認するための擬似 API。実装済みの型名・interop layout ではない。

```cpp
Result<CameraViewHandle> CreateView(const CameraViewDesc&);
Result<CameraOwnerScope>    CreateOwnerScope(const CameraOwnerDesc&);
Result<CameraDomainCapability> GrantDomain(CameraViewHandle, CameraDomainId, CameraOwnerScope);

Result<CameraRequestHandle> Acquire(CameraDomainCapability, const CameraRequestDesc&);
CommandReceipt Update(CameraRequestHandle, const CameraRequestUpdate&); // 順位は変えない
CommandReceipt SetEnabled(CameraRequestHandle, bool enabled);
CommandReceipt Promote(CameraRequestHandle);                           // 明示的な前面化
CommandReceipt Release(CameraRequestHandle, Optional<CameraTransitionSpec> exitOverride);

Result<CameraRequestStatus> GetStatus(CameraRequestHandle);
CameraFrameSnapshot        ReadLatest(CameraViewHandle);           // 不変値 / 読み取り専用
CameraDecisionTrace        ReadDecision(CameraViewHandle);
```

Create / Grant は合成ルートが担う。ゲームロジックは配布された capability と owner scope を使う。
`CameraRequestDesc` は source、初期 enabled、enter / exit profile、owner label を持つ。
owner は capability から決まり、別 owner の名義で要求を作れない。

Update は「parameter 更新」と「source identity の置換」を区別する。
前者で遷移を再開始しない。後者で選択中の source が変わる場合だけ、明示 transition を適用する。
同じ値の再送は冪等。Update による domain / owner / View の変更は禁止し、新規要求として扱う。

### 5-1. 適用境界

- Acquire は予約ハンドルを返す。即座に表示されたという意味ではない。
- `CameraCommitBoundary` より前に受けた commands を順に適用し、検証を経た final winner を一度だけ確定する。
  同境界内の Acquire → Release は表示されず、A → B → C の中間 B も表示しない。
- 境界後の command は次の評価へ送る。CommandReceipt で適用 publication / 失敗理由を追跡可能にする。
- 複数操作を一体として受付検証する batch を用意し、validation failure では全体を無変更にする。
  受付後に外部 source が消えることまで transactional に延命するとは約束しない。
- owner teardown は一括 release transaction。途中で各要求を pop した映像を出さない。
- 通知は確定後の record として配送する。評価中に C# callback を呼んで request set を変えない。

### 5-2. 遷移仕様の決定順

一評価につき、旧 winner / 旧 source と final winner / final source の間に一つの selection transition を作る。
選択結果が変わらなければ作らない。決定理由は trace に残す。

1. View 管理権限による transaction 全体の明示 transition。
2. final winner がこの境界で新規選択を要求した場合、その enter / source-replace spec。
   対象は Acquire、明示 Activate / Promote、選択 source の置換。単なる parameter 更新は含めない。
3. 旧 winner の Release / Disable / ScopeEnd による変更なら、その exit spec。
4. source 不可による退場・回復なら View の source-loss / source-recovery profile。
5. その他の policy 変更等は View の既定 profile。

例えば B の Release と C の新規 Acquire が同境界なら C の enter が勝つ。
B の Release だけなら B の exit で、その時点の有効な下位要求へ戻る。
非 winner に対する exitOverride が全体遷移を上書きすることはない。

### 5-3. ゲーム利用者向け API と Director の出力

§5 の Create / Grant / Acquire は合成ルート・engine adapter の層。
通常の C# 利用者には View と owner に束縛した CameraSession を渡す。
例は **Zen 向け擬似 API** であり、UE または Zen の実装済みメソッドではない。

```csharp
// プレイヤーの寿命に合わせて作る。権限と World は playerCameraService に束縛済み。
using var camera = playerCameraService.StartSession(owner, rigSet, bindings);

// 状態機械 / Director が選ぶ。反復して同じ plan を渡しても遷移を再開始しない。
camera.SetPlan(CameraPlan.Main(PlayerCameraRoles.Follow));
camera.Parameters.Set(PlayerCameraParameters.BoomLength, Distance.Meters(4));

// 照準開始: ownership は同じ Session のまま。
camera.SetPlan(CameraPlan.Main(PlayerCameraRoles.Aim), Transition.Use(aimTransition));

// 会話サービスは配布済みの別 domain 権限を使う。
using var conversation = conversationCameraService.StartSession(dialogueOwner, dialogueRigSet, dialogueBindings);
conversation.SetPlan(CameraPlan.Main(DialogueCameraRoles.TwoShot));
// conversation の終了で、その時点での player Session の出力へ戻る。
```

Director は pose を書かず、slot / rig role / composition / transition intent を plan として返す。
CameraPlan は main composition の選択と、必要なら Session 内の定型 modifier slot を表す。
複数 Rig を合成する場合は weighted blend / additive / ordered override 等の演算を明示し、
単なる「有効 Rig のリスト」の順番から合成方法を推測しない。

`SetPlan` は **完全な desired plan を一つの transaction で置換**する。
新 plan にない旧 slot は退出するが、SetPlan を呼ばなかったフレームに plan が失効することはない。
次の SetPlan または Session 終了まで保持する。毎フレーム publish する Director も利用できる。
この省略・保持規則は Zen の提案であり、UE の非呼出時の挙動を推定したものではない。

parameters の公開書込面は Session.Parameters の Set / Reset に統一し、CameraPlan に別の値 table を持たせない。
公開 key は RigSet の input schema に属し、rig 内部へ明示 binding する。asset の default に対する override は
Reset または Session 終了まで保持し、SetPlan の反復で上書きしない。slot 別入力は schema で名前空間を区別する。
Director が入力値も決める場合は同じ parameter commands を発行し、plan 変更と同一 batch で確定できる。
plan 同一性と instance 再利用に parameter の現在値を含めない。parameter 更新だけでは restart しない。
再初期化が必要な入力は schema 上で区別し、通常更新を拒否して明示 Restart を要求する。
Session は stable な source identity を制御要求へ登録する。内部 Rig 変更ごとに outer Request を置換しない。
通常の Rig 切替は Session 内遷移、別 Session の乗っ取りは View の遷移として区別する。

C# Director はゲームの更新位相で plan を発行し、engine は確定 command を読む。
Camera Evaluate 中に C# を callback しない。C# のゲームルール判断と、Gather 後の追従・衝突計算を分ける。
Session の一括更新は Request の同フレーム適用契約へ合流し、別の即時書込経路を作らない。

子 Session を使う場合は、親 Director が名前付き slot に明示委譲する。
子の作成だけで View の制御権は得られない。評価依存を DAG として検証し、cycle と深さ超過を拒否する。

## 6. 遷移の契約

`CameraTransitionSpec` は profile の ID/版、duration、対応機能、割込み規則を表す。
live transition の clock は View から継承し、spec の独立した設定項目にしない。
公開 API に「前 Entity と次 Entity の二スロット」や「常に snapshot 一個」という内部表現を露出しない。

### 6-0. 初期化と ResolvedTransitionPlan

遷移開始には、入側 Rig の **activation initialization** が必要である。
標準の意味を DefinitionDefault / InheritBaseOrientation / InheritAimTarget / ExplicitInitialState として区別し、
前の合成結果の基底向き、注視対象、明示値をどこまで継ぐか指定する。
「TPS から照準 Rig へ移ると入力角が既定値に戻る」問題は、出力間の補間だけでは解決しない。

初期化は新 instance の最初の評価前に一度だけ行う。通常更新で繰り返さない。
継承するのは公開された初期化入力であり、異なる Rig の damping / joint / input accumulator の
私有 state を無条件にコピーしない。対応不能な初期化は能力検証で拒否し、明示 fallback のみ許す。
再利用 instance の Resume と、新 instance の Initialize / Restart も区別する。
Session 内遷移の seed は旧 Session の main 合成結果、View 制御交代の seed は旧 View の合成結果から取る。
どちらも自分の段の modifier 適用前で、新 instance を含まない結果を確定してから初期化する。
初めて起動する Session に View の seed を渡す場合も、一度確定した入力値として渡し、生の循環参照を作らない。
既存 Session が View 制御へ戻る場合は Resume とし、すべての Rig を再初期化しない。

§5-2 のイベント種別ごとの spec 選択後、初期化・Freeze の対象範囲・blend・割込み・予算を
`ResolvedTransitionPlan` にまとめて固定する。遷移中に条件を再評価して別規則へ切り替えない。
FreezeOutgoing（出側 instance）、FreezeContributors（寄与中の全 instance）、
RebaseFromComposite（現在合成値）は異なる操作として区別する。

spec のルール解決を使う場合、順序は **明示 profile → RigSet の順序付き条件規則 → default profile**。
条件は Gather 済みの source/destination role・tag・離散 context input への純評価。
first-match の rule order を版付き asset に保存し、exact / wildcard の暗黙優先を追加しない。
使用 rule ID、入力条件、profile 版を trace へ残す。任意 C# callback や全ペア表を必須にしない。
Sequence 内の authored blend は外側のこの rule lookup に渡さない。

### 6-1. 標準 profile の意味

| 項目 | 契約 |
|---|---|
| duration | 有限の秒、0 は Cut、負/NaN/∞ は拒否 |
| alpha | 0 → 1。標準曲線は端点一致・範囲内・単調。overshoot を混ぜない |
| 通常の入側 | 評価時刻の Live source |
| 通常の出側 | LiveOutgoing が標準。FreezeOutgoing は明示選択 |
| 位置・回転 | 標準は位置の線形、正規化 quaternion の最短経路補間。行列を lerp しない |
| 割込みの標準 | 現在の合成値から新 source へ再遷移する RebaseFromComposite |
| 到着 | duration 到達で入側の値に厳密に一致し、旧枝を解放 |
| 同 source の更新 | 再遷移しない。source 側の teleport 等は別の カメラカット |
| A→B 中に A を要求 | 現合成値→現在の A へ再遷移。暗黙の時計逆再生はしない |

LiveOutgoing は、旧要求を controller が保持し続けなければ動かないという意味ではない。
遷移が必要な評価状態・不変 asset を保持できる。ただし終了済み owner の gameplay callback を呼ばず、
Entity を所有せず、毎回の binding を検証する。published sample しかない source は最後の値までしか使えない。

出側 source が失われたら、直前の有効な source sample を値として凍結して継続する。
入側 source が失われたら選択をやり直し、現在の合成値から source-loss profile で移行する。
失われた Entity の生ポインタや現在の PP を後から読んで snapshot を再構築しない。

### 6-2. 割込み、速度、状態量

Rebase の基準は **その遷移 scope の合成後、その scope の modifier 適用前**。
Session 内部なら旧 main 合成後・Session modifier 前、外側なら旧 View 合成後・View modifier / constraint 前。
shake を含む最終描画姿勢を保存して同じ shake をもう一度掛けない。
command は旧 composition plan を退役保留にして、評価時刻の切替意図だけを記録する。
Gather で旧・新の必要 source 入力を一緒に取得し、同一 evaluation ID で旧合成を一度評価する。
旧 seed の確定 → 新 instance の初期化 → 新側の評価 → alpha=0 の順に開始する。
同じ dt を新遷移へ再加算しない。
前フレーム値へ巻き戻してから再開始しない。新規遷移の開始時刻はこの評価境界とする。

標準 Rebase は合成段での値の連続性（C0）を保証する。速度の連続性（C1）は保証しない。
また、teleport、投影種別変更、離散パラメータ、source 不連続、hard collision constraint は連続性の例外。
ゼロ時間 Cut は意図した不連続である。

C1 が必要な演出には、速度を含む境界条件を扱う別 profile を設ける。
慣性補正、旧 blend の継続評価などは profile ごとに軌道が異なるため「最適化」と称して差し替えない。
必要な微分情報や source の能力がなければ Unsupported とする。smoothstep だけで C1 を名乗らない。

全 profile は、寄与 source 数・branch 寿命・メモリ予算を定義する。
Rebase でも非線形 PP 合成の式は成長し得るため、pose の状態量だけを計測しない。
容量超過を新規要求の拒否にするか、明示された fallback にするかを profile 契約に含める。
無制限に blend tree を伸ばさず、深さを超えたとき黙って映像を変えない。

OwnerScope 終了・Release・source 消失は容量不足を理由に拒否してはならない。
View は必ず実行できる予算を予約した emergency policy を持つ。標準は次の検証済み source、
なければ initial fallback への Cut とし、BudgetFallback と カメラカット を記録する。
この経路では通常の連続性保証を適用しない。より滑らかな保証が必要な構成は、その機能の予算も予約する。

### 6-3. レンズと座標

- authoring/API の距離・角度・時間の単位を型または明確なフィールド名で固定する。
  既存 CameraComponent の度と CameraState のラジアンは adapter で一度だけ変換する。
- perspective の標準補間空間は `tan(verticalFov / 2)` とし、FOV に戻して出力する。
  焦点距離＋sensor gate を使う physical lens profile は別の意味として識別する。
  両表現を同時に独立設定させず、authoritative な lens model から導出する。
- near > 0、finite far > near。無限遠は tagged value とし、既存 far=0 は内部境界で変換する。
  標準 profile の near / far はともに逆距離（無限遠=0）で補間し、出力を検証する。
  両端で成立する near < far を中間でも保つ。near だけ線形にすると、この関係が逆転し得る。
- orthographic half-height は正値の線形。Perspective ↔ Orthographic は標準 profile の対応外。
  要求時に拒否、または利用者が明示した Cut fallback。投影モデル専用 profile なしに一般補間を約束しない。
  - **実装（#80）**: `CameraComponent` が投影を持つ（`_projection` = Perspective / Orthographic、正射影は
    `_orthographicHeight` = 画面の縦に映る全体の幅〔ワールド単位。横は縦横比から〕と奥行き
    `[_orthographicNearPlane, _orthographicFarPlane]`〔既定 0.1〜1000。near は負も可〕）。adapter（`CameraDirector::SampleSource`）が
    一度だけ半高へ変換する。正射影の深度は線形なので無限遠を許さず、範囲を狭くするほど分解能が上がる。
    投影種別の違う source の間のブレンドは Director がその場で Cut に切り替え（途中の値を作らない。ブレンド中に出側だけが
    投影を変えた場合も同じ）、投影種別が変わったフレームとこの Cut のフレームは `cameraCutSerial` を進める
    （前回の出力から既に進んでいれば = 同じフレームの遷移の Cut・明示の `Cut()` とは二重に数えない）。
  - 正射影で積まない描画: 空・雲（無地の背景）、SSAO、SSR、DOF、モーションブラー、ボリュメトリックフォグ、肌 SSS、髪。
    クラスタのローカルライトは総当たりへ落とす。2D・盤面・カード等の用途ではこの組で足りる前提（足りない用途が出たら個別に直す）。
- 構図維持、pivot 軌道、注視点保持、lens shift は rig / 対応 profile の責務。
- 公開 world-space pose は world 座標規約・origin identity を伴う型にする。
  大規模座標を render 用 float に固定せず、原点移動を姿勢の teleport と混同しない。
  現行 float transform からの adapter は、大規模 World 全体の精度を解決するものではない。

## 7. 評価時計、Sequence、リプレイ

### 7-1. Advance と SampleAt を区別する

`CameraEvaluationInput` は session、evaluation ID、world snapshot version、clock ID、
absolute time、delta、Advance / SampleAt / Reset の mode、frame geometry を持つ。

- Advance は単調時計を使う。View の live selection transition は一つの clock に固定する。
  game-scaled / unscaled の選択は View 構成で行い、要求ごとに異なる時計を混在させない。
- duration / elapsed の精度は公開契約にする。live 時計は double 秒、authored は int64 tick + 有理レート。
  render frame count を時間の代用にしない。
- 同じ evaluation ID の再読出しは状態を進めない。dt=0 は時計を止めるが command の Cut / Release は適用できる。
- 大きい dt で完了時刻を越えれば到着へ収束。負の dt を Advance に渡さない。逆再生は SampleAt の責務。
- 時計変更は Reset または時間写像の明示操作で行う。pause / timeScale の意味を途中で暗黙変更しない。

### 7-2. Sequence adapter

- `CameraChannel` は World 単一キーから **CameraChannel(CameraViewId)** にする。
  SequencePlayRequest に対象 View の binding を持たせる。全プレイヤーの乗っ取りは明示指定。
- EvaluateSequence は現在 tick の camera contribution を返す。境界イベントの Push/Pop 履歴から再構築しない。
- 複数 playback の CameraChannel winner は既存 `(priority, playSerial)` で決める。
  adapter が View への一要求を更新し、区間外 / claimant ゼロで無効化する。
- その要求は View/domain ごとの安定した SequenceSource を指す。CameraCut ごとに
  Request の source identity を A→B と置換しない。shot・blend・playback winner の変化は
  SequenceSource 内部で評価し、外側の live transition は制御の獲得/喪失にだけ用いる。
  playback winner 交代時の内部切替は既定 Cut、別の演出は Sequence の transport 規則に明示する。
- authored なカメラ間の Cut / Blend は SequenceSource 内で絶対 tick から評価する。
  ゲームカメラから Sequence に入る／戻る live transition とは分け、二重に同じ cut をブレンドしない。
- 選択中 Sequence の Seek / scrub は進行中の live selection transition を取り消し、
  指定 tick の authored 結果を直接出力する。live entrance transition を再始動しない。
  Sequence が非選択ならその source 状態だけを更新し、上位要求の表示を奪わない。
  再開の既定は指定 tick から連続再生し entry blend を作り直さないこと。
  再入場を演出したい場合は transport policy の明示操作とする。
  時間不連続を通知し、必要な履歴をリセットする。背景の View 状態を保持するかは transport policy で明示。
- pure authored curve は同じ binding/world snapshot と tick で再現可能。
  damping、物理追従、過去入力に依存する rig には `Seekable / CheckpointReplay / LiveOnly` の能力を区別する。
  任意 tick での正確な評価を要求する product は、対応不能な source を検証で拒否する。
- loop / reverse / pause / scrub の区別を source に渡す。loop の境目が連続か Cut かも product に明示する。

既存 CutsceneModel は「カットのみ」を定める。本案を採る場合も既存 product の意味は変えず、
authored transition を追加した product 版で blend を表現する。

### 7-3. リプレイとネットワーク

選択理由、source の永続 binding、profile ID/版、コマンド順、時計を journal 化できる形にする。
runtime handle を再生データに記録して再利用しない。world input / physics / rig state の再現が必要な
モードは checkpoint と入力記録を別途要求する。カメラ要求の順序だけで過去映像を再現できるとはしない。
camera は原則ローカル presentation。network では必要なゲーム上の意図を複製し、権限・視点対象を検証する。

## 8. Modifier、制約、ポストプロセス

処理順を次に固定し、登録順に意味を持たせない。

```text
Rig-local tracking / composition / effects
  → Session main transition / composition
  → Session modifiers → 完成した source sample
  → View selection transition
  → view presentation modifiers（shake / recoil 等）
  → view final constraints（collision / bounds 等）
  → CameraFrame publication
  → render projection / jitter / XR output derivation
```

modifier は owner scope を持ち、段内の明示 order と ID で決定的に評価する。
input の aim / character control rotation と presentation の姿勢を区別し、
camera の揺れが自動的に照準や actor transform へ書き戻される API にしない。
gameplay が利用する aim 値は、明示された別の評価結果として読む。

各 source の collision 回避だけでは、その間の補間経路の衝突は防げない。
final constraint は確定した query snapshot を使い、修正量と連続性を破った理由を診断へ出す。
camera 評価中に physics / World を書き換えない。hard constraint は C1 より優先する契約とする。

### 8-0. 合成段と部分出力

Gameplay / Cinematic 等の **authority domain** は制御者を選ぶ規則であり、
main / additive / visual 等の **composition stage** は値を計算する順序・演算である。
後者の優先度を上げても前者の権限を奪えない。UE の Layer と Zen の domain を同じ enum にしない。

最終 CameraFrame は完全な値を持つ。一方、その前の CameraEvaluationResult は
typed channels と contribution mask を持ち、FOV だけ書く Rig が姿勢を既定値で上書きしないようにする。
「未指定」「今評価で寄与を宣言した」「前回から値が変わった」は別の状態である。
前回と同値でも今回の寄与は有効であり、前回の mask を無条件に次評価へ持ち越さない。

channel ごとに absolute / additive、座標空間、合成順、blendable / discrete を登録時に宣言する。
input parameters の table を丸ごと output として lerp しない。target handle や Rig 私有状態も補間しない。
対応する公開 scalar/vector output は規定の空間で blend でき、schema 不一致は検証で拒否する。

標準 pose/lens crossfade に入る Main sample は必要 channel を解決済みの完全値とする。
各 Session の main composition は明示基底を持ち、部分 Rig の未指定 channel をそこから補完する。
下位の基底なしに FOV-only Rig を唯一の main として起動する plan は検証で拒否する。
additive の未指定は中立値、ordered override の未指定は no-op とし、default pose の書込みに変換しない。
疎な中間結果の mask と、完全化に用いた基底を診断へ残す。到着時の厳密一致は完全化後の入側 sample に対する保証。

Rig 内 parameter-space の遷移と、評価後の pose-space の遷移を別 profile にする。
例えば肩越し offset を混ぜてから aim/collision を評価する動きと、完成した二つの姿勢の補間は同じではない。
どちらを使うかで映像が変わるため、最適化として相互置換しない。

View 全体の visual modifier 適用前の結果も `ReadBasePose` 等で読み出せるようにする。
これは CameraFrame と同じ publication ID を持つ明示的な別結果であり、後から最終姿勢から shake を引いて推定しない。
必要な gameplay aim とこの base pose の関係はゲームが決め、入力へ自動反映しない。

### 8-1. CameraFrame と PP

CameraFrame は `pose + lens + camera-effect expression/snapshot + continuity + provenance` の確定結果。
`CameraState::sourceEntityRaw` 一個を PP 合成の完全な表現として使わない。

- provenance は「どの要求/source が寄与したか」の診断用。値の合成入力とは分ける。
- camera 固有効果を姿勢と同じ遷移 alpha で合成できる。ただし各 property の補間空間・離散切替規則を守る。
- 最終視点位置で volume/base を解決し、その共通基底へ各 camera leaf の override を適用した結果を、
  遷移の式に従って混ぜる。単に `BlendAll(A, 1-a)` → `BlendAll(B, a)` と順に適用すると
  source の重みと結果が一致しないため、その手順を camera crossfade の定義にしない。
- 未指定フィールドは共通基底へ戻る。線形/逆数/enum/LUT 等の規則は PP registry 側が所有する。
  camera core が Renderer の effect struct を列挙・複製しない。
- RenderIntegration に型消去の effect snapshot / composition adapter を置き、同じ camera composition plan を消費する。
  asset 参照は publication / transition が必要な間強参照を保持し、render thread から Entity を引かない。
- frozen sample は camera 固有 effect の値・mask・必要な asset も保持する。新位置の volume は新たに評価する。
  pose だけ凍結して、消滅済み旧カメラの PP を生 ID から読み直さない。
  Rebase で凍結するのも camera-effect の合成式と各 leaf 値であり、volume を含めた最終 PP 値への
  flatten ではない。共通基底が変わっても、その式を新しい基底に適用できる状態を保持する。

合成表現の圧縮は、全 effect の意味が保存できる場合だけ行う。
非線形・離散効果を含む合成を勝手に flat weight list に変えない。予算と超過規則は §6-2 に従う。

## 9. フレーム位相と描画履歴

### 9-1. 評価依存関係

2026-10-25 から `GameViewportClient::LateUpdate` は `EngineLoop` の **PreRender tick の後**(`FlushPendingDestroys` の前)。
C# の PreRender 位相(カメラ追従)が書いたカメラ Entity の transform を同じフレームで写す(以前は Update 直後で 1 フレーム遅れていた。
PhysicsDisplayInterpolation.md D6)。Sequence Commit と Animation Evaluate も PreRender なので、同フレームのシーケンス／ソケット変化を
取り込める位置になった。

提案する依存関係は次。

```text
gameplay / physics Update
  → Sequence Evaluate + Commit
  → Animation Evaluate + Commit / socket transforms
  → remaining world writers
  → deferred destroy flush / owner invalidation
  → CameraCommitBoundary（commands / owner invalidation / 切替意図）
  → Camera Gather（旧合成と新候補の binding / assets / query snapshot / availability）
  → Camera Evaluate（候補検証・選択 / source / transition / modifier / constraint）
  → Camera Publish（Frame / decision records）
  → render binding / camera-effect resolve / view-dependent LOD
  → CaptureView
  → rendering
```

Camera の source / transition 評価は確定 snapshot に対する計算とし、C# を呼ばない。
同じ PreRender の数値 priority を各所で偶然合わせず、Camera の評価アンカーと依存関係を合成ルートで一元定義する。
binding flush の中に pose 評価を隠さない。最終 view-dependent LOD と effect 解決までには Frame が確定する。
Gather から Publish まで World の構造変更を許さず、worker は不変 snapshot と私有 state にだけ触る。
並列化する場合は output の session / evaluation ID を Publish で検証し、終了済み session の遅い結果を捨てる。

公開境界での検証に加え、Gather 時の resource 解決と各 source の評価結果も検証する。
不正値や能力不一致の候補は当 evaluation の Unavailable とし、定義された順で次候補を試す。
試行は request 予算内で一候補につき一度、source 評価は instance/evaluation ID で共有する。
遷移状態は検証成功まで仮状態に置き、失敗候補へ進めた dt や中間 winner を Publish しない。
全候補失敗、または共通 final constraint 等の失敗では最後の検証済み Frame / initial fallback を使い、
EvaluationFailed を報告する。次回は入力 revision に応じて再試行できるが、失敗を無限ループで処理しない。
effect capture も型別 validator を通し、不正な効果入力はその slot を中立値にして診断する。
render 側で不正 effect を発見して camera の選択状態へ逆向きに書き戻す経路は設けない。

### 9-2. 不連続と temporal history

Frame に View 内単調な `cameraCutSerial` と理由を持たせる。
Cut、Seek、Teleport、投影モデル変更、World/origin の非連続変更などを値として通知する。
各 output は自分が最後に消費した serial と比較し、一度だけ履歴を無効化する。

既存 `ViewportContext::InvalidateTemporalHistory()` と history epoch を再利用する。
標準の不連続は現在の一括無効化契約（行列/TAA/SSR/雲/霧/DOF/露出等）へ接続する。
露出だけ残す等の別動作は将来の明示 reset policy で扱い、既定の意味を黙って変えない。

- source ID が変わっても連続 blend ならリセットしない。
- 同 source でも出力へ寄与する teleport / seek ならリセットする。
  非選択・非寄与 source の Seek は画面の履歴を消さない。source の カメラカット を合成段で伝播判定する。
- 単なる origin rebase は両フレームの座標と履歴を整合させられる場合、不連続にしない。
- output の View 再接続では serial の一致に関係なくリセットする。
- CapturedView は immutable publication を保持。次の simulation による上書きや寿命切れに影響されない。

## 10. 診断・互換性・予算

`ReadDecision(view)` で、全要求の owner label、domain、activation order、enabled/available、
winner/抑制理由、transition reason/profile/clock/progress、寄与 source、constraint correction、
fallback、カメラカット を確認可能にする。「なぜこのカメラか」をログの推測にしない。
通常は compact な現在値を保持し、詳細履歴は有界 ring / capture にする。

互換性の対象は次の三つを分ける。

1. **source API の互換性**: 操作・寿命・結果・エラーの意味。必要なら deprecated adapter を残す。
2. **asset / cooked product の互換性**: schema version と明示 migration。実行時ポインタや handle layout は保存しない。
3. **映像の互換性**: selection / transition profile の意味を版で固定する。
   同じ既存 asset の curve、補間空間、割込み規則を engine 更新だけで変更しない。

native/managed 境界は固定幅の値、明示 size/version、安定した結果コードを用いる。
任意 C++ STL layout / virtual class ABI を C# plugin の永続契約にしない。
未対応版は拒否または明示変換し、未知フィールドを推測して実行しない。

Source の拡張は engine 側の型付き実装・登録で行い、C# は source parameters / published sample を渡す。
editor graph を追加する場合も authored asset → compiled evaluation product の adapter に閉じる。
汎用 graph の内部ノードを最初から公開 API の契約にしない。

View ごとの request 数、active source 数、modifier 数、effect snapshot memory、trace memory に予算を持つ。
超過時の挙動を定義し、silent eviction / hidden allocation storm を避ける。
source の standby は `OnDemand` を既定とし、必要な source だけ明示 `AlwaysEvaluate` を選べる。
OnDemand 再開時の Reset / analytic catch-up / replay 能力は SourceKind 契約で固定する。
これらの限界は profiler で計測する。特定の台数や時間を根拠なく AAA 要件として設定しない。

## 11. API 凍結前に通す契約テスト

通常の setter を写すだけのテストではなく、破綻しやすい操作列と境界を受入基準にする。

| ケース | 必須結果 |
|---|---|
| A Acquire → B Acquire → A Release | B が選択されたまま。遷移の再開始なし |
| A → B → A が先に owner teardown | B は残り、A の終了だけ記録される |
| 非選択 request を毎フレーム Update | activation order / winner 不変 |
| 同じ CameraPlan を反復 SetPlan | Rig instance / damping / 遷移の進行を維持 |
| SetPlan を一フレーム呼ばない | 最後の plan を保持。公開された lifetime 規則どおり |
| 新 plan から slot を削除 | その Rig だけ退出し、残存 slot の状態を維持 |
| 同じ asset を別 Session / slot から使う | 私有 state と parameter 更新が独立 |
| RigRole の割当差し替え / hot-reload | schema 検証と明示 migration / activation。旧 state の誤解釈なし |
| Follow→Aim で向きの引継ぎを指定 | 入側の初回から指定の向き。毎フレームの再初期化なし |
| FOV-only Rig / 同値 FOV の反復寄与 | 姿勢を上書きせず、同値でも寄与を維持 |
| overlay 中に基底を徒歩→乗り物へ変更 | overlay 終了後に現在の乗り物カメラへ移る |
| 同境界 Acquire→Release | 表示されず source の不要な評価も避けられる |
| 同境界 B Release + C Acquire | C の enter spec による一遷移 |
| A→B の途中で C、さらに A | profile に従う C0 / 対応 profile の C1。枝数が予算内 |
| 出側 source の破棄 | 最後の完全 sample から継続。不正参照なし |
| 入側 source の破棄 | fallback/下位要求へ移行。中間で default origin を描かない |
| component 削除→同型 component 再作成 | 古い source が新 component に誤接続しない |
| owner scope 終了・二重 Release | 他要求不変、冪等、安全な結果コード |
| PIE stop/start 後に旧 C# command 到着 | Stale/WrongScope。新 session へ作用しない |
| 別 World で同じ raw EntityHandle | 対象混同を拒否 |
| P1 / P2 / preview の同時遷移 | View 間で選択・時計・状態が独立 |
| 同視点を画面+録画、XR 両眼に出力 | 一評価時刻に一度だけ進行 |
| viewport 再生成・View 再接続 | 意図した View 継続と output history reset |
| authored blend の中間 tick へ直接 Seek | 同入力の連続再生と同じ authored 値。entry blend 再開なし |
| LiveOnly rig を正確な Seek に使用 | validation で拒否。偽の決定性を主張しない |
| pause、dt=0、大 dt、reverse、loop | 各 clock / transport 契約どおり |
| 同 source の teleport / 異 source の smooth blend | 前者だけが該当 output の履歴を一度無効化 |
| shake 中の再遷移 | modifier 二重適用なし |
| A/B の camera PP が違う | 姿勢と規定の alpha で効果が遷移。mask/離散規則も一致 |
| PP 付き出側 Entity を破棄 | 凍結値/asset が生存し、その後解放される |
| Sequence が同フレームの camera transform を更新 | 同フレームの CameraFrame / LOD / CapturedView に反映 |
| malformed lens、NaN、無効 curve | 公開境界で拒否、出力は有限の検証済み値を維持 |
| 長時間連続割込み・source load/unload | 有界メモリ、仕様に従う capacity error / fallback |
| 次 simulation と前 publication の描画が並行 | 値・リソース寿命が安定し World 生参照なし |
| Camera 単体のビルド・評価 | World / renderer / managed runtime なしで実行可能 |
| query provider 不在 / epoch 不一致 | NoHit と区別し、必要能力を持たない Rig は Unavailable |
| Rig product の hot-reload 中に旧 instance が寄与 | 旧 program と必要な resource の寿命を維持 |

選択器と遷移器は renderer なしで操作列を検証する。integration は frame order、PP、history、
native/managed teardown を確認する。映像評価は固定入力の capture と数値 tolerance を併用する。
全 renderer/platform の bitwise 一致を API テストの前提にしない。

## 12. Zen への導入と既存仕様の更新点

本案の採用時には、API と必要な評価境界をまとめて実装し、旧 v0 を正式 API として残さない。
内部実装を段階化しても、所有権・View・適用位相・カメラカット の意味を後付けにしない。

### 12-0. 実装済みの本体（2026-09-22）— 薄い Director と継ぎ目

**方針**: エンジン本体は「View ごとに 1 個の書き手」と「継ぎ目」だけを持ち、Rig / 優先度 / handle /
Session / Director（選択器）は上位パッケージ（§12-1 の `ZnCamera`）に置く。UE 本体の PlayerCameraManager
（ViewTarget + ブレンド）と GameplayCameras プラグインの分担、Unity の Camera と Cinemachine の分担と同じ切り方。
本体が知る順位は「Sequence override > 明示ターゲット > 自動（最初の CameraComponent）> fallback」の固定段だけで、
priority 整数・スタック・OwnerScope・DomainCapability は本体に**無い**。

| 実装 | 場所 | 役割 |
|---|---|---|
| `CameraFrame` | `ZnEngine/Camera/CameraFrame.h` | 確定した視点（CameraState）+ `cameraCutSerial` + 由来 Entity。消費側はこれだけを読む |
| `CameraTransitionSpec` / `BlendCameraStates` | `ZnEngine/Camera/CameraTransition.h` | duration（<=0 = Cut）+ 曲線。位置線形・回転 nlerp 最短経路・離散値は入側（§6-1） |
| `CameraDirector` | `ZnEngine/Camera/CameraDirector.h` | View の唯一の書き手。`SetTarget/ClearTarget/SetOverride/ClearOverride/Cut/Advance`。winner 変化時だけ遷移、同 source 再指定は再遷移しない、出側 Live・消失で凍結、割込みは合成値から再遷移（RebaseFromComposite）、入側消失は自動へ Cut |
| `WorldCameraAttachment` | `ZnEngine/Camera/WorldCameraAttachment.h` | WorldSubsystem。View（`CameraViewId`、0=メイン）ごとの Director を所有。EditorWorld にも登録されるが消費者が無ければ何もしない |
| `GameViewportClient` | `ZnEngine/GameViewportClient.h` | View の消費者。LateUpdate で `Director::Advance` を 1 回呼び Frame を写す。判断・遷移状態を持たない（旧 `GameCamera.h` の `ResolveActiveCamera` は廃止） |
| `IViewportClient::CameraCutSerial` / `ViewportContext::ConsumeCameraCut` | `ZnEngine/IViewportClient.h` / `ViewportContext.h` | 出力ごとに最後に消費した番号と比べ、一度だけ `InvalidateTemporalHistory`（§9-2）。**2026-11-15 から**: viewport が「視点を答える client」を覚え（`ViewportContext::SetViewClient`）、`ExtractFrame` が viewport ごとに、番号（`ViewClient()->CameraCutSerial()` → `ConsumeCameraCut`）と視点（`Camera()`）を同じ client・同じ時点で聞く（以前は EngineLoop が LateUpdate 直後に全 client で消費し、視点は `SetCamera` で覚えさせた `CameraState` へのポインタから読んでいた）。possess/eject の供給元付け替えも無条件で無効化 |
| C# `Camera` | `Managed/ZenManaged/Camera.cs` | `SetTarget(entity, blendSeconds, curve, view)` / `ClearTarget` / `Cut`。interop v21 |
| console | `camera.target <name|-> [sec]` / `camera.cut` | 実機確認用（GameWorld の Director を叩く） |
| Sequence 接続点 | `CameraDirector::SetOverride/ClearOverride` | CutsceneModel §2-7 の override slot。WorldSequenceAttachment 実装時にここを呼ぶ（本体側は完成） |

継ぎ目の契約（上位パッケージが依存してよい面）:
1. **書き手は View ごとに Director 1 個**。上位は「どれを映すか」を Director へ指示し、出力を直接書かない。
2. **source = CameraComponent を持つ Entity**（姿勢は Transform のワールド合成、FOV は度→ラジアン、投影種別と正射影の高さ・奥行きは CameraComponent から、透視の near/far は fallback から）。
   Rig パッケージは「出力用カメラ Entity の Transform/FOV を書く」か、将来の `ICameraSource`（未実装）で Director に値を返す。
3. **不連続は番号**（Frame.cameraCutSerial）。連続ブレンドでは進まず、Cut / 初回 source 出現 / 入側消失 / 明示 Cut() で進む。
4. **Advance は 1 評価時刻に 1 回**。呼ぶのは View の消費者（現状 GameViewportClient::LateUpdate = ゲーム/物理 Update の後）。
5. 本体に**無いもの**: priority / stack / handle / OwnerScope / Domain / Rig asset / 型付き parameter / C1 profile。必要になった時点で
   §12-1 のパッケージ側に置き、本体の継ぎ目は変えない。

テスト: `EngineTests/CameraDirectorTest.cpp`（解決順・ブレンド到着・再指定無遷移・割込み rebase・Live/凍結・入側消失・override 自動復帰・
Cut 番号・曲線・ViewportContext の一回消費・GameViewportClient 経路・投影種別〔カメラが決める・またぐブレンドは Cut・変化で番号〕・
正射影の奥行きの範囲〔BuildRenderView〕）。

| 現在の箇所 | 必要な変更 |
|---|---|
| GameCamera.h: 最初の CameraComponent を走査 | **済（§12-0）**: 削除。CameraDirector の解決順（override > target > 自動）に吸収。自動選択は fallback 段として残る |
| CameraComponent | 定義/レンズを維持。World global な Active/Priority の唯一の制御面にしない |
| GameViewportClient / IViewportClient::Camera() | **済（§12-0）**: GameViewportClient は Director の Frame を読むだけ。IViewportClient::Camera() の mutable 参照は編集側 client（自由カメラ）のために残る |
| WorldSubsystem | **済（§12-0）**: WorldCameraAttachment が View ごとの CameraDirector を所有（CameraRuntime 相当の残り=Session/Rig はパッケージ側） |
| gameplay camera API | View / Session / Director / RigRole と型付き parameters を分離。低水準権限管理は合成ルートへ |
| EngineLoop の LateUpdate | **済（2026-10-25）**: PreRender tick の後で Advance、直後に不連続を各 viewport が消費。C# PreRender のカメラ追従・Sequence/Animation（PreRender）を同フレームで写す（PhysicsDisplayInterpolation.md D6） |
| CutsceneModel §2-6/7/8 | CameraChannel に View を含め、対象指定・一要求 adapter・transport 契約を追加 |
| SequenceProduct | 既存 Cut の意味を保持。authored blend は版付きの別表現 |
| CameraState::sourceEntityRaw | PP の単独選択から provenance/効果合成へ分離。pose/lens は純データのまま |
| PostProcessRegistry / RenderIntegration | source snapshot の capture と camera crossfade の合成規則を追加 |
| ViewportContext::CapturedView/history | **済（§12-0）**: `ConsumeCameraCut`（serial → 既存 history epoch、出力ごとに一回消費）。possess/eject の供給元付け替えも無効化 |

API 公開前の縦切り受入は、分割画面、owner teardown、動く source 間の blend/割込み、
Sequence Seek、PP 遷移、history reset を一つの実機サンプルで通す。
C1 profile や高度な rig editor は独立に追加できるが、未対応機能を公開済みと扱わない。

### 12-1. エンジン機能としての配置

> 2026-10-26: 最初の住人だった SpringArm は C# の同梱スクリプト(`ZenManaged.SpringArm`。SpringArm.md)へ移し、`Engine/Sources/Camera`
> モジュールは削除した。本節の `ZnCamera` の配置案は、評価器(Rig / Session / Director の拡張)を native で持つことになったときのもの。

**`ZnCamera` を独立した native runtime module として設ける。** Engine の一機能として標準提供し、
ゲーム固有の判断と authoring UI は上位に置く。「エンジンに入れる」を既存 `ZnEngine` 一 DLL へ
全実装を集めることとは解釈しない。

| 配置案 | 所有するもの | 境界 |
|---|---|---|
| `Engine/Sources/Camera/Public/ZnCamera` + `Private` | pose/lens、Frame、Plan、型付き parameters、Rig program/instance、View/Session の実行状態、裁定・遷移・modifier・診断 | `ZnCore` に依存。World/Entity、ResourceManager、Renderer、C#、物理 backend を知らない |
| `Engine/Sources/Engine/.../ZnEngine/Camera` + 対応 Private | WorldCameraAttachment、Engine 向け facade、Entity/component binding、owner scope、World 付き handle 検証 | CameraRuntime 一個を World に所有させる。runtime 内の要求・遷移状態を複製しない |
| `ZnEngine` の resource / product 層 | ResCameraRig、cooked CameraRigProduct の読み出し・検証、immutable CameraRigProgram への接続 | Asset の wire format と resource のロード・寿命を runtime から分離 |
| `PhysicsIntegration` | カメラ用 scene query の実装と同期 | Camera の狭い query 契約を実装。World/物理 backend の型を runtime に返さない |
| `RenderIntegration` | camera effects の capture/合成、確定 Frame の描画側への変換 | GPU resource と効果の具象型を Camera へ依存させない |
| `Scripting` / `Managed/ZenManaged/Camera` | native bridge と型付き C# facade | View/Session に束縛した command と確定結果。評価中の managed callback はない |
| ゲーム C# / ゲーム側 native module | Director、ゲーム状態、RigRole の割当、制御 domain の方針 | エンジン API を組み合わせて CameraPlan と要求を発行 |
| `Editor/ZenEditor.Camera`（配置案） | Rig/transition asset の authoring、validation、cook、preview UI | cooked product を生成。preview は同じ runtime を使い、editor graph object を渡さない |
| `Entry` | attachment と adapter の生成・注入、更新順、output 接続 | module を横断する合成ルート |

依存は **`Camera → Engine → Core`** とする（2026-09-22 改訂: 本体の継ぎ目は §12-0 として `ZnEngine/Camera` に実装済み。
`ZnCamera` はその継ぎ目を使う**同梱の標準パッケージ**であり、Engine が Camera に依存することはない。UE 本体と GameplayCameras
プラグインの向きと同じ）。評価器の World 非依存を保つなら、`ZnPhysics`（Core のみ）+ `PhysicsIntegration`（Engine へ結線）と同型に
`ZnCamera`（評価器・Core のみ）+ `CameraIntegration`（Engine の継ぎ目へ結線）の 2 module に分ける。World への結線は本体側に
置けないため、この場合 CameraIntegration が必要になる。PhysicsIntegration / RenderIntegration / Scripting は Engine と必要な
Camera 契約を利用し、Camera から Integration への逆依存は作らない。

これは既存 `ZnPhysics → ZnCore` と WorldPhysicsAttachment の分離に近い。
現在の ZnEngine 自体は RenderCore/AppCore 等に依存しているので、Engine 内のフォルダ分けだけでは
カメラ評価器の独立性をビルドで検証できない。独立 module は、renderer/World/managed runtime を起動せず
契約テストや offline 評価を行えることに具体的な価値がある。

`CameraState` の pose/lens に相当する正典値型は Camera 側へ置き、旧 Engine 側の型は移行 adapter にする。
Camera が旧 `ZnEngine/CameraState.h` を include する循環は作らない。
Entity の由来は Engine が解決する binding/provenance token とし、runtime に Entity 生参照を持たせない。
ResCameraRig は immutable program と必要な backing storage を保持し、評価 instance や publication が
旧版を参照する間は hot-reload 後も寿命を保つ。プログラムの格納形式をゲーム用 API へ公開しない。

### 12-2. ゲーム側に残す判断と拡張境界

エンジンは「どの規則で評価するか」を実装し、ゲームは「このゲームで何を選ぶか」を指定する。

- follow / orbit / boom / damping / framing / collision avoidance / shake は再利用可能な native Rig 処理。
- 「照準中は Aim」「搭乗中は Vehicle」「会話が戦闘より優先する」はゲームの Director または設定。
  domain 名、順序、許可 owner を engine に固定しない。裁定の実行・検証・診断は engine が行う。
- blend の時計・割込み・初期化・補間規則は engine の契約。具体的な duration / curve / profile の選択は
  Rig asset、transition 設定、ゲーム要求から与える。
- Director は C# の通常のロジッククラスでもよく、engine 継承クラスや EntityComponent を必須にしない。
  engine 同梱の C# helper を追加する場合も、同じ公開 API を使う利用者として実装する。
- 新しい計算手法は native Rig/node の登録で拡張する。型 ID、入出力 schema、能力、版を検証する。
  node が World を自由に走査する escape hatch や、C# callback を評価 graph に登録する経路は設けない。
  必要なゲームデータは型付き parameters / binding snapshot / PublishedSample を通す。

公開面は、ゲーム利用者向け View/Session API と native 拡張用の評価契約を分ける。
runtime の evaluator tree、instance pool、遷移の内部表現まで長期互換の対象にしない。
native 拡張は対応 SDK で再ビルドする契約を基本とし、任意 C++ plugin の永続 binary ABI は約束しない。
C# bridge は §10 の固定幅・版付き境界を使い、暗黙の activeWorld に後着 command を転送しない。

### 12-3. World への結線と query の評価時刻

WorldCameraAttachment は WorldSubsystem の Initialize/Deinitialize と World の終了に接続する。
BeginPlay だけを存在条件にせず、editor preview では明示的な評価時計を与える。
EndPlay では World が存続していても play scope と配下の Session/handle を失効させる。
preview scope は別の明示寿命を持ち、再開した play へ旧 handle を引き継がない。
Entry が query/effect adapter と更新依存を注入し、終了時は進行中の評価・publication の必要な寿命を
満たしてから provider を解放する。GameViewportClient は View の選択・接続と確定 Frame の消費を行い、
別の遷移器や Director state を持たない。

流れは `ゲームの command → World/Physics/Animation/Sequence の入力確定・破棄同期 →
Gather → Evaluate → Publish → effect 解決・view-dependent LOD → CapturedView`。
動的な追従対象、socket、collision geometry が参照する時刻を Gather の入力契約に含める。
表示姿勢を使う source に対して solver 時刻の衝突形状を使う場合も、暗黙のずれにせず明示する。

Camera 側には ray/sweep、filter、hit、availability 等の狭い query 契約を置く。
PhysicsIntegration の具象 WorldPhysicsAttachment を Camera/Engine から直接 include しない。
provider は評価 epoch に対して read lease を提供し、評価中の scene 変更を止めるか、本当に不変な
snapshot を供給する。NoHit / Unavailable / Unsupported を区別し、衝突回避必須の Rig へ
provider 不在を「壁がない」と報告しない。

現 WorldPhysicsAttachment の CastRay/CastBox(Collision.md §3-8)は結線の同期点(SyncBindings)の後に
game thread から呼ぶ前提で、並列評価用 snapshot があるとは扱わない。Gather で一度同期し、Evaluate 中は writer を止める
単一 thread の実装から成立させられる。
将来の worker 評価は provider の並列 read 能力を確認した場合に限る。

## 13. 参考資料と本案の位置づけ

ここまでの API・profile・補間量の選定は **Zen 向けの設計提案**であり、他エンジン共通仕様の転載ではない。

### 13-1. UE 公開 API の確認結果

2026-09-22 に **UE 5.8 と表示された公式 API** を中心に確認した。公開 API の説明に基づく比較で、
エンジンソースの実装順序・未記載の割込み挙動を確認したものではない。

| UE の確認できた API・責務 | Zen への判断 |
|---|---|
| [FCameraSystemEvaluator](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Plugins/GameplayCameras/FCameraSystemEvaluator): context stack、root、最終結果、visual 適用前結果 | CameraView の評価器と Session 群を分離。二種類の結果を明示 |
| [FCameraEvaluationContext](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Plugins/GameplayCameras/FCameraEvaluationContext): owner、初期値、Director、子 context | 論理 View とは別の CameraSession を導入 |
| [Blueprint Director](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/UBlueprintCameraDirectorEvaluato-): RunCameraDirector と当フレームの Rig 指定 | 所有権仲裁と Rig plan の発行を分離。非呼出時の挙動は推定しない |
| [UCameraRigAsset](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Plugins/GameplayCameras/UCameraRigAsset): node hierarchy と入退場遷移 | 再利用可能な RigDefinition + 実行 instance + cook 境界 |
| [UCameraRigProxyAsset](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Plugins/GameplayCameras/UCameraRigProxyAsset): concrete Rig を直接参照しない代理 | RigRole → RigSet の対応に置き換え、ゲーム判断を asset から分離 |
| [FActivateCameraRigParams](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/FActivateCameraRigParams): instance 強制、layer、order、transition override | 再選択と Restart、権限と合成段、明示 override を区別 |
| [UCameraRigTransition](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/UCameraRigTransition): 条件、Blend、Freeze、初期向き | ResolvedTransitionPlan に初期化を含め、条件を開始時に確定 |
| [InitialOrientation](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/ECameraRigInitialOrientation): 前の向き・注視対象等の継承 | 出力補間とは独立した activation 契約を追加 |
| [GameplayCamerasPlayerCameraManager](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/AGameplayCamerasPlayerCameraMana-): persistent Rig の instance ID と解除、多数 Rig/Actor の blend | game-facing Session API と内部評価器を分離。二カメラ固定の公開モデルにしない |
| [FCameraPose](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/FCameraPose): 変更部分の合成 | 疎な中間結果と完全な最終 Frame を分離 |

UE の API 名をそのまま長期安定契約とはしない。
[UActivateCameraRigFunctions](https://dev.epicgames.com/documentation/unreal-engine/API/Plugins/GameplayCameras/UActivateCameraRigFunctions)
は 5.7.0 で deprecated と記載されている。global に現在の camera system を探す入口より、
View / Session に束縛した入口を Zen の中心にする。
UE の transition lookup の詳細順序、厳密な C0/C1、activation を省略した次フレームの挙動は、
今回の公開資料だけでは確定していない。本案の規則を UE と同一と主張しない。

- [UE Gameplay Camera System overview](https://dev.epicgames.com/documentation/unreal-engine/gameplay-camera-system-overview):
  Rig / Director / Transition の分離の参考。参照時点で Experimental と明記されており、成熟度の証明には使わない。
- [UE FViewTargetTransitionParams](https://dev.epicgames.com/documentation/en-us/unreal-engine/API/Runtime/Engine/FViewTargetTransitionParams):
  LockOutgoing を遷移の選択肢として扱う参考。
- [Cinemachine Camera](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineCamera.html):
  Live な出側と Freeze When Blending Out を区別する参考。
- [Cinemachine Blender Settings](https://docs.unity3d.com/Packages/com.unity.cinemachine@3.1/manual/CinemachineBlending.html):
  Default Blend / ANY CAMERA / 個別規則の区別。N×N 全組指定は必須ではない。
- [O3DE ViewportContextManager](https://docs.o3de.org/docs/api/gems/atom/class_a_z_1_1_r_p_i_1_1_viewport_context_manager):
  viewport ごとの view group 管理の参考。Zen ではさらに論理的な制御 View と描画先を区別する。
