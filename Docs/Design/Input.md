# 入力(アクション層)の設計

## 方針

- **評価とデバイス層は C++**(`Engine/Sources/Input` の `InputSystem`)。アクション登録・マッピングコンテキスト・
  修飾子・トリガー・優先度と consume の調停・パッドポーリング・キーボード/マウスの供給は全部ここ。
  消費者はゲームスクリプトだけでなく、エディタのビューポート(パッドナビ)・ゲーム UI(`UiNav`)・将来の
  デバッグメニュー/プラットフォーム固有処理も同じ層を使う。スクリプト VM が無くても入力は成立する。
- **バインド定義はアセット**。`InputAction`('INPA': 名前+値型)と `InputMappingContext`('INMC': priority+
  バインド列。バインドは InputAction をアセット参照で指す)。GUID が同一性なので名前を変えても参照は壊れず、
  コンテキスト単位で所有者(チーム/機能)ごとにフォルダを分けられる。cook は MaterialInstance と同じ「畳む」方式で、
  参照先 InputAction の名前と型を product に複製した**自己完結の ZPRB**(`InputMappingContextProduct`)を焼く。
  ランタイムは InputAction を別ロードしない(出荷ビルドの「ロードは依存連鎖を持たない・決定的」原則)。
- **「積む既定コンテキスト」はレベル/プレハブ側の `PlayerInputComponent`** が決める(プロジェクト設定ではない)。
  `{ contexts[] }` を Player プレハブ(徒歩/乗り物/観戦で差し替わる)やタイトル画面のメニュー用エンティティに付ける。
  `WorldInputAttachment` がそれを**要求**として調停者(下)へ宣言し、**誰が持つかは操作者(`GameSession.Possess` / `AttachInput`)
  だけが決める**(UE の憑依と同じ。コンポーネントにプレイヤー番号は持たせない = 2026-10-26 に旧 `playerIndex` を廃止)。
  レベルごとに入力構成を変えられ、PIE(複製 GameWorld)とスタンドアロン(cooked)が同じ経路になる。
- **既定コンテキストの積み降ろしは調停者(`InputArbiter`)が 1 か所で行う**(2026-10-26)。「誰が(World × Entity)どのプレイヤーに
  どの文脈を要求しているか」の表を持ち、(プレイヤー, 文脈)の参照数で `PlayerInput` のマッピング集合へ積み降ろしする。
  Play 開始の走査と Possess の結線という 2 本の経路は、「供給元の活性(Play)」「要求(Ready 〜 破棄)」「割り当て(Possess)」の
  3 つの入力が調停者の中で 1 つの実効プレイヤーに畳まれる形に置き換えた(§調停者)。
- **C# は「読む」と「コンテキストを切り替える」の 2 つだけ**。`Input.GetAction("Move")` は毎フレームの
  スナップショット(FrameContext)を読むだけで境界横断ゼロ。`Input.SetContextActive("Menu", true)` /
  `Input.SetContextActive(ResourceIdRef<InputMappingContext>, true)` は native の `InputMappingSet` へ名前/id を
  渡すだけで、定義の登録や評価は C# に持たない。

## 構成

