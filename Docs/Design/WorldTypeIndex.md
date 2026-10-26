# World の型索引(型 → コンポーネント一覧)

状態: **実装済(2026-10-12)**。同日起草・実装。反証レビューの指摘の反映も済み(D10 の move 検査と §7-16、§4.5 の
`FindComponentByType` 早期終了、§7-15 後半の同型 2 個のテスト、索引に無い型の Range の契約(§4.5)、`CollectWorldNavGeometry` の
候補に NavModifier を含める(§6)、`WorldQueryAttachment::Refresh` の候補順(§6)、binder の地形参照のピン(§6))。
計測(§8)の実施状況は本段(指摘の反映)では未確認(計測は回していない)。

## 1. 目的と背景

Venice c01(44,571 Entity)でゲームスレッドの Sim が 9.6 ms あり、その増分は毎フレームの全 Entity 走査
(`for (Entity& e : world.Entities())` + `e.FindComponentByType<T>()`。後者は `ForEachComponent` と reflection の
`IsChildOf` 鎖)である(`Saved/PerfAudit/nanite-gap-audit-2026-10-12.md` §1)。毎フレーム無条件に走るものが 3 本
(`WorldPlacedGenerationAdoption::Poll` / `WorldTerrainGenerationAdoption::Poll` / `WorldSpringArmAttachment::Update`)、
条件付きで毎フレームのものが 2 本(`CameraDirector::ResolveWinner` / `WorldNavigation::TrackObstacles`)、要求時のものが
十数本ある(§6 の表)。いずれも「型 T を持つコンポーネント(またはその所有 Entity)を集める」処理で、全列挙が本質なのは
`ScriptHost::NativeCollectEntities`(スナップショット)と名前検索の 2 種だけである。

World は「型 T を持つものを全部」を安く返す手段を持たないため、新しい消費者は走査を書くか観測者(`WorldObserver`)を
書くかの二択になり、走査が選ばれてきた。本書は World に**型 → コンポーネント一覧の索引**を組み込み、
問い合わせを Entity 数に依存しない費用にする。

### 役割の線引き(変えないこと)

- **索引 = 集合**。「今 T を持つコンポーネントは誰か」の唯一の答え。World が追加・削除の通知点で維持する。
- **観測者 = ミラー**。層を跨ぐシステム(描画 binder・`WorldPhysicsAttachment`・ナビ)が自分の表現を作る/壊す通知。
  これまでどおり `WorldObserver` を使う。索引は観測者を置き換えない(`EntityVisibility.md` §「観測者に通知を足さない」の
  方針どおり、観測者の種類も増やさない)。
- **Component 基底への自己登録フックは入れない**。同一モジュール内でしか結線できず、観測者・索引に加えて第 3 の
  仕組みになる。
- `Entity::FindComponentByType<T>()`(1 Entity 内の多相検索)の契約は変えない。索引は World 単位の問い合わせだけを足す。
- 世界全体を archetype ECS にはしない(ZNCLASS 反射・詳細パネル・prefab・undo・serialization・C# interop が二重モデルに
  なる)。大量・一様なものはストリーム(`PlacedInstances` 等)へ出す方針は従来どおり。

## 2. 決定事項(要点)

