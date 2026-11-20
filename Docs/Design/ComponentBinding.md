# コンポーネントの結線層(描画の Extract 契約から始めて、物理・アニメへ同じ契約を敷く)

作成: 2026-10-25。状態: **設計(実装前)**。
対象: 純データのコンポーネントを描画・物理・アニメ・カメラの実体へ結び付ける層の**共通契約**。
描画から整理し(§1〜§3)、同じ契約を物理・アニメへ敷く(§4〜§5)。
関連: `RenderThread_WorldPartition_FastGeo_Review.md` §7(Extract の同期点・write gate・所有 packet。**描画スレッド化の正本**。本書は重複して書かない)/
`RenderBinding.md`(描画の結線層)/ `EntityCreationAndValues.md` / `EntityLifecycle.md`(Attach 方式・未着手)/ `DeferredDestroy.md` / `WorldTypeIndex.md` /
`PhysicsDisplayInterpolation.md`(発端)。

## 0. 目的と範囲

Zen のコンポーネントは純データで、「いつ実体を作るか・値が変わったらどう反映するか・いつ壊すか」は外の結線層が持つ
(描画 `RenderSceneBinder`、物理 `WorldPhysicsAttachment`、アニメ `WorldAnimationAttachment`、カメラ `WorldSpringArmAttachment` …)。
この分担は正しい(§6)。問題は**結線層ごとに契約が暗黙で、穴の場所が違う**こと。発端は #99 の `Interpolate` プロパティで、Play 中に
書き換えても効かず、調べると質量・摩擦も同じで、さらに「Ready の後に足した剛体は結線されない」穴も見つかった(§4.1。テストで確認)。

計画の前提(ユーザー決定 2026-10-25): **描画はフレームを重ねる**(sim N+1 ∥ 描画 N)。Extract 以降はゲームスレッドから独立し、
描画が読むデータはゲーム側の World から切り離した所有物にする(複数バッファ)。重ね方・スレッドの所有・packet の設計は
`RenderThread_…Review.md` §7-3 / §7-4 のとおりで、本書はそこに**結線層側から**要るものだけを足す。

本書で決めること:
1. 描画の Extract で結線層が守る契約を、既に動いている形(mark → flush → feature へ差分反映)の上に**形式化**する(§1〜§3)。
   足すのは「変更の種類(ChangeKind)」と「変更の多消費者化」と「`PrimitiveComponent` 基底を入れる条件」の 3 つ。
2. 同じ契約を物理・アニメへ敷き、Ready 後の追加・結線後のプロパティ変更の穴を塞ぐ(§4〜§5)。

## 1. 描画の現状(確認済み。これが契約の土台)