| 部品 | 場所 | 役割 |
|---|---|---|
| `PlayerInput` | Input | **ローカルプレイヤー 1 人分**=評価器 `InputSystem` + `InputMappingSet` + デバイス割り当て(`PlayerInputDesc`: keyboardMouse / gamepadMask)。評価もコンテキストもプレイヤー単位。割り当てパッドはプレイヤー内でローカル 0.. に詰め直す(バインドの `@<index>` はローカル番号) |
| `InputSystem` | Input | アクション評価の本体。コントロール値 → コンテキスト(priority 順)→ バインド評価 → アクション状態 |
| `KeyboardMouseBridge` | Input | ウィンドウのキー/マウスイベントを記録。キー/ボタンは「このフレームの変化」、マウス軸(移動量/ホイール)はフレーム内累積。`ApplyTo(system)` で各プレイヤーの InputSystem へ同じ内容を書き、全員へ配った後 `EndFrame()`。イベント非消費。フォーカス喪失で全解放 |
| `InputSettings` / `ParseControlId` | Input | ランタイムの定義(actions+contexts。product から起こす)。`ParseControlId` がコントロール名文字列を解決(文法の真実は C++ 1 箇所) |
| `InputMappingSet` | Input | `AddContext(desc, actions, activeByDefault)` / `RemoveContext(id)` で名前/id 付きコンテキストを所有し、名前または id で積み降ろし。`ActivateDefaults` / `DeactivateAll`(possess/eject) |
| `PlayerInputRegistry` | Input | ローカルプレイヤー台帳(EngineLoop 所有。`Add(desc)` / `Get(i)`)。調停者が積み降ろしする先 |
| `InputArbiter` | Input | **調停者**(EngineLoop 所有。プロセスに 1 つ)。供給元(`AddSource` / `SetSourceActive`)× 要求(`SetClaim` / `RemoveClaim`)× 割り当て(`AssignPlayer` / `ReleasePlayer`)→ 実効プレイヤーを決め、(プレイヤー, 文脈)の参照数で `InputMappingSet` へ `AddContext` / `RemoveContext`。`DescribeClaims` で要求の一覧(診断) |
| `InputMappingContextProduct` | Engine/Assets/Products | product 宣言(ZNSTRUCT(Product, CsWriter))。actions/bindings/modifiers/triggers の平坦配列+索引範囲 |
| `ResInputMappingContext` | Engine | 'INMC' の Resource(純データ)。product → `InputSettings`(contexts=1)。control 不正はロード失敗(fail-loud) |
| `PlayerInputComponent` | Engine | `{ contexts: TArray<TResourcePtr<ResInputMappingContext>> }`。「この Entity を操作する人に積む文脈」。誰が持つかは持たない(Possess / AttachInput が決める)。反射で DetailPanel 編集 |
| `WorldInputAttachment` | Engine(per-world) | 結線層(`WorldBindingSubsystem`)。Ready で Entity の要求を調停者へ宣言(`SetClaim`。文脈の資産をピン)、コンポーネント変更で作り直し、破棄で消す。BeginPlay / EndPlay = 供給元の活性 / 非活性。`AssignPlayer`(Possess)/ `ReleasePlayer` は要求の持ち主の上書き。未ロード参照は警告して飛ばす |
| `EngineLoop` | Entry | registry の所有者(0=メインビューポート=キーボード/マウス+物理パッド 0)。物理デバイスはフレームに 1 回採り、各プレイヤーが自分の割り当て分を流し込んで評価。`PossessGameView(true)` でプレイヤー 0 の `ActivateDefaults`、`false` で `DeactivateAll` |
| `ScriptHost::SetInputContextHandler` / `SetInputContextByIdHandler` | Scripting | C# `Input.SetContextActive` の届け先(名前/アセット id。Scripting は Input 非依存のまま関数ポインタで結線) |
| `ZenEditor.Input` | Editor(C#) | `InputActionAsset` / `InputMappingContextAsset`(反射 DetailPanel で編集。専用の編集画面は無く、型別エディタ未登録のアセットの既定 = `DetailsFallbackAssetEditorProvider` が共通の詳細パネル編集タブで開く。2026-10-26 までは仮窓しか出ず編集できなかった。Control は文字列(`Key.UpArrow` 等。名前の真実は C++ `ParseControlId`)で、型付きピッカーは未)、`InputMappingContextCooker`(Include 依存で InputAction を開き畳む。RuntimeUsesCookedOutput=true)、`zen migrate-input`(旧 Input.json → アセット) |

## 調停者(InputArbiter。2026-10-26)

既定コンテキストを「積む / 降ろす」のは調停者だけ。入力は 3 つで、出力は要求ごとの**実効プレイヤー**(無し = 積まない)。

| 入力 | 誰が | 意味 |
|---|---|---|
| 供給元の活性 | `WorldInputAttachment::BeginPlay / EndPlay` | Play 中だけ積む。編集中の World の要求がエディタのパッド操作(プレイヤー 0)を奪わない。非活性にした時点で割り当ても捨てる(次の Play は既定から) |
| 要求 | `WorldInputAttachment::Bind / Unbind`(Ready 〜 破棄) | 「この Entity を操作する人にはこの文脈を積む」。コンポーネントの変更で作り直し(割り当ては保つ)。要求だけでは積まれない |
| 割り当て | `GameSession.Possess`(Body)/ `AttachInput`(メニュー・Experience の参加者用)→ `AssignPlayer`、Release / `DetachInput` → `ReleasePlayer` | 持ち主を決める唯一の口(UE の憑依)。同じ Entity を Possess と AttachInput の両方で持たない(`BodyTaken`) |

- 実効プレイヤー = 活性 ∧ 割り当てがある ∧ そのプレイヤーが存在する(存在しなければ無し・警告)。
- 実効プレイヤーや文脈が変わるときは**新を先に積んでから旧を降ろす**(乗り換えで共通文脈が途切れない)。
- 旧(〜2026-10-26): Play 開始時の `ComponentsOf<PlayerInputComponent>` 走査 + Possess の `BindEntity` という 2 本の経路が、同じ参照数の表に
  別々に書いていた。Play 中に湧いた Entity は Possess されない限り積まれず、コンポーネントの `playerIndex` と Possess の番号という
  2 つの真実があった。調停者の導入時に一度「既定のプレイヤー(-1 = 操作者が決める)」を残したが、持ち主の決め方が 2 系統になり
  Release の非対称(既定へ戻らない)を生むので同日に廃止。レベルに置いたメニュー用 Entity は `GameSession.AttachInput` で積む(コード起点 = UE と同じ)。
- 他エンジンとの対応: 文脈をプレイヤー(LocalPlayer)側が持つのは UE、要求をコンポーネントのデータで置くのは Unity に近い。どちらにも無い
  「編集中も Entity が居る World」のために、活性(Play)を調停者の入力にした。
- テスト: `InputTests/InputArbiterTest`(3 軸の畳み込み)、`EngineTests/WorldInputAttachmentTest`(Ready / Play / Possess / 変更 / 破棄)、
  `ScriptingTests/ScriptGameSessionTest`(C# の Possess 往復)。

配送順(ウィンドウイベント): ImGui → ゲーム UI → スクリプトの生キー記録 → **KeyboardMouseBridge** →
ViewportClientList(編集側/実行側 client)。UI が消費した入力はアクション層へ届かない。
実行モード中は `GameViewportClient` が担当ビューポートの入力を全消費するので、編集操作へは流れない。

## アセット

- `InputActionAsset`: `Name`(C# が引く名前。ハッシュ FNV-1a32)/ `ValueType`(Bool | Axis1D | Axis2D | Axis3D)。
- `InputMappingContextAsset`: `Name`(空=ファイル名)/ `Priority` / `Bindings[]`:
  `Action`(AssetId&lt;InputActionAsset&gt;)/ `Control`(文字列)/ `ScaleX,Y,Z` / `Modifiers[]{Kind,P0,P1}` /
  `Triggers[]{Kind,Threshold,Duration}` / `Consume`。
- `Control` の文法: `Key.<名前>` / `Mouse.<Left|Right|Middle|Extra1|Extra2>` / `MouseAxis.<X|Y|WheelX|WheelY>` /
  `Gamepad.<ボタン>[@index]` / `GamepadAxis.<軸>[@index]`。名前は列挙子名(大文字小文字非依存)、index はプレイヤー内の
  ローカル番号。cook は文字列をそのまま焼き、C++ のロード時に検査する(不正=ロード失敗=再 cook 対象)。
- 列挙の数値契約: C# `InputValueType` / `InputModifierKind` / `InputTriggerKind` は C++ `InputActionValueType` /
  `ModifierKind` / `TriggerKind` と同じ並びで宣言する(product に uint8 で焼く)。
- キー(Bool=x)を Y 成分へ流すには `ScaleX` + `SwizzleYX`。**同一アクションへ複数バインドを合成する(WASD/スティック)
  ときは `Down` + `Threshold 0` を明示する**(既定の閾値 0.5 だと弱い入力が「値だけ上書き」経路に落ちて加算が壊れる)。
- `Consume`: 既定 true。false にすると低優先度のコンテキストにも同じコントロールが届く。
- マウス軸の値は「そのフレームの移動量(px)/ノッチ量」。C# 側で dt を掛けない。パッド軸は `Scale` で px 相当に揃える。
- 既定コンテキストの指定は `PlayerInputComponent`(レベル/プレハブ)。持ち主は `Possess` / `AttachInput`。状態依存(メニュー/乗り物)は C# から切り替える。
- 移行: `zen migrate-input <Input.json> /Game/Input --project <.znproj>` が旧 JSON を `IA_*` / `IMC_*` アセットへ変換する
  (Sandbox は変換済み=`/Game/Input`。JSON ローダは削除済み)。

## C# 側

```csharp
Vector2 move = Input.GetAction("Move").Axis2D;          // player 省略=0(メインビューポート)
Vector2 move2 = Input.GetAction("Move", player: 1).Axis2D;
if (Input.GetAction("Jump").IsTriggered) { ... }
Input.SetContextActive("Menu", true);                   // 次フレームの評価から効く。積まれたことの無い名前は false
Input.SetContextActive("Menu", true, player: 1);
Input.SetContextActive(MenuContext, true);              // ResourceIdRef<InputMappingContext>(アセット参照で確実に指す)
```

スナップショットは全プレイヤー分を 1 バッファで渡し(`ScriptActionState.player`)、C# は (player, nameHash) で引く。

## プレイヤー(ビューポート)単位

- 分割画面/追加ペインは `EngineLoop::AddPlayerInput` でプレイヤーを増やし、そのビューポートの client が番号で読む
  (現状はメイン=0 だけを配線。ペイン側の結線は未)。ゲーム UI のナビ(`UiNav`)とエディタのパッドナビはプレイヤー 0。
- キーボード/マウスは `PlayerInputDesc.keyboardMouse` を立てたプレイヤー全員へ同じ内容が配られる(共有デバイス)。
- パッドの物理番号→プレイヤーの割り当ては起動時固定(0 → プレイヤー 0)。ホットプラグ時の自動割り当て/
  「押したパッドが自分のもの」は未実装。

## 未実装・注意

- リバインド UI / キー表示(グリフ)/ コントロールスキーム切替。
- カーソルロック/非表示(HAL 未追加)。マウス旋回は `LookEnable`(右ボタン)でゲート。
- アセット変更の反映: コンテキストは play 開始時に積み直す(play 中のホットリロードは未対応)。
- play 中に生成されたエンティティの PlayerInputComponent は Ready で要求になり、Possess / AttachInput で持ち主が決まるまで積まれない。2026-10-26 の調停者で Play 開始の走査と Possess の 2 経路を 1 本に。
- 型付きコントロールピッカー(列挙から選ぶ UI)は未。今は文字列を書く。
- 検証: InputTests 15 / EngineTests(WorldInputAttachmentTest・InputMappingContextCookedTest=Sandbox の cooked を実読)/
  ZenEditor.Tests InputAssetTests 3 / ScriptingTests 26(interop v19)/ standalone `--play` exit 0。
  Player エンティティ+PlayerInputComponent を置いた実機目視は未。