| # | 決定 | 理由 |
|---|---|---|
| D1 | 索引は **World が所有**し、`Entity::AddComponent` → `World::NotifyComponentAdded` / `Entity::DestroyComponentImmediate` → `World::NotifyComponentRemoving` / `World::DestroyEntityImmediate` の 3 点で維持する | コンポーネントが World に入る・出る経路はこの 3 点に収束している(§3)。観測者も自己登録も要らない |
| D2 | 追加時に**祖先鎖の全型へ登録**する(具象型 → … → `EntityComponent`) | 問い合わせ時に派生型を辿らない = `ComponentsOf<Base>()` が O(1) で一覧を返す。鎖の深さは現状最大 2(53 型)で、追加側の費用は無視できる |
| D3 | 一覧は **追加順を保つ**。削除は墓石(`nullptr`)で O(1)。詰め(安定)は**ゲームスレッドで走査が無いとき**だけ行い、墓石が生存数を超え(かつ 16 以上)たら削除点で試み、走査中で見送ったら `pendingCompact` を立てて `FlushPendingDestroys`(同期点)と次の追加・削除点で再試行する | 「最初の 1 個」(`CameraDirector` / `PlayerStart` / binder の `FindTerrain`)と決定性(`GameVerificationLoop.md` §「更新順 = 登録順」)を壊さない。swap-remove は順序を壊すので不採用。Range を抱えたまま大量削除しても、同期点で必ず回収される |
| D4 | 一覧内の位置は**コンポーネント側に持つ**(`EntityComponent::_typeIndexPos[kMaxTypeDepth]`、深さ別) | 削除・詰めで serial → 位置のハッシュを引かない。1 コンポーネント 32 B(深さ上限 8 × 4 B)。代替(World 側の個体 → 位置表)はハッシュと間接参照が増える |
| D5 | 問い合わせは `World::ComponentsOf<T>()` が **軽量 Range** を返す(配列を作らない・ロックを取らない・フィルタ不要)。走査は index ベースで、走査中の追加(末尾に付く・訪問される)と即時削除(墓石を飛ばす)で**壊れない**。Range が触る共有状態は `iterating` カウンタ(atomic・relaxed)だけなので、並列位相の複数 tick が同じ型を同時に読んでよい | `GetObjectsOfClass` 型の「毎回配列を作る・ロックを取る・CDO を除外する」費用を持ち込まない。詰めはゲームスレッドの書き込み点でしか起きないので、読み手と競合しない |
| D11 | `EntityComponent` のコピー/ムーブ構築・代入は **identity を持ち込まない**(ハンドル `_id`・所属 `_world/_owner`・変更 tick・`_typeIndexPos` は複製しない。基底に手書きの演算子を置き、派生の暗黙コピーはフィールドだけを複製する) | 退避した値を詰めの後に書き戻すと索引位置が巻き戻り、削除時に別の要素を消す(Codex 実装レビュー 1 巡目の反例)。同じ serial の個体が 2 つになる経路も同時に塞ぐ。テスト §7-17 |
| D10 | `World::Entities()` は **読み取り専用の view**(範囲 for・`items()`・`size()`・`get()`)を返し、slot_map そのもの(`erase` / `clear` / `emplace`)は公開しない。`Entity` の move 構築は **World 所属(`_world != nullptr`)の個体を移動元にできない**、move 代入は **移動元・移動先の両方が World 未所属**のときだけ許す(所属検査 `ZEN_CHECK`。メンバの移動・破棄より前に検査する。`*world.GetEntity(id) = Entity{}` のような所属個体の上書きも弾く。単体構築の Entity 同士の move は従来どおり可) | 維持点 3 つを迂回して Entity を消す経路を API から無くす(現行コードに迂回の呼び手は無い)。slot_map は in-place 構築で move を使わないので所属検査は実運用で発火しない。削除ではなく検査にするのは、slot_map の要件(MoveConstructible)を崩さないため |
| D6 | 遅延破棄の契約を守る: 要求〜同期点の間は索引にも**出続ける**。外れるのは `DestroyComponentImmediate` / `DestroyEntityImmediate` の時点 | `DeferredDestroy.md` §「要求から同期点までの状態」(対象は完全に生きている)と `FindComponentByType` の可視性を一致させる |
| D7 | 通知の順序: 追加は**観測者へ配る前**に索引へ入れる。個別削除は**観測者へ配った後**に外す。Entity 破棄は `OnEntityDestroyed` を配った後・`_entities.erase` の直前に全コンポーネントを外す | `OnComponentAdded` / `OnComponentRemoving` / `OnEntityDestroyed` の中で索引を引いたとき、`FindComponentByType` と同じものが見える。観測者コールバック中の再入 `AddComponent`(§3.3)にも耐える |
| D8 | スレッド規約は World と同じ(ゲームスレッド単一書き手。並列位相は読み取りのみ) | 索引に mutex を入れない(`DeferredDestroy.md` §5 と同じ理由) |
| D9 | World 未所属(`_world == nullptr`)の Entity は索引外(通知も無い現行どおり) | 将来 `World::Attach`(`EntityLifecycle.md` §3)が入るときは Attach 点で全コンポーネントを一括登録する(§9) |

## 3. 前提の事実(コードで確認済み)

### 3.1 コンポーネントが World に入る経路は 1 点

`Entity::_components` へ書くのは `Entity.cpp` の `AddComponent`(push_back)と `DestroyComponentImmediate`(erase)だけ。
全生産者(`WorldClone` / `PrefabInstantiator` → `EntityAssembly::CreateNativeComponent` / `UpsertNativeComponent` /
`SceneSyncWorldApplier::AttachComponent` / `ScriptHost` の native API / `WorldPartitionSubsystem::SpawnLevelChunk` /
エディタのプレビュー・サムネイル・配置ゴースト)は `Entity::CreateComponent` → `AddComponent` を通る。
`AddComponent` は (1) `RequireComponent` の再帰解決(依存が先に入る)→ (2) ハンドル採番 → (3) `_world/_owner` の
焼き込み → (4) push_back → (5) `_world != nullptr` なら `World::NotifyComponentAdded` → (6) `MarkChanged`。

### 3.2 コンポーネントが World から出る経路は 2 点

- `Entity::DestroyComponentImmediate`: `NotifyComponentRemoving` → `_components.erase`(順序保持)→ `AddChangedEntity`。
- `World::DestroyEntityImmediate`: 親から外す → 子を先に再帰 → `OnEntityDestroyed` を配る → `_entities.erase(id)`。
  このとき **コンポーネント単位の `OnComponentRemoving` は飛ばない**(`WorldObserver.h` の明文契約・`DeferredDestroy.md` §5)。
  Entity の dtor が unique_ptr を黙って delete する。したがって索引を `NotifyComponentRemoving` だけで維持すると
  Entity 破棄で dangling が残る。**D7 の 3 点目が必須**。