| 提案される形(他エンジンの語彙) | Zen の今 |
|---|---|
| コンポーネントに dirty を立てる(`MarkRenderStateDirty`) | `EntityComponent::MarkChanged`(全セッター・reflection 適用・物理の書き戻し・C# 書き込み・`AddComponent` が呼ぶ。フレーム内 dedup。`ChangePropagation::Subtree` で子孫へ波及) |
| Extract フェーズ | `FramePhase::Extract` = 遅延破棄 flush → `FlushChangedEntities` → skinned palette → `Uploads.Flush`。World → 描画の唯一の同期点。`RenderSceneWriteGate` が窓外の書き込みを計数・描画中は assert(§7-1) |
| Binder が FeatureProcessor へコピー | `RenderSceneBinder::SyncEntity` → `IComponentRenderBinder::Sync` → `MeshFeature` / `LightFeature` の保持型レコード(slot_map + handle)へ upsert。binder は Feature を呼ばず、順序のあるコマンド列(`RenderCommandList`。`context.commands.Push`)に積む。全種類が移行済み(RenderThread_WorldPartition_FastGeo_Review.md §7-7) |
| 入力スナップショット | `ViewportContext::CapturedView` / `DebugDrawQueue::PublishFrame` / `GizmoDrawState`(§7-2) |

つまり「dirty → Extract → feature へ差分」は実装済みで、**保持型 + 差分**(全量コピーしない)が Zen の選択。重ねる段で変わるのは
「差分の受け渡しが packet になり、適用側が World を読まない」こと(§7-3 末尾の実装計画)。本書の §2 はその packet の**入力側**(結線層)の契約。

不足(本書で足す):
- **変更の種類が無い**。`SyncEntity` は entity 全体を再導出する(transform だけ変わっても mesh / material の upsert まで走る)。
  §7-3 の「再導出粒度」未決項目。
- **変更の消費者が 1 つ**。(当時の)`World::TakeChangedEntities` は binder が引き取ってクリアする。物理・アニメは同じ変更を知れない(§4)。
  → §5 の 1〜2 で解消済み(2026-10-25。sink ごとの未消費表。従来リストは撤去)。
- **描画されるコンポーネントの共有フィールドが無い**。影を落とす・描画レイヤ・境界の上書きなどを足す場所が決まっていない。

## 2. 決定(描画)

| # | 決定 | 理由 |
|---|---|---|
| R1 | **dirty の印はコンポーネント汎用の `MarkChanged` のまま**。描画専用の `MarkRenderStateDirty` をコンポーネントに置かない | UE がそれを持つのはコンポーネントが SceneProxy を所有し作り直しの責任があるから。Zen のコンポーネントは実体を持たない(D1 = `RenderBinding.md` §1)。同じ印を描画・物理・アニメが各自の同期点で読む方が得(R3) |
| R2 | **変更の種類 `ChangeKind` を印に持たせる**: `Transform`(姿勢だけ)/ `Fields`(値)/ `Structure`(コンポーネントの追加・削除・資産の差し替え)。`MarkChanged(ChangeKind)` のビット和。既定(引数なし)= `Fields`。**伝播範囲(Entity / Subtree)は Kind と独立の軸**: Subtree は「Transform ビットが立った」「親替え」「Transform の削除」で立ち、他のビットが混ざっても消えない(子孫は常に Transform の再導出を受ける。自分の entity だけが Fields / Structure の再導出を受ける) | Extract の費用を分ける。Transform だけなら binder は `SetTransform` packet 1 つ、Fields なら upsert、Structure なら作り直し。重ねる段では Extract の長さがそのまま sim の待ち時間になるので、ここが性能の効き所。今の `ChangePropagation::Subtree` は World が独立に保持している(`_subtreeChangedEntities`)ので、この独立性は現実装の形を保つ(Codex 設計 1 巡目: 混合 Kind で子孫の姿勢更新が消える反例) |
| R3 | **変更の多消費者化**: `World::SubscribeChanges(ChangeSink&)`。sink ごとに**未消費の表** `(Entity → 記録)` を World が持ち、MarkChanged は全 sink の表へ「無ければ挿入・あれば併合」する。各 sink は自分の位相で表を引き取ってクリアする。**dedup は sink の未消費表の単位**(コンポーネントの `_changedTick` では無い): sink A が消費した後に同じ tick で再変更されても、A の表へ再挿入される。描画の binder はその sink の 1 つ(移行。挙動不変)。**記録は部品ごと**(2026-10-25 追記): 1 件 = Entity + `kind` の OR + `subtree` + **変わったコンポーネントの列挙**(`ComponentHandle::serial` → その部品の Kind)。印はコンポーネントが付ける(`MarkChanged` は自分の handle を添える)ので記録も同じ粒度にする。部品を特定できない変更(親替え・`DestroyComponent`・可視性・`World::AddChangedEntity`)と列挙の上限(6)超過は `entityWide`(全部品が `kind`)。消費者は `KindFor(serial)`(None = 触らなくてよい。Entity の Transform ビットは全部品に波及)/ `ComponentChanged(serial)` で引く | 位相が違う消費者(物理 = Update、描画 = Extract)が 1 本のリストを共有すると、消費と消費の間の変更を取りこぼす。sink ごとの表なら漏れない。現実装の「同一 tick は 1 回だけ積む + 消費直後に tick を進める」は単一消費者の形で、複数の消費点があると成立しない(Codex 設計 1 巡目)。費用は MarkChanged ごとに sink 数ぶんの表参照(sink は 2〜3 個)。部品ごとの記録: 初版は従来の Entity 集合をそのまま引き継いで Entity 単位にしていたが、印の粒度より粗く、ライトの色を変えると同じ Entity の剛体の署名計算とメッシュの upsert が走った。列挙はポインタでなく serial(物理の sink は次フレームの Update 先頭で消費する = 遅延破棄された部品のポインタは死んでいる) |
| R4 | **`PrimitiveComponent` 基底は、最初の共有フィールドを足すときに入れる**(空では作らない)。範囲 = 境界を持ち draw される物(Mesh / Skinned / Groom / Terrain / Ocean / PlacedInstances / Effect)。Light / Sky / Fog / Decal / Probe は含めない | 今は `MeshComponent` 以外の描画コンポーネントが全部 `EntityComponent` 直下で共有フィールドが無い。候補 = 影を落とす・受ける、描画レイヤ / ステンシル、境界の上書き、LOD バイアス、可視性の上書き。基底が出来たら可視性の漏斗とピッキングはそこで扱える |
| R5 | **Extract の契約**(結線層側): (a) 結線層は Extract の窓の中だけで描画側へ書く(= packet を積む。§7-4)。(b) 窓の中で World を読み、窓の外では描画側のものを読まない(結果は結果キュー。§7-3 の 5)。(c) packet は値と所有 payload だけ(World / Component / ResourceManager への参照を載せない)。(d) 読み取り専用の抽出にする = `Sync` 内のコンポーネント書き戻し・GPU 資産解決・ハンドル即時取得(§7-3 の 8)を Extract の外へ出す | 重ねる段の完了基準(§7-3「適用側が World/Component/ResourceManager を読まず packet と描画側状態だけで完結」)を結線層の側から書いたもの |
| R6 | **Extract の並列化は R2 の後**。Transform だけの entity は並列に `SetTransform` packet を作れる(読み取り専用なら)。Structure の entity は直列 | R5(d) が済めば entity 単位で独立。セル一括投入(WorldPartition)で同期点が伸びる対策 |

### 2.1 `ChangeKind` の付け方

| 書き手 | Kind |
|---|---|
| `TransformComponent` のセッター / 物理の書き戻し / SpringArm / ギズモ / C# `SetLocalTransform` | `Transform` |
| それ以外のセッター / reflection 適用(`ReadComponentValues`) | `Fields` |
| `Entity::AddComponent` / `DestroyComponent` / 資産の差し替え(`ResourceRef` の guid 変更)/ 資産 Ready・Reload | `Structure` |
| `World::SetParent` / `TransformComponent` の削除 | `Transform`(+ Subtree)。親替えは子孫のワールド姿勢が変わるだけで、構造の再導出は要らない |
| `World::AddChangedEntity`(明示) | 引数で指定 |

reflection 適用は書いたフィールドが何かを知っている(`fieldId`)が、Transform 以外を区別する価値は今は無い。`Fields` でよい。

### 2.2 binder 側の受け方

`IComponentRenderBinder::Sync(component, state)` に `ChangeKind` を渡す。binder は
- `Transform` だけ: `SetTransform` packet(mesh / light / decal / probe)。資産の解決・upsert は走らない。
- `Fields`: 今の upsert(値の差し替え)。
- `Structure`: 作り直し(Release + 再 Sync)。
を選ぶ。core(`RenderSceneBinder`)は記録の `KindFor(部品)` を各 binder に渡す(変わった部品の binder だけが Fields を受け、触られていない部品は
binder を呼ばず追跡だけ保つ。Transform は全部品に効く。`entityWide` なら全部品に `kind`)。**子孫への波及は Subtree の印で決め、Kind の混合に依らない**:
Subtree が立った entity の子孫は Transform の再導出(`SetTransform`)を受け、Fields / Structure の再導出はその entity だけ。
**既定は今の挙動(全部 Fields 扱いで entity 全体を再導出)**で、binder が Kind を見るようになった型から効く。

## 3. World 側の変更(描画・物理の両方が使う)

- `World::SubscribeChanges(ChangeSink&)` / `Unsubscribe`(RAII。observer と同じ契約: dtor で解除、World dtor は通知しない)。
  World は sink ごとに未消費の表 `(Entity → Kind, Subtree)` を持つ(所有は World。sink は `Take(表&)` で丸ごと引き取る = swap)。
- `EntityComponent::MarkChanged(ChangeKind kind = ChangeKind::Fields)`: 全 sink の表へ「無ければ挿入・あれば OR」(R3)。
  `GetChangePropagation() == Subtree` なら Subtree の印も立てる。`_changedTick` は残す(ネット / セーブの遅延消費者用。R3 の dedup には使わない)。
  同じ tick の 2 回目以降も表参照は走り、表に既にあれば Kind を OR、消費されて無ければ再挿入する。費用が見えたら sink 側の表を entity index の密なビット列にする。
- 既存の `_changedEntities` / `_subtreeChangedEntities` / `TakeChangedEntities` は、`RenderSceneBinder` を sink に移した後に撤去する(移行中は両立)。
  **撤去済み(2026-10-25)**: `World::AddChangedEntity` は `RecordChange` だけ。`MarkChanged` は sink の表へ積み、`_changedTick` に最終時刻を写す。
  `CurrentChangeTick` / `AdvanceChangeTick` はフレームの区切り(`GetChangedTick == CurrentChangeTick` = 今フレーム書かれた)として残る。
- `World::IsReady(EntityHandle)`: `NotifyEntityReady` で立てる(Attach 方式では Attach で立つ)。§4 の D5 が使う。

## 4. 物理・アニメへ同じ契約を敷く

### 4.1 監査(2026-10-25。コードとテストで確認)

○ = 処理する、× = 処理しない(穴)、△ = 別の仕組みで代替、− = 関係ない。

| 結線層 | Ready(完成) | Ready 後の Added | Removing / Destroyed | プロパティ変更 | 資産待ちの再試行 | 編集中 / Play 中 |
|---|---|---|---|---|---|---|
| `RenderSceneBinder` | ○ | ○(`AddComponent` が MarkChanged → flush) | ○ | ○(MarkChanged → Extract。entity 全体を再導出) | ○(Unresolved → 資産イベント) | 常に同期 |
| `WorldPhysicsAttachment`(調査時。2026-10-25 に基底へ移行 = §5 の 4) | ○(`BindEntity`) | **×**(Added を観測しない。テスト: 結線数 1 → 1) | ○ | **×**(結線時に 1 回読むだけ。質量・摩擦・反発・`Interpolate`・形状すべて。テスト: `SetInterpolate(false)` 後も補間されたまま) | ○(`PollBindings`) | 結線は常に、Step は Play 中 |
| `WorldAnimationAttachment`(調査時。2026-10-25 に基底へ移行 = §4.5) | ○(`BindEntity`) | ×(Added を観測しない) | ○ | 結線時に写す値は無い(全部 Gather が毎回読む) | − | 常に評価 |
| `WorldInputAttachment`(調査時。2026-10-26 に基底へ移行 = 調停者。Input.md) | △(Play 開始の走査) | × | ×(破棄後も Possess 側の Unbind 頼み) | × | − | 要求は常に・積むのは Play 中 |
| `ScriptComponentSink` | ○ | ○ | ○ | ○(`OnScriptValuesChanged`) | − | Play 中 |

事実:
- `Entity::AddComponent` は RequireComponent を**自動追加で解決**し(`Entity.cpp` `ResolveRequiredComponents`。HeaderTool が循環・型名を静的検証)、
  追加を MarkChanged として積む。全経路(エディタ・cooked・C++・C#)で共通。
- `OnComponentAdded` の時点ではフィールドが初期値(プロパティ適用は後から来る)。即結線すると初期値で結線する。描画はこの理由で Added を
  購読せず flush で同期している(`WorldObserver.h`)。
- `NotifyEntityReady` は生成器が手で呼ぶ(製品コード 10 か所)。`EntityLifecycle.md` §2 の弱点。

### 4.2 決定(結線層の共通契約)

| # | 決定 | 理由 |
|---|---|---|
| D1 | **コンポーネントは純データのまま**。仮想ライフサイクル(`OnRegister` / `CreateRenderState` / `CreatePhysicsState`)も、実体の取っ手(UE の BodyInstance 型)もコンポーネントに置かない | Engine が Renderer / Physics の型を知らない境界と、横断機能が core にしか書けない構造(R1) |
| D2 | **結線層の契約を基底 `WorldBindingSubsystem` に寄せる**(Engine。`WorldSubsystem` + `WorldObserver` + `ChangeSink`)。契約 = Attached(Ready)/ 結線済み Entity への Added / Removing / Destroyed / 変更(R3)/ 資産待ちの再試行 / 編集中と Play 中 | 穴が層ごとに違う場所へ開くのを構造で防ぐ。`RenderSceneBinder` が一番良くやっていることの共通化 |
| D3 | **プロパティ変更の反映は 2 分類**: 作り直し(Rebind)とその場更新(Live)。層が `OnBoundComponentChanged` で選ぶ。**既定は Rebind** | 「反映されない」より「作り直す」が常に正しい。Live は性能と連続性(速度・履歴を保つ)のための最適化 |
| D4 | **Ready / Added / Changed は即処理せず「結線要求」として積み、層の tick(同期点)で処理する**。即時なのは Removing / Destroyed の解除(寿命に縛られる)だけ | `OnComponentAdded` ではフィールドが初期値。同期点なら適用済み。描画は Ready も印だけにして Extract で同期しており(`RenderSceneBinder::OnEntityReady` = `AddChangedEntity`)、R5 の「窓の中だけで書く」とも一致する。Ready を即 Bind にすると Extract の外で packet を作ることになる(Codex 設計 1 巡目) |
| D5 | **要求は Entity 単位に併合する**: Bind(Ready / Added / **資産待ちが解けた pending**)は Changed を吸収する(Bind の後に残った Changed で再 Rebind しない)。`IsReady` でない Entity の Added / Changed は捨てる(Ready で丸ごと結線)。処理時に Entity が死んでいる・関係するコンポーネントが無い要求は失効。**ただし破棄は遅延**(`DeferredDestroy.md`: 要求〜Extract の flush まで完全に生きている)なので、Update で Add → `DestroyComponent` を要求した部品は物理の同期点ではまだ存在し、**1 回結線されて Step に参加し、Extract の Removing で解除される**。「何もしない」のは `*Immediate` で同期点より前に Removing が済んだときだけ | 二重結線しない。`AddComponent` は Added の直後に必ず MarkChanged を呼ぶので、Added と Changed は常に対で届く(`Entity.cpp`)。遅延破棄の順序を変えるのは別の設計変更(Codex 設計 2 巡目) |
| D6 | `RequireComponent` の保証は**追加直後だけ**(`Entity::AddComponent` の自動追加 + HeaderTool の静的検証)。依存先(Transform 等)を後から外す経路は検査されない(`DestroyComponentImmediate` は逆依存を見ない)。結線層は sibling が無ければ**結線しない(= Unbind)**と決め、null を踏まない | 4.1 で確認。「無ければ失敗」にしない(全経路で同じ振る舞い)。削除時の整合性維持は別件(必要が出たら「依存されているコンポーネントは外せない」をエディタ側で) |
| D7 | 編集中の World も**結線は常に**、**シミュレーションは Play 中だけ**(現状維持) | 配置・床スナップ・プレビューは結線を必要とする |
| D8 | **Ready → Attach**(`EntityLifecycle.md`)は本書の後。基底の入口は `OnEntityAttached` 名で用意し、当面は `NotifyEntityReady` から呼ぶ | Attach 方式に進んだとき結線層を書き直さない |

### 4.3 基底 `WorldBindingSubsystem`(`ZnEngine/Entity/WorldBindingSubsystem.h`。名前は仮)

```
class WorldBindingSubsystem : public WorldSubsystem, protected WorldObserver, protected ChangeSink
{
protected:
	// 派生が実装する(型固有)
	enum class BindResult { Bound, Pending, NotNeeded, Failed };  // Pending = 資産待ち(後で RetryPending が Bind 要求に戻す)
	virtual bool IsRelevant(const EntityComponent&) const = 0;
	virtual BindResult Bind(EntityHandle, Entity&) = 0;           // 冪等。既にあれば作り直し
	virtual void Unbind(EntityHandle) = 0;                        // 冪等
	virtual bool UnbindComponent(EntityHandle, Entity&, EntityComponent&); // 既定 = Unbind(entity)。戻り値 = Entity の結線が無くなったか(部分解除なら false)
	virtual ChangeAction OnBoundEntityChanged(EntityHandle, Entity&, const EntityChangeRecord&) { return ChangeAction::Rebind; } // 部品ごとの記録の併合
	bool AnyRelevantChanged(const Entity&, const EntityChangeRecord&) const; // 自分の部品が触られたか(偽なら署名の計算を省ける)
	virtual void CollectReadyPending(std::vector<EntityHandle>& out) {} // 資産待ちが解けた Entity を答えるだけ(結線はしない)
	virtual void OnBindRequestsProcessed() {}                           // 同期点の末尾(持ち越した参照の解放など)
public:
	void ProcessBindRequests();            // 同期点(層の tick の先頭)
	void RequestBind(EntityHandle);        // 明示の作り直し要求(次の同期点で Bind)
	bool IsBound(EntityHandle) const; size_t BoundEntityCount() const; uint64_t BindCallCount() const; // 観測(テスト)

	// 基底が実装する(契約)。要求は Entity 単位の表 _requests[id] = { Bind | Changed(記録の併合 = 部品の列挙を保つ) } に併合する(D5)。処理順 = 積まれた順
	OnEntityReady(id, entity)           → _requests[id] |= Bind(即時には結線しない。D4。Attach 方式ではここが Attach の入口)
	OnComponentAdded(...)               → IsReady && IsRelevant なら _requests[id] |= Bind
	OnComponentRemoving(...)            → IsRelevant なら UnbindComponent(即時。寿命に縛られる)。Ready なら _requests[id] |= Bind
	                                      (残った部品で同期点に結線し直す。何も無ければ NotNeeded。遅延破棄の Structure 記録は破棄前に届くので、これが無いと
	                                      残った部品が結線されない)
	OnEntityDestroyed(...)              → Unbind(即時。結線の有無に関わらず = 層の pending も外す)+ _requests から消す
	ChangeSink(表の引き取り)            → ProcessBindRequests の先頭で World から表を引き取り、Ready でない entity は捨て、結線済みなら Changed(kind)、
	                                      未結線で関係する部品を持つなら Bind(NotNeeded だったものが部品の追加・値の変更で結線できるようになる)
	ProcessBindRequests()               → CollectReadyPending の Entity を _requests[id] |= Bind に併合(再試行も同じ 1 本の経路。別経路で
	                                      Bind を呼ばない = 同じ同期点で二度作り直さない)→ 各要求: Entity が死んでいる / Ready でない = 失効 /
	                                      Bind あり = Bind(Changed は吸収)/ Changed だけ = OnBoundEntityChanged(Live は層が更新済み・Rebind は Bind)。
	                                      Bind の結果 Bound だけ _bound に残る(Pending / NotNeeded / Failed は結線なし。Pending の表は層が持つ)
};
```

`ChangeAction = { None, Live, Rebind }`。結線の有無(`_bound`)は基底、層の固有状態(Jolt のボディ・feature handle)は派生の側表(現状どおり)。
**変更の記録は部品ごと**(R3)。基底は Entity 1 つぶんの記録の併合を `OnBoundEntityChanged` に渡し、層は `AnyRelevantChanged` で
「自分の部品が触られたか」を引く(偽 = 他の層の部品か Entity の Transform ビットだけ)。列挙は「変わった」までで、どの値かは言わない(フィールド単位の
dirty は作らない。§7)ので、層は結線時の値の**署名**(作り直しを要する値のハッシュ)を側表に持ち、今の値と比べて Live / Rebind を決める。
物理: 自分の部品が触られていなければ署名を計算しない(毎フレームの書き戻しは Transform ビットだけで届く = 結線時のワールドスケールとだけ比べる。
Static / Kinematic は `SetBodyTransform`)。描画: 変わった部品の binder だけが Fields を受ける(§2.2)。
`ProcessBindRequests` の位置: 物理 = Update 位相の先頭の tick(前のフレームの Ready / Added をゲームロジックより前に)と `Step` の先頭、アニメ = PreRender の
Gather の前、描画 = Extract(`FlushChangedEntities` がこれ)。
Ready 直後に結線を期待するテスト・ツールは層の同期点を呼ぶ(描画の「flush を呼ぶ」規約と同じ。物理は `SyncBindings()` = poll + `ProcessBindRequests`。`Step` が含む)。
**同じフレームの spawn → 使用**(C# の Update で spawn した直後に `TryGetState`)は結線前なので偽が返る。FixedStep(Step の中 = 同期点の後)から使えば結線済み。

**Rebind の状態持ち越し(物理。Dynamic とキャラクターだけ)**: シミュレーションが姿勢を決める実体(Dynamic 剛体・キャラクター)を `Bind` が作り直すとき、
新しい実体の初期姿勢を Entity の Transform から取ってはいけない。Transform は表示補間の値で物理より最大 1 歩遅れている(`PhysicsDisplayInterpolation.md`)
ので、そこから作ると物理が巻き戻る(Codex 設計 1 巡目)。層は `_rebindState[id] = { 物理の姿勢, 線速度, 角速度, 表示履歴, キャラクターの SaveState }`
を**旧実体を解除する前に**保存し、`Bind` があればそれを初期値に使って消費する。
**Static / Kinematic は常に Transform から**作る(姿勢を決めるのは編集・ゲーム側。位置とスケールを同時に編集したときに位置が反映されるのはこの規則による。
Codex 設計 2 巡目)。Dynamic でも初回の結線(状態が無い)は Transform から。

`_rebindState` の保持期限は `Bind` の結果で決める: **Bound = 消費して捨てる** / **Pending(資産待ち)= 保持**(解けた結線で使う)/ **NotNeeded
(形状なし・結線不要)= 捨てる** / **Failed(構築失敗)= 捨てる**(後日の修復は初回扱い = Transform から。失敗した時点の速度を後で復元する方が
不自然)。Entity 破棄・Removing による解除・`Teleport` でも捨てる。

### 4.4 物理(`WorldPhysicsAttachment`)の分類

| コンポーネント | プロパティ | 分類 | 実体側の更新 |
|---|---|---|---|
| `RigidBodyComponent` | `_motionType` | Rebind | Static ⇄ Dynamic でレイヤ・質量特性が変わる |
| | `_massKg` / `_friction` / `_restitution` | Live | `PhysicsWorld::SetBodyMass / SetBodyFriction / SetBodyRestitution`(2026-10-25 に追加。質量 0 以下 = 既定密度へ戻す)。セッター `SetMassKg / SetFriction / SetRestitution` も追加 |
| | `_interpolate` | Live | `BodyBinding::interpolate` を書く(履歴は保つ) |
| `ColliderComponent` 派生 | 形状・オフセット・queryOnly・衝突プロファイル | Rebind | 共有形状の参照差し替え |
| `CharacterControllerComponent` | 寸法・斜面・質量・プロファイル | Rebind | `PhysicsCharacter` を作り直し(状態の保存 / 復元で速度と接地を持ち越す) |
| | `_interpolate` | Live | `CharacterBinding::interpolate` |
| `TransformComponent`(Static / Kinematic) | 位置・回転(`ChangeKind::Transform`) | Live(`SetBodyTransform`)。ワールドスケールが変わったら Rebind | 編集中に静的コライダーを動かした結果が結線に残る(今は PIE の複製でだけ正しい) |
| `TransformComponent`(Dynamic) | 位置・回転 | None(自分の書き戻し。外部の書き込みも今は無視 = Teleport 相当の扱いは別件 `CharacterPhysics.md`) | 判別は「印」ではなく**値**: `Transform` の変更を受けたら結線時に保存したワールドスケールと今の `ComputeWorldTransform().scale` を比べ、違えば Rebind、同じなら None。自分の書き戻しも外部の編集も同じ規則で判定できる(自分はスケールを書かない)。親のスケール変更も Subtree 伝播で届く |

Rebind のとき Dynamic の姿勢・速度・角速度は**物理側の値を持ち越す**(4.3 の `_rebindState`。Transform からは取らない)。表示補間の履歴も保つ。
Ready 後の Added(走っている Entity に C# から剛体を足す)は同じ経路(初回なので Transform から)。

### 4.5 他の層

- `WorldAnimationAttachment`(**実装済み 2026-10-25**): `IsRelevant = SkinnedMeshComponent / AnimationComponent`。結線時に写す値が無い(メッシュ・スケルトン・
  既定クリップは Gather が毎回正本から引き、スケルトンの差し替えも Gather が検出する)ので、`Bind` は PoseState の器を置くだけで**既にあれば保つ**
  (作り直すと再生中のハンドル・時刻・レイヤー・IK が消える)、`OnBoundEntityChanged` は常に None、`UnbindComponent` は SkinnedMesh なら全部(true)・
  AnimationComponent なら器を保つ(false。既定クリップが無くなるだけ)。同期点 = `EvaluatePoses` の先頭(PreRender の Gather の前)。
  **コマンド(`Play` / `PlayLayer` / IK の `Set*`)は対象が未結線ならその場で `ProcessBindRequests` を通す**(同じフレームの spawn → Play を通す。
  Bind が安いアニメだからできる形。物理は Bind が重いので同期点を API から呼ばない = 同フレームの spawn → `TryGetState` は偽)。
  Ready 前・結線を取り逃した Entity への Play は従来どおり無効(`PlayWorldSetupTest.CloningBeforeSubsystemsMissesRegistration`)。
- `WorldSpringArmAttachment`: 2026-10-26 に廃止(SpringArm は C# の同梱スクリプト `ZenManaged.SpringArm` へ。SpringArm.md)。
  `WorldNavigation`(障害物の追跡): 2026-10-26 に基底へ移行(毎フレームの `ComponentsOf<NavObstacleComponent>` 走査と表の作り直しをやめ、
  Bind / Unbind / 変更で基準の箱と作り直しの依頼を更新。Navigation.md)。
  `WorldQueryAttachment`: 2026-10-26 に廃止(編集中の問い合わせは `WorldPhysicsAttachment::CastRay / CastBox` へ。Collision.md §3-8)。
  `WorldInputAttachment`(**2026-10-26 に基底へ移行**): `IsRelevant = PlayerInputComponent`。`Bind` は Entity の要求を調停者(`InputArbiter`)へ
  宣言するだけ(文脈の資産をピン)、`OnBoundEntityChanged` は関係する部品の変更なら Rebind(割り当ては調停者が保つ)、`Unbind` で要求を消す。
  Play 中だけ積む・Possess / AttachInput で持ち主を決める、という「結線とは別の軸」は基底に足さず、調停者の入力(供給元の活性 / 割り当て)にした。
  `AssignPlayer`(Possess)は対象が未結線ならその場で `ProcessBindRequests` を通す(同じフレームの spawn → Possess)。
- **子孫への波及(2026-10-26)**: 基底は変更の記録に subtree が立っていれば(Transform の変更・親替え)、その Entity の結線済みの子孫へ
  `Transform` の変更(entityWide)を併合して届ける(親が動けば子のワールド姿勢も変わる)。描画 binder が自前で行っていた波及と同じ契約を
  物理・アニメ・ナビにも与える。テスト: `WorldBindingSubsystemTest.ParentTransformChangeReachesBoundDescendants`。
- `RenderSceneBinder`: 契約は満たしている。変更一覧を sink へ(R3)、Kind を受ける(R2)。
- `ScriptComponentSink`: C# 側で完結。対象外。

## 5. テストと移行

| テスト | 内容 | わざと壊すと |
|---|---|---|
| `WorldChangeSinkTest`(EngineTests) | 2 つの sink が同じフレームの変更を両方受ける。A が引き取っても B は残る。**A が引き取った後、同じ tick・同じ Kind で再変更 → A にも再び入る**。Kind の OR、Subtree の印(Transform と Fields が混ざっても Subtree が残る)。解除後は届かない | 単一リストに戻す → B が空で落ちる。`_changedTick` で dedup → 再変更が落ちる |
| `RenderSceneBinderTransformOnlyPath`(RenderIntegrationTests) | Transform だけ変えた entity: mesh の upsert が走らず(binder のカウンタ 0)、**かつ描画側の transform が新しい値**(feature から読む)。Fields なら upsert が走る。**混合 Kind**: **同じ親 Entity** の Transform と Fields(material)を同フレームで変え、**直接は変えていない子と孫**の描画 transform が親に追従する(子・孫自身の変更で姿勢更新が補われないこと)。親替え(`SetParent`)でも孫まで追従する | Kind を無視 → upsert の数で落ちる。Transform 経路を空にする → 描画側の値で落ちる。「Transform だけのとき伝播」に戻す → 混合で孫が動かず落ちる(Codex 設計 2 巡目) |
| `PhysicsLateAddBindsAtNextStep`(PhysicsTests) | Ready 済み Entity に Collider + RigidBody を足し、**`Step` の前に** `TryGetBodyPose` が偽・質量を非既定値に設定 → `Step` 後に真で、**Jolt のボディの質量が設定値**(初期値で即時結線していない) | Added の購読を外す → 偽で落ちる。Added で即時結線 → 質量で落ちる |
| `PhysicsLivePropertyUpdate` | 結線後の `SetInterpolate(false)` → 次の短い `Step` で Transform = 物理の姿勢。`SetFriction(0)` → 斜面で滑り出す(挙動で確認)。どちらも速度と表示履歴は保たれる(値の連続) | Live を外す → 落ちる |
| `PhysicsRebindKeepsState` | 落下・回転中の箱(補間で Transform が物理より後ろ)に `SetHalfExtents(×2)` → `Step` 後: **物理姿勢は作り直し前の物理姿勢から連続**(Transform の値へ巻き戻らない)、速度・角速度が連続、**新しい形状で床に当たる高さが変わる**(形状が反映された正の条件) | 持ち越しを外す → 速度で落ちる。Transform から作る → 姿勢の巻き戻りで落ちる。Rebind を省く → 接地高さで落ちる |
| `PhysicsRebindSurvivesPendingShape` | メッシュコライダーの資産待ちを挟んで Rebind → 待ちが解けた結線で速度が持ち越されている。**待ちが解けた同じ同期点で部品を足しても結線は 1 回**(再試行と Bind 要求の併合)。構築失敗(Failed)の後の修復は Transform から(状態が残っていない) | 待機中に状態を捨てる → 落ちる。再試行を別経路で Bind → 結線回数で落ちる |
| `PhysicsStaticEditKeepsPosition` | Static コライダーの位置とスケールを同時に編集 → Rebind 後の物理姿勢は**編集した位置**(保存した物理姿勢ではない) | Static にも `_rebindState` を使う → 落ちる |
| `PhysicsAddedBeforeReadyIsIgnored` | Ready 前に部品を足し値を設定 → Ready で 1 回だけ結線(結線回数のカウンタ)。Ready 後に残った Changed で再結線しない。**Add → `DestroyComponentImmediate`(同期点より前)は結線数が変わらない**。**Add → `DestroyComponent`(遅延)は同期点で 1 回結線され、Extract の flush で解除される**(遅延破棄の契約どおり) | 併合(D5)を外す → 2 回で落ちる |
| `PhysicsDynamicScaleRebinds` | Dynamic の箱の親のスケールを変える → 形状が作り直され(接地高さ)、位置の書き戻しだけでは作り直されない(結線回数) | スケール判定を外す → 落ちる |
| 既存 | `DisplayInterpolationTest` 15 本・`WorldPhysicsAttachmentTest`・`WorldObserverTest`・`RenderIntegrationTests` が変わらず通る | |

移行の順番(1〜3 が描画、4〜6 が物理・アニメ):
1. World: `ChangeKind` + `ChangeSink` 購読(R2 / R3)+ `IsReady`。既存の binder は触らない(両立)。
   **実装済み(2026-10-25)**: `ZnEngine/Entity/ChangeSink.h`(`ChangeKind` / `EntityChangeRecord` / `ChangeSink`)、`World::SubscribeChanges` /
   `UnsubscribeChanges` / `TakeChanges` / `PendingChangeCount` / `RecordChange` / `IsReady`、`Entity::IsReady`(`kFlagReady`。`NotifyEntityReady` が
   観測者へ配る前に立てる)、`EntityComponent::MarkChanged(ChangeKind)` + `DefaultChangeKind()`(TransformComponent = Transform)。
   従来の変更リストは `AddChangedEntityLegacy` に名前を分けて残し(binder の flush が使う。tick dedup もそのまま)、`AddChangedEntity(id, scope, kind)` は
   sink と従来リストの両方へ積む(kind の既定 = Structure。`SetParent` は Transform)。テスト = `ChangeDetectionTest.cpp` 内の `WorldChangeSinkTest` 6 本。
2. `RenderSceneBinder` を sink に移し、`Sync` に Kind を渡す。StaticMesh / Light から Transform だけの経路を実装。旧リストを撤去。
   **実装済み(2026-10-25)**: `RenderSceneBinder` は `WorldObserver` + `ChangeSink`(ctor で `SubscribeChanges`、dtor で解除)。
   `FlushChangedEntityList` は `TakeChanges` で entity ごとの記録(Kind の OR・subtree)を引き取り、`SyncEntity(entity, id, kind, subtree)` へ渡す。
   子孫へは **Transform** として伝播(伝播範囲は Kind と独立)。資産イベントの再同期は Structure、`CollectAffectedByEntityChanges` の影響先は Fields。
   `IComponentRenderBinder::Sync(component, state, kind)`: StaticMesh は `kind == Transform` かつインスタンス取得済みなら `SetTransform` だけ
   (資産の解決・材質の結線・`SetMesh` を走らせない。インスタンスが無ければ通常経路)。**Light は Kind を見ない**: packet は値だけで位置・向きも
   レコードの一部 = 同じ状態(`PointLightState` 等)を丸ごと作るのが最も安い(姿勢だけの packet を別に設けると適用側に部分更新の併合が要る。§7-4 の packet 化の中で
   必要になれば足す)。他の 19 binder も Kind を無視(従来どおり全部 upsert)。観測点 = `MeshFeature::SetMeshCallCount / SetTransformCallCount`。
   テスト = `RenderSceneBinderTest.TransformOnlyChangesSkipMeshUpsertAndPropagateToDescendants`(姿勢だけ → upsert 0 / 3 つの姿勢更新、
   Fields → upsert 1・子孫へ波及なし、混合 → 親だけ upsert・子孫は姿勢追従、親替え → 孫まで追従・upsert 0)。
   従来リストの撤去に伴い `ChangeDetectionTest` / `EntityVisibilityTest` / `DisplayInterpolationTest` は sink で観測する形に移植。
   **記録の部品化(2026-10-25、4 段目の後)**: `EntityChangeRecord` に変わった部品の列挙(`ComponentChange[6]` + `entityWide`)を足し、
   `World::RecordChange` は `MarkChanged` した部品の serial を受ける(`AddChangedEntity` は 0 = entityWide)。`RenderSceneBinder::SyncEntity` は
   記録を受けて部品ごとに `KindFor` を binder へ渡す(None の部品は binder を呼ばず追跡だけ保つ。子孫・資産イベント・影響先は entityWide の記録を作る)。
   `WorldBindingSubsystem` の要求表は記録を併合し、`OnBoundEntityChanged(id, entity, const EntityChangeRecord&)` + `AnyRelevantChanged`。
   テスト = `WorldChangeSinkTest.RecordsListChangedComponents / EntityWideWhenComponentUnknownOrTooMany / MergeCombinesComponentLists`、
   `WorldBindingSubsystemTest.LayerSeesWhichComponentsChanged`、`RenderSceneBinderTest.FieldChangesReachOnlyTheChangedComponentsBinder`。
3. §7-4 の packet 化(StaticMesh 以降)と並走。packet の語彙に `SetTransform` があるので R2 と噛み合う。
4. `WorldBindingSubsystem` 基底。物理を移す(4.4)+テスト。#99 の未決(Play 中の `Interpolate`)が消える。
   **実装済み(2026-10-25)**: `ZnEngine/Entity/WorldBindingSubsystem.h`(4.3 の形。反射は持たない = 派生が型キー)。`WorldPhysicsAttachment` は
   `WorldBindingSubsystem` + 地形 / 配置の消費者。`IsRelevant` = Collider 派生 / RigidBody / CharacterController / StaticMesh(MeshCollider の形状源)/
   Terrain / PlacedInstances。`Bind` = 旧 `BindEntity`(`BindResult` を返す。collider の `TryBindColliders` は Pending / NotNeeded / Failed を区別)。
   `UnbindComponent` = 地形 / 配置はその Body 群だけ(残れば false)、他は全部。`OnBoundEntityChanged` = 4.4 の表(署名 = 運動種別・collider の型 /
   queryOnly / プロファイル / 形状の寸法 / メッシュ源の Guid と Mode・ワールドスケール。キャラクターは寸法 / 斜面 / 質量 / プロファイル)。
   署名の計算は自分の部品が触られたとき(`AnyRelevantChanged`)だけ。Transform ビットだけなら結線時のワールドスケール(`BodyBinding::worldScale`)と
   比べ、違えば Rebind、同じなら Static / Kinematic の `SetBodyTransform` だけ(Dynamic は None)。他の層の部品だけの変更は None。
   Live = 質量 / 摩擦 / 反発 / Interpolate(値が変わったときだけ Jolt へ)、Static / Kinematic の Transform → `SetBodyTransform`(solid と query)。
   `CollectReadyPending` = `_pendingMeshBindings` のうち形状構築が終わったもの(形状参照は `_carriedShapeKeys` に持ち越し、`OnBindRequestsProcessed` で返す)。
   地形 / 配置の待ちと読み直し(`RetryPending* / Validate*`)は層の poll のまま(セクタ単位の作り直しで Entity の Bind ではない)。
   `_rebindState` = 4.3 のとおり(Dynamic: 物理の姿勢・線 / 角速度・表示履歴。キャラクター: `SaveState` + 入力速度 + 履歴。`RestoreState` が読めない
   寸法変更でも位置と速度は持ち越す)。同期点 = `SyncBindings()`(`PollBindings` + `ProcessBindRequests`)。tick は 2 本: Update の先頭(priority −100
   `PhysicsBindSync`。play に依らず毎フレーム)と末尾(priority 100。play 中の `Step`。`Step` の先頭でも `SyncBindings`)。
   公開 API の `BindEntity / UnbindEntity` は撤去(明示の作り直しは `RequestBind` + 同期点)。
   テスト: `WorldBindingSubsystemTest`(EngineTests。偽の層で基底の契約 9 本)、`PhysicsBindingContractTest`(PhysicsTests。§5 の表の
   LateAdd / LivePropertyUpdate / RebindKeepsState / StaticEditKeepsPosition / AddedBeforeReadyIsIgnored(遅延破棄込み)/ DynamicScaleRebinds /
   CharacterRebindCarriesState / RebindSurvivesPendingShape = 未解決のメッシュ源で Pending を作り、形状源を外して解く変種)、
   `PhysicsWorldTest.LiveBodyUpdatesApplyWithoutRecreatingBody`。既存テストは「Ready 直後に結線を期待」する箇所を `SyncBindings()` / `Step` 経由へ。
5. アニメを移す。**実装済み(2026-10-25)**: `WorldAnimationAttachment : WorldBindingSubsystem, ISkinnedPoseSource`(§4.5 の形)。公開の `BindEntity` は撤去。
   観測者の override(Ready / Destroyed / Removing)は基底へ。テスト = `AnimLayersIkAttachmentTest.ReadyBindsAtSyncPointAndCommandsBindOnDemand`
   (同期点での結線・同フレームの spawn → Play・Ready 前の Play は無効)/ `ChangesKeepPlaybackAndOnlySkinnedMeshRemovalUnbinds`
   (Added の冪等 Bind・Fields は None・AnimationComponent の除去は器を保つ・SkinnedMesh の除去で stale)。既存のアニメ / PlayWorld のテストは無変更で通る。
6. `PrimitiveComponent` は最初の共有フィールドが要るときに(R4)。Attach 方式は `EntityLifecycle.md` の着手条件で。

## 6. 他エンジンとの対比(採用理由の記録)

| | セットアップの置き場 | 変更の反映 | Zen |
|---|---|---|---|
| UE | コンポーネントの仮想関数(`OnRegister` / `CreateRenderState` / `MarkRenderStateDirty` / `MarkRenderTransformDirty`)。実体の取っ手もコンポーネントの中 | コンポーネントが dirty を立てて自分の state を作り直す。dirty に種類(State / Transform / DynamicData)がある | 置き場は採らない(D1)。**dirty の種類は採る**(R2) |
| Unity | コンポーネントは C++ 側の実体と 1:1。セッターが直接反映 | 即時 | 「設定したら効く」体験は D3 で同じ結果に |
| O3DE | Component の Activate / Deactivate + FeatureProcessor(保持型 + 増分) | バス通知 | 骨格は同じ |
| Bevy | 純データ + hooks + observers + change detection(per-component tick)。Extract で render world へ | `Changed<T>` を複数のシステムが読む | R3 の sink はこれに相当。Zen は保持型 + 差分(Bevy の毎フレーム抽出とは違う) |

## 7. やらないこと

- コンポーネントへの仮想ライフサイクル・取っ手型(D1)。描画専用の dirty API(R1)。
- フィールド単位の dirty ビット(reflection に印)。Kind 3 種で足りる。層が値を比べて Live / Rebind を決める。
- 空の `PrimitiveComponent`(R4)。走査型の層の基底化。`RequireComponent` の「無ければ失敗」化。
- 描画スレッド化そのものの設計(`RenderThread_…Review.md` §7 が正本)。

## 8. レビューの記録

Codex 設計 1 巡目(2026-10-25。8 件、すべて採用): 混合 Kind で Subtree 伝播が消える(→ 伝播範囲を独立の軸に。親替えは Transform + Subtree)/
基底の Ready 即時 Bind が R5 に反する(→ Ready も要求。即時は解除だけ)/ Rebind を Transform から作ると補間値へ巻き戻る(→ `_rebindState`
を解除前に保存、pending 中も保持)/ sink 消費後の同 tick 再変更(→ dedup は sink の未消費表の単位)/ Ready 前の Changed が残って二重結線
(→ 要求の併合と失効)/ Dynamic のスケール変更(→ 値で判定)/ RequireComponent は追加直後だけの保証(→ D6 を限定)/ テスト表に正の条件が無い(→ §5)。
Codex 設計 2 巡目(5 件、すべて採用): 同フレームの Add → Remove は遅延破棄なので同期点で 1 回結線される(→ D5 を事実どおりに)/ Static・Kinematic に
物理姿勢を持ち越すと編集位置が消える(→ 持ち越しは Dynamic・キャラクターだけ)/ `_rebindState` に失敗時の終了条件が無い(→ `BindResult` 4 値で保持期限を定義)/
再試行が併合を迂回して二度 Bind(→ `CollectReadyPending` が Entity を答えるだけにし、Bind は 1 本の経路)/ 混合 Kind のテストが旧不具合を通す(→ 同じ親の
Transform + Fields で、直接変えていない孫を確認)。
記録は `Saved/CodexReview/component-binding-design/`。