- 遅延版(`World::DestroyEntity` / `Entity::DestroyComponent` → `RequestDestroyComponent`)は `FlushPendingDestroys` で
  上の 2 点に合流する。`~World` は通知なしで畳む(索引も同時に死ぬので何もしない)。

### 3.3 観測者コールバック中の再入 AddComponent は実在する

`World::NotifyComponentAdded` の `_observers` ループ → `ScriptHost` の sink → managed `TryInstantiate` → バッチ外なら
`StartInstance` → `ResolveRequiredComponents` が native `Entity::AddComponent` を呼ぶ(`ScriptHost.cs` の RequireComponent
解決と `OnAddedToWorld`)。`WorldObserver.h` の「コールバック中に World を変更しない」は実態と合っていない。
索引は観測者へ配る**前**に更新を終え、通知ループの間は索引コンテナの要素参照・イテレータを握らない(D7)。

### 3.4 その他

- `Entity*` は slot_map がページ固定なので erase まで動かない(`SlotMap.h`「pointers' stability」)。`EntityComponent*` は
  unique_ptr の実体で安定。索引は `EntityComponent*` を持つ。`World.h` / `Entity.cpp` の「slot_map の再配置(move)」
  コメントは実装と合っていないので本変更で直す。
- 型の identity は `&TypeInfo`(型ごとに単一実体。`Cast<T>` / `FindComponentByType` と同じ規則)。`GetTypeId()`(32bit FNV)
  はキーに使わない。祖先は `TypeInfo::GetSuper()` を nullptr まで歩く(`ResolveRequiredComponents` と同じ書き方)。
  `EntityComponent` 自身は SUPER なし = 鎖の根。登録済み 53 型の深さは最大 2。
- 同型複数は正規の前提(`EntityReference.md` §7。`WorldTest.FlatLightComponents`)。索引はコンポーネント**個体**ごとに返す。
  `DisallowMultiple` を守るのは `EntityAssembly::CreateNativeComponent` だけで `Entity::AddComponent` は検査しない。
- `Entities()` の走査順は slot index 順で、空き index の再利用(空きが 64 個を超えてから)が始まると生成順と一致しない。
  索引の順序(追加順)は、生成直後にコンポーネントを足す現行の流儀では生成順と一致する。
- `TickScheduler` は位相内を {priority, 登録順} で逐次実行し、concurrent tick は sequential の前に join する。
  走査中に `Script.Update` の `AddComponent` と交錯する tick は無い。置き換える 3 本(§6)はループ内で構造変更をしない
  (消費者 binder 4 つの `Prepare/Discard/CanAdopt` にも `AddComponent` / `Destroy*` / `CreateEntity` は無い)。

## 4. データ構造と API

### 4.1 World 側

```cpp
// ZnEngine/Entity/ComponentTypeIndex.h(新規)
struct ComponentTypeList final
{
	std::vector<EntityComponent*> items{}; // 追加順。削除は nullptr の墓石
	uint32_t live{ 0 };                    // 生存数
	uint32_t tombstones{ 0 };              // 墓石数
	uint32_t depth{ 0 };                   // この型の深さ(EntityComponent = 0)
	bool pendingCompact{ false };          // 走査中で詰めを見送った(同期点 / 次の追加・削除で再試行)
	mutable std::atomic<uint32_t> iterating{ 0 }; // 走査中の Range 数(> 0 の間は詰めない。並列位相の読み手が触る唯一の共有状態)
};

// World のメンバ(_subsystems より前に宣言 = サブシステムの Deinitialize 中も引ける)
std::unordered_map<const TypeInfo*, ComponentTypeList> _componentsByType{};
```

`std::unordered_map` は要素の参照が rehash で無効化されないので、Range が `const ComponentTypeList*` を持てる。
未知の型の問い合わせは map に挿入せず、静的な空の一覧を返す(その Range は追加後も空のまま = §4.5 の例外)。

### 4.2 コンポーネント側

```cpp
// EntityComponent(private。friend class World)
static constexpr uint32_t kMaxTypeDepth{ 8 };  // 反射の祖先鎖の深さ上限(EntityComponent を 0 とする)
uint32_t _typeIndexPos[kMaxTypeDepth]{};         // 深さ d の一覧内での自分の位置
```

深さが上限以上の型は `ZEN_CHECK` で止める(テスト §7 が `TypeRegistry` の全コンポーネント型で上限内を確かめる)。

### 4.3 維持

```cpp
// World(private)。NotifyComponentAdded の先頭で呼ぶ
void IndexComponent(EntityComponent& component)
{
	const TypeInfo* type{ &component.GetTypeInfo() };
	uint32_t depth{ DepthOf(*type) };                   // GetSuper() を nullptr まで数える(≤ 2)
	ZEN_CHECK(depth < EntityComponent::kMaxTypeDepth);
	for (const TypeInfo* t{ type }; t != nullptr; t = t->GetSuper(), --depth)
	{
		ComponentTypeList& list{ _componentsByType[t] };
		list.depth = depth;
		component._typeIndexPos[depth] = static_cast<uint32_t>(list.items.size());
		list.items.push_back(&component);
		++list.live;
	}
}

// NotifyComponentRemoving の末尾、および DestroyEntityImmediate の _entities.erase 直前(dying の全コンポーネント)で呼ぶ
void UnindexComponent(EntityComponent& component)
{
	for (const TypeInfo* t{ &component.GetTypeInfo() }; t != nullptr; t = t->GetSuper())
	{
		ComponentTypeList& list{ _componentsByType.find(t)->second };
		const uint32_t pos{ component._typeIndexPos[list.depth] };
		ZEN_CHECK(list.items[pos] == &component);
		list.items[pos] = nullptr;
		--list.live;
		++list.tombstones;
		MaybeCompact(list);
	}
}

// 墓石が生存数を超え(かつ 16 以上)たら詰める。走査中(iterating > 0)なら pendingCompact を立てて見送る。
// 詰めは安定(相対順を保つ)で、生存要素の _typeIndexPos[list.depth] を書き直す。ゲームスレッドの書き込み点でしか呼ばない
void MaybeCompact(ComponentTypeList& list);

// 同期点 FlushPendingDestroys の末尾(キューを処理した後)で、pendingCompact の一覧を詰める。
// IndexComponent / UnindexComponent も pendingCompact && iterating == 0 なら先に詰める(同期点を持たない headless World 向け)
void CompactPending();
```

費用: 追加 O(深さ)、削除 O(深さ)(詰めは償却 O(1))、問い合わせ O(1)、走査 O(生存数 + 墓石数)。墓石数は、同期点を毎フレーム
通る World では生存数以下に収まる(Range を抱えたまま大量削除した場合も、その Range が消えた後の同期点で回収される)。

### 4.4 問い合わせ

```cpp
template<typename T> class ComponentRange final
{
public:
	// RAII: ctor で list->iterating を増やし dtor で減らす(走査中に詰めが起きない)
	Iterator begin() const;      // 墓石を飛ばす。operator* は static_cast<T*>
	Sentinel end() const;        // 比較ごとに items.size() を読み直す(走査中の push_back に耐える)
	[[nodiscard]] T* First() const;          // 最初の生存要素(無ければ nullptr)
	[[nodiscard]] uint32_t Count() const;    // 生存数
	[[nodiscard]] bool IsEmpty() const;
};

// World(public)
template<typename T> [[nodiscard]] ComponentRange<T> ComponentsOf();                  // T は EntityComponent 派生(static_assert)
[[nodiscard]] ComponentRange<EntityComponent> ComponentsOf(const TypeInfo& type);     // 型を値で受ける版(managed / 可視化用)
template<typename T> [[nodiscard]] uint32_t ComponentCountOf() const;
```

使い方:

```cpp
for (SpringArmComponent* arm : world.ComponentsOf<SpringArmComponent>())
{
	Entity* entity{ world.GetEntity(arm->GetOwner()) };
	...
}
CameraComponent* first{ world.ComponentsOf<CameraComponent>().First() };
```

### 4.5 契約

- **順序**: 追加順(`AddComponent` の順)。削除・詰めで相対順は変わらない。基底型で引くと派生型が混ざるが、やはり追加順。
  「最初の 1 個」= まだ生きている中で最も早く追加されたもの。
- **順序は新しい仕様**: 現行の全走査は Entity の slot 順(≒ 生成順)で「最初」を選んでいた。索引は追加順なので、
  Entity A → B の順に生成して対象コンポーネントを B → A の順に足した場合や、slot の再利用後は、選ばれる個体が変わり得る。
  生成直後にコンポーネントを足す現行の流儀では一致する。追加順を仕様として採用し、逆順追加・削除後の再追加・slot 再利用の
  回帰テストで固定する(§7)。
- **走査中の構造変更**: 同じ型(または祖先型)の `AddComponent` は末尾に付き、その走査でも訪問される(訪問されないことに
  依存しない)。遅延破棄(既定)は同期点まで出続ける。走査中に詰めは起きない。
  即時破棄(`DestroyComponentImmediate` / `DestroyEntityImmediate`)を走査中に呼ぶのは**従来どおり禁止**(`DeferredDestroy.md`)。
  索引は墓石でそれに**壊れない**が、許可ではない(オーケストレーション層が誤って呼んだときの被害を限定するだけ)。
  **例外**: 索引に無い型(その World に一度も追加されていない型)の Range は静的な空の一覧を指し、取った後に初めて追加された
  同型を観測しない(§4.1 の「挿入しない」の帰結。空の Range の本体は走らないので走査中の追加は起きないが、Range を抱えたまま
  追加した場合は取り直す。§7-10 で固定)。
- **保持しない**: Range は一時オブジェクトとして使う(tick / 関数の中で使い切る)。フレームを跨ぐ参照は
  `ComponentHandle` / `EntityHandle`。抱えたまま削除が溜まっても同期点で回収される(D3)。
- **可視性**: `FindComponentByType` に出るものは索引にも出る(同じ時点で入り、同じ時点で外れる)。`OnComponentAdded`
  の中では既に索引に居る。`OnComponentRemoving` / `OnEntityDestroyed` の中ではまだ居る。
- **スレッド**: ゲームスレッドでのみ書く(索引の更新・詰めは追加・削除・同期点の中だけ)。並列位相(`TickFunction::SetConcurrent`)
  からは読み取りのみで、複数の tick が同じ型を同時に読んでよい(Range が触る共有状態は atomic の `iterating` だけ)。
- **個体**: 1 Entity に同型が 2 個あれば 2 件出る。**Entity 単位の意味を持つ呼び手**(状態や要求を Entity キーで持つもの)は、
  `component == owner->FindComponentByType<T>()` の判定で**その Entity の最初の個体だけ**を処理する。同一 Entity 内では
  `_components` の順も索引の順も追加順なので、これは現行の `FindComponentByType` と同じ個体を選ぶ(集合が変わらない)。
  費用: `FindComponentByType<T>` は最初の一致で止める(本変更で早期終了にした。以前は `ForEachComponent` で全要素を回していた)。
  判定 1 回 = その Entity の最初の T までの要素数(通常 1〜4)なので、走査全体は O(#T × k)(k = 1 Entity のコンポーネント数、
  通常 ≤ 4)。同じ Entity に同型を N 個付けた病的な入力では O(N × k) になるが、N は小さく(`DisallowMultiple` 型は 1、他も数個)、
  Entity 数には依存しない。owner の重複除去(hash set)を持たないのは、毎フレームの割り当てと状態を増やさないため。
  個体単位への移行(消費者 API のキーを個体にする)は本書の範囲外。
- **World 未所属**: 索引外。

## 5. 置き場と規約

- `ComponentTypeList` / `ComponentRange<T>` は新規ヘッダ `Engine/Sources/Engine/Public/ZnEngine/Entity/ComponentTypeIndex.h`。
  `World.h` が include し、`IndexComponent` / `UnindexComponent` / `MaybeCompact` / `ComponentsOf` は `World.h` に inline で書く
  (World は header-only で `ZNENGINE_API` を持たない。.cpp に出すと Debug の DLL 構成で他モジュールからリンクできない)。
  新規ヘッダなので Sharpmake の再生成が要る(`Verify.ps1` が行う)。
- 素の `int` を使わない。`std::function` を使わない(Range はテンプレート)。`std::unordered_map` は Engine 内の慣例どおり可。
- 製品比較のコメントは書かない。

## 6. 置き換える走査(全部)

索引の API で O(#T) / O(1) に置き換える。「Entity 単位 1 回」を暗黙に仮定していた所は、キーをコンポーネントの serial にするか
dedupe するかを明示する。

| サイト | 頻度 | 置き換え | 注意 |
|---|---|---|---|
| `WorldPlacedGenerationAdoption::Poll`(FrameBegin) | 毎フレーム | `ComponentsOf<PlacedInstancesComponent>()` | **Entity 単位を保つ**: `_requests` は entity raw キーのまま、owner の最初の個体だけ処理する(消費者 `PreparePlacedGeneration` / `DiscardPlacedGeneration` と binder / 物理側の `_prepared[entityRaw]` が Entity 単位のため。個体化は別課題) |
| `WorldTerrainGenerationAdoption::Poll`(FrameBegin) | 毎フレーム | `ComponentsOf<TerrainComponent>()` | 同上 |
| `WorldSpringArmAttachment::Update`(Update) | 毎フレーム | ~~`ComponentsOf<SpringArmComponent>()`~~ → 2026-10-26 に廃止(SpringArm は C# の同梱スクリプトへ。SpringArm.md) | `_states` は entity raw キーのまま。owner の最初の個体だけ処理する(`DisallowMultiple` は `Entity::AddComponent` では検査されないので頼らない)。seen スイープは削除し、観測者(`OnEntityDestroyed` / `OnComponentRemoving`)の網羅性を前提にするとコメントに書く(全経路を読んで抜けが無いことを確認済み) |
| `CameraDirector::ResolveWinner` | 条件付き毎フレーム | `ComponentsOf<CameraComponent>().First()` | 「最初」= 追加順(§4.5) |
| `WorldNavigation::TrackObstacles` | 条件付き毎フレーム | **2026-10-26 に結線層(`WorldBindingSubsystem`)へ移行**(索引は使わない。ComponentBinding.md)。旧: `ComponentsOf<NavObstacleComponent>()` | Entity 単位を保つ(owner の最初の個体だけ)。`CollectWorldNavGeometry` もその Entity の最初の障害物だけを入れているので、追跡と幾何の対象が一致する(`WorldNavigationUpdate.TwoObstaclesOnOneEntityTrackOneBox` が箱の大きさで固定) |
| `WorldNavigation` の `CollectWorldNavGeometry` | 要求時 | 候補 Entity = NavMeshBounds ∪ NavLink ∪ NavObstacle ∪ **NavModifier** ∪ Terrain ∪ Collider の owner を dedupe(seen。最初に現れた位置に 1 回)→ 既存の per-entity 処理 | `ColliderComponent` は基底型(D2 が前提)。NavModifier だけの Entity(形を持たない)も候補に入れる = `skippedByModifier` が全走査の頃と同じ「Modifier で外した Entity の数」のまま(`WorldNavigation.ModifierOnlyEntityIsCountedAsSkipped`)。候補順 = 型の順 × 各型の追加順(全走査の頃の slot 順とは違うが、Recast へ渡す形の集合は同じ。決定的) |
| `WorldQueryAttachment::Refresh` | 要求時(CastRay/CastBox ごと) | 候補 Entity = `ComponentsOf<ColliderComponent>()` ∪ `ComponentsOf<TerrainComponent>()` の owner を dedupe(seen)→ 既存の署名計算 | ヘッダ `WorldQueryAttachment.h` の「entity 数に線形」の文言を更新。seen スイープは残す。候補順 = Collider の追加順 → Terrain の追加順(最初に現れた位置に 1 回)= Bind の順 = クエリシーンのインスタンス採番の順(slot 順でもハンドル値の順でもない。`Collision.md` にも記載) |
| `PlayerStart.cpp` の `CollectPlayerStarts` / `FindPlayerStart` | 要求時 | `ComponentsOf<PlayerStartComponent>()`。選んだ**個体**を保持して `playerIndex` / transform を出す(Entity を保持して再検索しない) | 既存テスト `CollectReturnsMatchesInRegistrationOrder` は追加順保持で通る |
| `WorldInputAttachment::BeginPlay` | play 開始 | `ComponentsOf<PlayerInputComponent>()` | `BindEntity` の冪等チェックはそのまま |
| `TerrainBrushSubsystem` の `EnsureSession` / `ServiceProbe` / `ServiceErosion` / `UploadWorldData` / `NotifyRiversTerrainChanged` | 条件付き毎フレーム 1 本 + 要求時 | `ComponentsOf<TerrainComponent>()` / `ComponentsOf<TerrainSplineComponent>()` | 候補順は現行を保つ: `EnsureSession` は 選択 → 索引順、`ServiceErosion` は 選択 → 編集セッションの地形(`_terrainEntity`)→ 索引順(どちらも Entity 単位 = owner の最初の個体)。`ServiceProbe`(セッション無しの cpu 高さ読み)と `UploadWorldData`(GUID で宛先を選ぶ)は**個体単位**(Entity キーの状態を持たないので絞る理由が無い。同じ Entity の 2 個目が該当すればそれを採る = 旧実装との差はこの病的入力だけ) |
| `BiomeRuntimeBinder` / `FoliageScatterBinder` / `RiverBinder` の `FindTerrain` | Sync 時 | RenderIntegration 内の共有ヘルパ `FindFirstTerrain`(`Binders/TerrainLookup.h`。最初の有効な `TerrainComponent`)に畳む | 3 つ同形。手元の参照が未ロードで正本を `TryGet(SelfOnly)` で引き直したときは、そのピン(`TResourcePtr`)を結果 `hold` に移して terrain の寿命を結果に結び付ける(旧 3 実装は関数ローカルのピンが抜けた後のポインタを返していた) |
| `SceneSyncSubsystem::SnapSelectionToFloor` | キー 1 回 | excluded = 選択の子孫を再帰列挙、terrains = `ComponentsOf<TerrainComponent>()`、meshes = `ComponentsOf<StaticMeshComponent>()` の owner | 機械的に置き換えられる範囲で |
| `WorldDebugVisualizer`(`Entities().items()`) | デバッグ描画時 | visualizer の型ごとに `ComponentsOf(type)` | 任意 |
| 残す: `ScriptHost::NativeCollectEntities`(全列挙が目的)、`EngineLoop` の `camera.target` / `ScriptHost::NativeFindEntityByName`(名前検索。名前索引は別課題) | | | |

## 7. テスト(EngineTests/WorldTypeIndexTest.cpp 新規)

慣例(fixture 無し・`zen::World world{};`・テスト用コンポーネントは .cpp 内に手書き `ZEN_BEGIN_REFLECT_CLASS` で定義・
破棄後は `FlushPendingDestroys()` を明示)に従う。派生 → 基底 → `EntityComponent` の 3 段の probe を定義する。

1. 追加で具象型・基底型・`EntityComponent` の一覧すべてに出る。別の具象型は基底型の一覧に混ざり、追加順で並ぶ。
2. 即時削除で全一覧から消える。遅延削除は `FlushPendingDestroys` まで出続け、flush 後に消える。
3. `DestroyEntity`(子孫つき)→ flush で、その Entity と子孫の全コンポーネントが消える(わざと `UnindexComponent` を外すと落ちる)。
4. 順序: A, B, C を追加し B を削除 → A, C。D を追加 → A, C, D。詰めが起きる件数(数百)でも相対順と `First()` が保たれる。
5. 詰めの後に残った要素を削除しても dangling が無い(位置の書き直しの検査)。
6. 同型 2 個を 1 Entity に付けると 2 件出る。
7. World 未所属の Entity は索引に出ない。
8. 観測者の `OnComponentAdded` の中で別コンポーネントを `AddComponent` しても両方が索引に入り、落ちない。
9. 走査中に同型を追加しても落ちない(訪問される)。走査中に別要素を即時削除しても落ちない(飛ばされる)。
10. 未知の型の問い合わせは空(map に挿入しない)。先に取った Range は、その型が追加された後も空のまま(取り直すと見える)。
11. `TypeRegistry` の全 `EntityComponent` 派生型の深さが `kMaxTypeDepth` 未満で、鎖が `EntityComponent` に到達する。
    対象は EngineTests にリンクされて登録された型(Engine / EditorRuntime / RenderIntegration / PhysicsIntegration)だけで、
    Camera / NavigationIntegration / Scripting / WorldPartition の型は見ない(それらは自分のテスト exe で最初の `AddComponent` 時に
    `IndexComponent` の `ZEN_CHECK` が止める)。型数の下限は実数より少し低く置き、登録の欠落に気付けるようにする。
12. 乱数で追加・削除・破棄・flush を混ぜ、各型の一覧が全走査(`Entities()` + `Cast<T>`)の結果と集合として一致する。
13. 順序の仕様: Entity A → B を生成し、コンポーネントを B → A の順に追加すると `First()` は B。削除して再追加した個体は末尾。
    slot の再利用(Entity を 65 個以上消してから生成)後も追加順。
14. Range を抱えたまま大量削除(墓石 > 生存数)→ Range 破棄 → `FlushPendingDestroys` で詰まる(`items.size() == live`)。
    headless で同期点を呼ばない場合は次の追加で詰まる。
15. 「Entity 単位の呼び手」の判定: 同型 2 個を 1 Entity に付けたとき、`owner->FindComponentByType<T>() == component` が真に
    なるのは索引順で先の個体だけ(逆順に付けても同じ)。置き換えサイトのガードは各モジュールのテストで固定する(ガードを消すと落ちる):
    `SpringArmTest.SecondArmOnSameEntityIsIgnoredUntilFirstIsRemoved`(ArmCount 1・子は最初の個体の長さ・最初を外すと 2 個目へ)、
    `PlacedSectorReloadTest.SecondPlacedComponentOnSameEntityIsNotAdoptedSeparately`(消費者の Prepare が 1 件)、
    `WorldNavigationUpdate.TwoObstaclesOnOneEntityTrackOneBox`(形の障害物 1 件・追跡の箱 1 件で最初の個体の大きさ)。
    併せて SpringArm のラグ状態の後始末(観測者だけ。Update のスイープ無し)を `SpringArmTest.RemovingTheArmComponentDropsItsLagState` /
    `DestroyingTheArmEntityDropsItsLagState` で固定する。
16. 単体構築(World 未所属)の Entity 同士は move できる。World 所属の Entity を move 構築の元にする・World 所属の Entity へ move 代入する・
    World 所属の Entity を move 代入の元にする、の 3 経路は `ZEN_CHECK` で止まる。これは `EXPECT_EXIT` の子プロセスで確かめる
    (`WorldTypeIndexDeathTest`。`CoreTests/UnattendedDeathTest.cpp` と同じ形。所属検査を外すと子が `exit(0)` まで進みテストが落ちる)。
    `FlushPendingDestroys` は要求キューが空でも `CompactPending` を飛ばさない(§7-14)。
17. コンポーネントの値の複製・書き戻し(D11): 32 個追加 → 最後の個体を値で退避 → 先頭 17 個を即時削除(詰めが走る)→ 退避値を書き戻し
    → ハンドル・所属が元のままで、その個体を削除しても索引が壊れない。ムーブ構築・ムーブ代入も identity を移さない。
    基底の演算子を暗黙に戻すと最後の削除が位置の `ZEN_CHECK` に当たる。

置き換え先の既存テスト(`PlayerStartTest` / `CameraDirectorTest` / `SpringArmTest` / `PlacedSectorReloadTest` /
`TerrainReloadBindingTest` / `WorldObserverTest` / `DeferredDestroyTest`)は無変更で通ること。

## 8. 計測

- 前後で Venice c01 の `[FramePhases]` Sim を比べる(Profile・`--direct`・700 フレーム・`stats.Meshlet` を入れない。
  先に `zen.dll … cook /Game/VeniceAll/PL_Venice.znasset --runtime --closure` で cooked の鮮度を揃える)。
  基準(2026-10-12 14:08、同じ Profile ビルド・cook closure 済み・`E:/Temp/UeSceneComparison/all/perf_zen_x/idx_base`):
  Sim 9.64 / 9.86 / 9.93 / 10.08 / 10.85 ms(100 フレーム区間 × 5、中央値 9.93)、Render 18.85〜19.18 ms、RenderWait 0.15〜0.28 ms。
- **結果(2026-10-12 15:3x、索引込みの Profile ビルド・`idx_after`、2 run × 5 区間)**: **Sim 0.041〜0.045 ms(中央値 0.043)**。
  Sim の 9.9 ms はほぼ全部が全走査 3 本だった。Render(CPU)は 18.95〜20.69 ms で不変。CPU フレームは約 29 ms → 約 20 ms に縮み、
  代わりに RenderWait が 5.3〜9.8 ms に出た(= GPU 待ち。フレームは CPU 律速から GPU 律速に移った)。
- 検証(2026-10-12): `Verify.ps1`(Debug・テスト exe 25 本)全 PASS、presubmit は本作業のファイルに違反なし、
  `Verify.ps1 -SkipTests -RenderChecks` の 5 シナリオ(distant-shadows / gltf-feature-tests / gpu-validation / mesh-streaming / texture-streaming)全 PASS
  (binder の地形検索と地形編集の経路を変えたため)。Codex: 設計 3 巡・実装 2 巡で指摘なしに収束。
  注意: 同日の rendergraph.dump の GPU パス和は run ごとに 20.2 / 24.9 / 26.7 / 28.9 ms と大きくばらつく(同じビルドでも)。起動前の
  VRAM 使用量が 4.1 GB(dwm 3.2 GB)あり、Venice を載せると専用 VRAM が逼迫している疑い。GPU 側の数字はこの run からは読まない。
- tick 別の内訳を出す CVar は無く、Tracy は手元の CLI と版が合わない(0.13.1 / 0.14.1)ので、効果が見込みより小さければ
  tick 別計測(`stats.Ticks` 相当)を別途足す。

## 9. 既知の制約・将来

- `World::Attach`(`EntityLifecycle.md` §3)を入れるとき、Attach 点で全コンポーネントを `IndexComponent` すること。
- managed の `HasComponentByTypeId` / `FindComponent`(`ComponentFieldAccess.cpp`)は per-entity 走査のまま(索引は World 単位の
  問い合わせで、1 Entity の問い合わせには関係ない)。
- 名前 → Entity の索引は本書の対象外。
- `OverlapEvents.md`(設計中)の「受け手ごとの問い合わせ」は、受け手の一覧を索引(`ColliderComponent` 基底または受け手専用の
  コンポーネント)から引く前提にできる。

## 10. 併せて直す記述

- `World.h`: 「World にコンポーネントのレジストリは持たない」(ComponentHandle::Resolve の説明)→ 「型 → 一覧の索引は持つが、
  `Resolve` は per-entity 走査のまま」。「slot_map の再配置(move)」→ ページ固定で動かない。
- `Entity.cpp`: 同じ slot_map のコメント。`Entity.h`: 「inline 容量 4」は `InplaceVector` が `std::vector` の別名なので効いていない旨。
- `WorldObserver.h`: 「コールバック中に World を変更しない」→ 再入 `AddComponent` が実在する(§3.3)前提の記述に。
- `DeferredDestroy.md` §「要求から同期点までの状態」: 索引にも出続ける。§5: entity 破棄時の component 単位通知は無いが、索引は
  World 内部で外す。即時破棄の「反復中は呼ばない」は `ComponentRange` の走査にもそのまま適用される(索引は壊れないが許可ではない)。
- `World.h` の `Entities()`: 読み取り専用 view を返す(D10)。既存の呼び手(範囲 for / `items()`)はそのまま通る。
- 既存の規約違反の掃除(触るファイルに限る): `World.h` の素の `int`(`int index` 等)、`World.h` / `WorldSpringArmAttachment.cpp` の
  製品比較コメント。
- `EntityReference.md` の「World に id の索引を足さない」: 永続 id の索引についての記述であると限定し、本書を参照。
- `EntityLifecycle.md` §3: Attach 点での一括登録(§9)。
- `WorldQueryAttachment.h` / `SpringArm.md` / `ResourceGenerationSwap.md` / `EntityAssembly.md`: 走査の記述を更新。
  `Navigation.md` は未追跡の別作業なので触らず、本書から参照する(`CollectWorldNavGeometry` の候補順と NavModifier の扱いは §6)。
- `PlayerStart.h`: 「並びは World のエンティティ登録順」→ PlayerStartComponent の追加順(`ComponentsOf`)。
  `ComponentVisualizer.h`: 「World を走査し」→ visualizer の対象型ごとに型索引を回す。
- `Entity.h`: move 構築 / 代入は手書き(D10 の所属検査)。`FindComponentByType<T>` は最初の一致で止める(§4.5)。
