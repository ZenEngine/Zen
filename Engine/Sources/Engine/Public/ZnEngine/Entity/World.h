#pragma once
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/ComponentTypeIndex.h> // 型 → コンポーネント一覧の索引(ComponentTypeList / ComponentRange / EntityView)
#include <ZnEngine/Entity/WorldObserver.h>
#include <ZnEngine/Entity/ChangeSink.h> // 変更の多消費者化(sink ごとの未消費表。ComponentBinding.md R3)
#include <ZnEngine/Entity/WorldSubsystem.h> // per-world サブシステムのコレクション(ライフサイクル所有)
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	class DebugDrawQueue;

	/** World::RuntimeId の払い出し(プロセス内で単調増加。DLL ごとに別の数え方にならないよう Engine の 1 か所に置く)。 */
	[[nodiscard]] ZNENGINE_API uint64_t AllocateWorldRuntimeId() noexcept;

	/**
	* Entity の生成の記述(<see cref="World::CreateEntity(const EntitySpawnDesc&)"/>)。供給元(エディタ同期・cooked の実体化・
	* World の複製・ゲームの spawn)が違っても Entity を作る入口はこれ 1 つ(Docs/Design/EntityCreationAndValues.md)。
	* 部品は作った後で <see cref="Entity::CreateComponent"/>、値は ReadComponentValues(ZnEngine/Entity/ComponentValues.h)。
	*/
	struct EntitySpawnDesc final
	{
		std::string name{};
		EntityHandle parent{};      // 無効 = ルート
		int32_t index{ -1 };        // 兄弟の中の位置(< 0 = 末尾)。親が無効でも ≥ 0 ならルートの並びへ入れる
		bool visible{ true };       // 永続の可視フラグ
		bool hasStableKey{ false }; // 安定キーを差し替える(レベル由来 / 複製)。false = 実行時生成の通し番号のまま
		Entity::StableKeyKind stableKeyKind{ Entity::StableKeyKind::Level };
		uint64_t stableKey{ 0 };
	};

	/**
	* シーン(配置 Entity の集合)。Entity は slot_map で所有し、EntityHandle(安定ハンドル)で参照/削除する。
	* エンティティは<b>親子階層</b>を成す(transform の親子はエンティティの親子で表す)。階層の真実は本クラスが持ち、
	* Entity の _parent/_children を一貫して更新する。ルートは <see cref="Roots"/>。
	*
	* **型索引**(Docs/Design/WorldTypeIndex.md): 「型 T を持つコンポーネントを全部」は <see cref="ComponentsOf"/> が
	* Entity 数に依存しない費用で返す(追加順・墓石削除・走査中の追加に耐える)。索引は World が追加・削除の 3 点
	* (NotifyComponentAdded / NotifyComponentRemoving / DestroyEntityImmediate)で維持し、観測者(WorldObserver)とは
	* 役割を分ける(索引 = 集合、観測者 = 層を跨ぐミラーの通知)。<see cref="Entities"/> は読み取り専用 view を返し、
	* 維持点を迂回する erase / emplace を API から無くす。
	*
	* **per-world サブシステム**: 各層のアスペクト(描画=WorldRenderAttachment 等)は <see cref="Subsystems"/>
	* (<see cref="WorldSubsystemCollection"/>)が型キーで所有する。規約:
	*  - 登録/初期化/終了は**合成ルート(EngineLoop 等)のみ**(単一書き手): Register×N → Initialize()、
	*    停止時 Deinitialize()(**初期化の逆順=手書き detach 順は不要**)。play/stop は BeginPlay()/EndPlay()。
	*  - 破棄順は登録順の逆(DestroyInstances)。相互依存は DeclareDependencies で宣言(同一モジュール内)。
	*  - World 破棄前に所有者が Deinitialize() すること(GPU 等の下位資源より先に畳む契約=dtor で check)。
	*/
	class World
	{
	public:
		World()
			: _subsystems{ *this, u8"world subsystem" } // コレクションは owner=World& を保持(ctor では未使用)
		{
		}
		~World()
		{
			// 添付/購読の外し漏れ=寿命契約違反(添付物・観測者が参照する下位資源が既に死んでいる恐れ)。
			// World dtor はエンティティを**通知なしで**畳む(観測者は先に解除されている前提)。
			// サブシステムは合成ルート/所有者が dtor より先に Deinitialize すること(下位資源より先に畳む契約)。
			ZEN_CHECK(!_subsystems.IsInitialized());
			ZEN_CHECK(_observers.empty());
			ZEN_CHECK(_changeSubscriptions.empty()); // 変更の購読も RAII で解除済みの契約(ChangeSink.h)
		}

		World(const World&) = delete;
		World& operator=(const World&) = delete;

		/**
		* プロセス内で一意の番号(World を作るたびに増える。0 は使わない)。アドレスと違って、壊した World の番号を
		* 後から作った World が引き継がない = 古い参照(C# の WorldContext 等)が別の World を指さない。保存しない。
		*/
		[[nodiscard]] uint64_t RuntimeId() const noexcept { return _runtimeId; }

		/** per-world サブシステムのコレクション(所有)。Register/Initialize/BeginPlay/EndPlay/Deinitialize。 */
		[[nodiscard]] WorldSubsystemCollection& Subsystems() noexcept { return _subsystems; }
		[[nodiscard]] const WorldSubsystemCollection& Subsystems() const noexcept { return _subsystems; }

		/**
		* 構造変更の観測者を登録する(非所有。破棄前に必ず <see cref="RemoveObserver"/> すること)。
		* 発火規約は <see cref="WorldObserver"/> を参照。
		*/
		void AddObserver(WorldObserver& observer)
		{
			_observers.push_back(&observer);
		}

		/** 観測者を解除する(未登録は no-op)。 */
		void RemoveObserver(WorldObserver& observer)
		{
			std::erase(_observers, &observer);
		}

		/** ルート(親なし)で Entity を生成し、その安定 ID を返す。 */
		EntityHandle CreateEntity()
		{
			const EntityHandle id{ _entities.emplace() };
			// component 追加/削除の通知(Entity 側の API から発火)のために所属を焼き込む。
			// slot_map はページ固定で要素を動かさない(Entity* は erase まで安定。再配置は起きない)。
			if (Entity* entity{ GetEntity(id) })
			{
				entity->_world = this;
				entity->_id = id;
				// 安定キーの既定 = 実行時生成の通し番号(Docs/Design/GameVerificationLoop.md §5.1)。
				// レベル由来の個体は流し込む側が SetStableKey で Level に差し替える。
				entity->_stableKind = Entity::StableKeyKind::Spawned;
				entity->_stableValue = ++_spawnSerial;
			}
			_roots.push_back(id);
			return id;
		}

		/** 安定キーを差し替える(レベル読み込み / 複製が呼ぶ。実行時生成の個体は既定のまま)。 */
		void SetStableKey(EntityHandle id, Entity::StableKeyKind kind, uint64_t value)
		{
			if (Entity* entity{ GetEntity(id) })
			{
				entity->_stableKind = kind;
				entity->_stableValue = value;
			}
		}

		/** 実行時生成の通し番号の現在値(次に生成する個体は +1)。スナップショットのハッシュ対象。 */
		[[nodiscard]] uint64_t SpawnSerial() const noexcept { return _spawnSerial; }

		/** 名前付きでルート Entity を生成する。 */
		EntityHandle CreateEntity(std::string name)
		{
			const EntityHandle id{ CreateEntity() };
			if (Entity* entity{ GetEntity(id) })
			{
				entity->SetName(std::move(name));
			}
			return id;
		}

		/**
		* 記述どおりに Entity を生成する(親子・並び・可視・安定キー)。部品はまだ無い = 完成通知(NotifyEntityReady)は呼び手が
		* 「その Entity の部品と値が揃った」時点で出す(UE の SpawnActor の後の FinishSpawning にあたる)。
		*/
		EntityHandle CreateEntity(const EntitySpawnDesc& desc)
		{
			const EntityHandle id{ CreateEntity(desc.name) };
			if (desc.hasStableKey)
			{
				SetStableKey(id, desc.stableKeyKind, desc.stableKey);
			}
			// 親が無効で index も無い(末尾)なら、生成時のルートの末尾のまま(付け替えない)。
			if (desc.parent != EntityHandle{} || desc.index >= 0)
			{
				(void)SetParent(id, desc.parent, desc.index);
			}
			SetVisible(id, desc.visible); // 既定 true なら no-op
			return id;
		}

		// ----- 破棄(Docs/Design/DeferredDestroy.md)-----
		// 既定は**遅延**: 要求はキューに積まれ、同期点 <see cref="FlushPendingDestroys"/> でまとめて実行される。
		// 同期点までは対象は完全に生きている(GetEntity で引ける・検索に出る・通知も飛んでいない)ので、
		// 反復中/コールバック中/スクリプトの Update 中に呼んでも、手元のポインタと走査は壊れない。
		// フレームを跨ぐ参照は従来どおりハンドルで持つこと(同期点を越えたポインタは無効)。

		/**
		* Entity の破棄を**要求**する(子孫ごと)。実行は次の同期点。無効/失効ハンドルは no-op。
		* 同じ対象への重複要求は安全(2 回目は同期点で失効ハンドルとして no-op に落ちる)。
		*/
		void DestroyEntity(EntityHandle id)
		{
			if (GetEntity(id) != nullptr)
			{
				_pendingDestroys.push_back(PendingDestroy{ id, ComponentHandle{} });
			}
		}

		/**
		* 同期点: 要求済みの破棄を**要求順**にまとめて実行する(観測者への通知もここで飛ぶ)。
		* World の所有者が、フレーム内の決まった 1 点で呼ぶ(EngineLoop は描画同期 FlushChangedEntities の直前。
		* プレビュー等の自前 World も同じ位置)。ヘッドレスの World(テスト/ツール)は所有者が任意の安全点で呼ぶ。
		*
		* 実行中の観測者コールバックが更に破棄を要求してもよい(キューへ積まれ、同じ flush 内で処理される)。
		* **再入は禁止**(コールバックや World の走査中から呼ばない=呼んだ時点で「遅延」の意味が消える)。
		*/
		void FlushPendingDestroys()
		{
			ZEN_CHECK(!_flushingDestroys);
			if (!_pendingDestroys.empty())
			{
				_flushingDestroys = true;
				// 処理中に要求が増え得るので index で回す(push_back の再配置に備えて要素は値で取る)。
				for (size_t i{ 0 }; i < _pendingDestroys.size(); ++i)
				{
					const PendingDestroy request{ _pendingDestroys[i] };
					if (!request.component.IsValid())
					{
						DestroyEntityImmediate(request.entity);
					}
					else if (Entity* entity{ GetEntity(request.entity) })
					{
						entity->DestroyComponentImmediate(request.component);
					}
				}
				_pendingDestroys.clear();
				_flushingDestroys = false;
			}
			// 同期点 = 型索引の詰めの回収点。走査中(Range を抱えたまま)で見送った一覧を、キューが空でもここで詰める
			// (Range を抱えたまま即時削除が溜まった場合も、Range が消えた後の同期点で必ず回収される。D3)。
			CompactPending();
		}

		/** 未実行の破棄要求があるか(テスト/診断用)。 */
		[[nodiscard]] bool HasPendingDestroys() const noexcept { return !_pendingDestroys.empty(); }

		/**
		* Entity を**その場で**破棄する(子孫ごと。親/ルートからも外す)。観測者へは子が先・親が後の順で通知する。
		*
		* オーケストレーション層専用(エディタ同期の適用・プレビュー/サムネイルの差し替え・World の総入れ替え等)。
		* 「外して同フレームで付け直す」順序に依存する処理は遅延だと順序が入れ替わるため、こちらを使う。
		* **反復中・観測者コールバック中・ゲームプレイコードからは呼ばない**(手元のポインタと走査を壊す)。
		*/
		void DestroyEntityImmediate(EntityHandle id)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			DetachFromParent(id, *entity);

			const std::vector<EntityHandle> children{ entity->_children }; // コピーしてから再帰
			for (const EntityHandle child : children)
			{
				DestroyEntityImmediate(child);
			}
			// 破棄の直前に通知する(components はまだ読める)。子の破棄の観測者が親を触った可能性に備えて、
			// ポインタは引き直す(slot_map はページ固定なので再配置はしないが、erase 済みなら nullptr になる)。
			if (Entity* dying{ GetEntity(id) })
			{
				for (WorldObserver* observer : _observers)
				{
					observer->OnEntityDestroyed(id, *dying);
				}
				// 型索引から外す(OnEntityDestroyed を配った後・erase の直前 = コールバックの中では索引にまだ居る。D7)。
				// Entity 破棄では component 単位の OnComponentRemoving は飛ばないので、World 内部でまとめて外す。
				dying->ForEachComponent([this](EntityComponent& component) { UnindexComponent(component); });
			}
			_entities.erase(id);
		}

		/**
		* child を parent(無効= ルート)の index 位置へ付け替える(index<0 で末尾)。
		* 自分自身/自分の子孫への付け替えは拒否して false(循環を許すと DestroyEntity と
		* 描画同期のサブツリー再帰が無限再帰するため、階層は常にツリーを不変条件とする)。
		*/
		bool SetParent(EntityHandle child, EntityHandle parent, int32_t index = -1)
		{
			Entity* childEntity{ GetEntity(child) };
			if (childEntity == nullptr || child == parent)
			{
				return false;
			}
			// 循環ガード: parent の祖先チェーンに child がいたら拒否(スクリプトの setParent からも呼ばれる)。
			for (EntityHandle ancestor{ parent }; !(ancestor == EntityHandle{});)
			{
				if (ancestor == child)
				{
					return false;
				}
				const Entity* ancestorEntity{ GetEntity(ancestor) };
				ancestor = ancestorEntity != nullptr ? ancestorEntity->GetParent() : EntityHandle{};
			}
			DetachFromParent(child, *childEntity);
			childEntity->_parent = parent;
			InsertChild(SiblingList(parent), child, index);
			// 親替えは world transform(階層合成)を変える=変更リストへ積む(コンポーネント書き込みを
			// 伴わない構造変更なので World が直接積む)。子孫の追従は flush 側の SyncEntity 再帰が担保。
			// 種類は Transform(子孫のワールド姿勢が変わるだけで、構造の再導出は要らない。ComponentBinding.md §2.1)。
			AddChangedEntity(child, ChangePropagation::Subtree, ChangeKind::Transform);
			// 可視性の階層合成も親に依存する(隠れた親の木への付け替え/そこからの脱出)。
			RecomputeVisibleInHierarchy(child, ParentVisibleInHierarchy(parent));
			return true;
		}

		// ----- 可視性(Docs/Design/EntityVisibility.md)。導出は World の 1 か所 -----

		/**
		* 永続の可視フラグを設定する(既定 true。保存/cook/Clone/C#/Cutscene が触る値)。
		* 変更が無ければ no-op。変更時はサブツリーの VisibleInHierarchy を再計算し、合成値が変わった entity
		* だけを変更リストへ積む(描画側は flush → SyncEntity で追従。WorldObserver の通知は増やさない)。
		*/
		void SetVisible(EntityHandle id, bool visible)
		{
			SetVisibilityFlag(id, Entity::kFlagVisible, visible);
		}

		/**
		* エディタの一時非表示(Outliner の目アイコン)を設定する(既定 false)。保存/cook/Clone 対象外。
		* ゲーム側 World には存在しない概念(CloneWorld が落とす)。
		*/
		void SetEditorHidden(EntityHandle id, bool hidden)
		{
			SetVisibilityFlag(id, Entity::kFlagEditorHidden, hidden);
		}

		[[nodiscard]] Entity* GetEntity(EntityHandle id) { return _entities.get(id); }
		[[nodiscard]] const Entity* GetEntity(EntityHandle id) const { return _entities.get(id); }

		/** トップレベル(親なし)エンティティ。 */
		[[nodiscard]] const std::vector<EntityHandle>& Roots() const noexcept { return _roots; }

		/**
		* 全 Entity の**読み取り専用** view(範囲 for / items() / size() / get()。<see cref="EntityView"/>)。走査順は slot index 順
		* (空き index の再利用が始まると生成順と一致しない)。slot_map そのものは公開しない = 型索引の維持点を迂回する
		* erase / emplace / Entity の move 代入による差し替えは API から無い(D10)。
		* 「型 T を持つものを全部」の問い合わせは全走査ではなく <see cref="ComponentsOf"/> を使う(Entity 数に依存しない)。
		*/
		[[nodiscard]] EntityView Entities() noexcept { return EntityView{ _entities }; }
		[[nodiscard]] ConstEntityView Entities() const noexcept { return ConstEntityView{ _entities }; }

		// ----- 型索引(Docs/Design/WorldTypeIndex.md)-----
		// 「型 T(とその派生)を持つコンポーネントを全部」を O(1) で返す。追加時に祖先鎖の全型へ登録する(D2)ので、
		// 基底型(LightComponent / ColliderComponent …)で引いても派生型を辿らない。
		// 契約は ComponentRange を参照(追加順・遅延破棄は同期点まで出続ける・走査中の追加は訪問される・
		// Range は一時オブジェクトとして使い切る・ゲームスレッドで書き、並列位相からは読み取りのみ)。

		/** T を持つコンポーネントの一覧(T は EntityComponent 派生)。無ければ空の Range(索引に型を挿入しない)。 */
		template<typename T>
		[[nodiscard]] ComponentRange<T> ComponentsOf()
		{
			static_assert(std::is_base_of_v<EntityComponent, T>, "ComponentsOf<T> の T は EntityComponent 派生であること");
			return ComponentRange<T>{ FindComponentTypeList(T::StaticTypeInfo()) };
		}

		/** 型を値で受ける版(managed / 可視化用)。要素は EntityComponent* で返す(実型は type かその派生)。 */
		[[nodiscard]] ComponentRange<EntityComponent> ComponentsOf(const TypeInfo& type)
		{
			return ComponentRange<EntityComponent>{ FindComponentTypeList(type) };
		}

		/** T を持つコンポーネントの生存数(ComponentsOf<T>().Count() と同じ。const World から引ける)。 */
		template<typename T>
		[[nodiscard]] uint32_t ComponentCountOf() const
		{
			static_assert(std::is_base_of_v<EntityComponent, T>, "ComponentCountOf<T> の T は EntityComponent 派生であること");
			return FindComponentTypeList(T::StaticTypeInfo()).live;
		}

		/** T の一覧のスロット数(生存 + 墓石。詰めの観測用 = テスト/診断)。 */
		template<typename T>
		[[nodiscard]] uint32_t ComponentSlotCountOf() const
		{
			static_assert(std::is_base_of_v<EntityComponent, T>, "ComponentSlotCountOf<T> の T は EntityComponent 派生であること");
			return static_cast<uint32_t>(FindComponentTypeList(T::StaticTypeInfo()).items.size());
		}

		/** 索引に一覧を持つ型の数(問い合わせだけでは増えないことの観測用 = テスト/診断)。 */
		[[nodiscard]] uint32_t IndexedComponentTypeCount() const noexcept
		{
			return static_cast<uint32_t>(_componentsByType.size());
		}

		// ----- 変更検出(Docs/Design/ComponentBinding.md R2 / R3 / §3)-----
		// コンポーネントのセッターが MarkChanged で、購読中の全 sink(描画 = RenderSceneBinder、将来は物理・アニメ)の
		// 未消費表へ「無ければ挿入・あれば OR」で積む。各 sink は自分の同期点(描画 = Extract の flush)で表を丸ごと
		// 引き取る。並列位相(TickScheduler の SetConcurrent)からのコンポーネント書き込みは既存前提どおり禁止
		// (表は素の vector / unordered_map = スレッド安全にしない)。

		/**
		* 現在の change tick(1 始まり)。EntityComponent::MarkChanged が最終マーク時刻として component に写す
		* (<see cref="EntityComponent::GetChangedTick"/>。古さの判定 = SplineComponent::Curve 等)。
		* 変更の積み方(sink の表)の dedup には使わない(表の単位で dedup する)。
		*/
		[[nodiscard]] uint32_t CurrentChangeTick() const noexcept { return _changeTick; }

		/**
		* change tick を前進させる(フレームの区切り。描画の flush が表を引き取った直後に呼ぶ)。
		* 「このフレームにマークされた」の判定が GetChangedTick == CurrentChangeTick になる。
		*/
		void AdvanceChangeTick() noexcept { ++_changeTick; }

		/**
		* 変更 Entity を積む(購読中の全 sink の未消費表へ)。
		* コンポーネントを特定できない構造変更(SetParent / DestroyComponent / 可視性)や外部の明示無効化はここへ直接積む。
		* kind の既定は Structure(= 作り直し。安全側)、scope の既定は Subtree(子孫のワールド姿勢も再導出)。
		* コンポーネントの値の変更は EntityComponent::MarkChanged(型が kind と伝播範囲を決める)。
		*/
		void AddChangedEntity(EntityHandle id,
			ChangePropagation scope = ChangePropagation::Subtree,
			ChangeKind kind = ChangeKind::Structure)
		{
			RecordChange(id, kind, scope == ChangePropagation::Subtree, 0); // 部品を特定できない = entityWide
		}

		// ----- 変更の多消費者化(sink ごとの未消費表。Docs/Design/ComponentBinding.md R3 / §3)-----
		// 位相の違う消費者(物理 = Update、描画 = Extract)が 1 本のリストを共有すると、消費と消費の間の変更を
		// 取りこぼす。sink ごとに表を持ち、各 sink が自分の同期点で丸ごと引き取る。dedup は表の単位
		// (消費済みなら同じ tick でも再び入る)。表の所有は World、識別は ChangeSink のアドレス。

		/** 購読する(非所有。破棄前に必ず <see cref="UnsubscribeChanges"/>。二重購読は契約違反)。 */
		void SubscribeChanges(ChangeSink& sink)
		{
			ZEN_CHECK(FindChangeSubscription(sink) == nullptr);
			_changeSubscriptions.push_back(ChangeSubscription{ &sink, {}, {} });
		}

		void UnsubscribeChanges(ChangeSink& sink)
		{
			std::erase_if(_changeSubscriptions, [&sink](const ChangeSubscription& s) { return s.sink == &sink; });
		}

		/**
		* sink の未消費表を out へ丸ごと引き取り(swap = 容量再利用。積まれた順)、表を空にする。
		* 未購読の sink は契約違反(ZEN_CHECK)。並列位相から呼ばない(表は素の vector)。
		*/
		void TakeChanges(ChangeSink& sink, std::vector<EntityChangeRecord>& out)
		{
			out.clear();
			ChangeSubscription* subscription{ FindChangeSubscription(sink) };
			ZEN_CHECK(subscription != nullptr);
			if (subscription == nullptr)
			{
				return;
			}
			std::swap(out, subscription->records);
			subscription->index.clear();
		}

		/** sink の未消費件数(テスト / 診断用)。未購読は 0。 */
		[[nodiscard]] size_t PendingChangeCount(const ChangeSink& sink) const noexcept
		{
			for (const ChangeSubscription& s : _changeSubscriptions)
			{
				if (s.sink == &sink)
				{
					return s.records.size();
				}
			}
			return 0;
		}

		/**
		* 全 sink の表へ 1 件積む(Entity の記録が無ければ挿入・あれば併合 = kind を OR し subtree を立て、部品の列挙へ足す)。
		* EntityComponent::MarkChanged(componentSerial = 自分の ComponentHandle)/ AddChangedEntity(0 = 部品を特定できない)が呼ぶ。
		* 購読が無ければ何もしない。
		*/
		void RecordChange(EntityHandle id, ChangeKind kind, bool subtree, uint64_t componentSerial)
		{
			const uint64_t key{ static_cast<uint64_t>(id) };
			for (ChangeSubscription& s : _changeSubscriptions)
			{
				const auto it{ s.index.find(key) };
				if (it == s.index.end())
				{
					s.index.emplace(key, static_cast<uint32_t>(s.records.size()));
					EntityChangeRecord& record{ s.records.emplace_back() };
					record.entity = id;
					record.Add(kind, subtree, componentSerial);
				}
				else
				{
					s.records[it->second].Add(kind, subtree, componentSerial);
				}
			}
		}

		/** 完成通知を受けた entity か(無効 id は false)。結線層は Ready 前の追加・変更を無視する(ComponentBinding.md D5)。 */
		[[nodiscard]] bool IsReady(EntityHandle id) const noexcept
		{
			const Entity* entity{ GetEntity(id) };
			return entity != nullptr && entity->IsReady();
		}

		/**
		* entity の**完成**を通知する(component が全て付き、フィールドも適用済み)。組み立てた側が呼ぶ。
		* World は「いつ完成か」を知らない(CreateEntity 直後は空の器)ので、生成器の責務。
		*/
		void NotifyEntityReady(EntityHandle id)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			entity->_flags = static_cast<uint8_t>(entity->_flags | Entity::kFlagReady); // 観測者へ配る前に立てる(コールバック内で IsReady が真)
			for (WorldObserver* observer : _observers)
			{
				observer->OnEntityReady(id, *entity);
			}
		}

		/** スクリプトのアンカーの値を置き換えたことを通知する(ReadComponentValues が呼ぶ)。 */
		void NotifyScriptValuesChanged(EntityHandle id, ScriptComponent& anchor)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			for (WorldObserver* observer : _observers)
			{
				observer->OnScriptValuesChanged(id, *entity, anchor);
			}
		}

		/** スクリプトの取り付けのバッチを開く / 閉じる(入れ子可。対で呼ぶ)。意味は WorldObserver::OnAttachBatchBegin。 */
		void BeginAttachBatch()
		{
			for (WorldObserver* observer : _observers)
			{
				observer->OnAttachBatchBegin();
			}
		}

		void EndAttachBatch()
		{
			for (WorldObserver* observer : _observers)
			{
				observer->OnAttachBatchEnd();
			}
		}

		/**
		* この World の線を受けるデバッグ描画キュー(非所有。描画の添付 = WorldRenderAttachment が自分の RenderScene の
		* キューを付け、外れるとき null に戻す)。null = 描くシーンが無い(サーバー・描画無しのテスト)= 積んでも捨てる。
		* 積むのは ZnEngine/Debug/WorldDebugDraw.h の DebugDraw::Line(World&, …) 等。
		*/
		void SetDebugDrawSink(DebugDrawQueue* const sink) noexcept { _debugDrawSink = sink; }
		[[nodiscard]] DebugDrawQueue* DebugDrawSink() const noexcept { return _debugDrawSink; }

	private:
		friend class Entity; // component 追加/削除の通知点(Entity の API から発火)

		/** 破棄要求 1 件。component が無効なら entity 破棄、有効ならその entity の component 破棄。 */
		struct PendingDestroy final
		{
			EntityHandle entity{};
			ComponentHandle component{};
		};

		/** Entity::DestroyComponent の受け口(遅延)。実行は FlushPendingDestroys。 */
		void RequestDestroyComponent(EntityHandle entity, ComponentHandle component)
		{
			_pendingDestroys.push_back(PendingDestroy{ entity, component });
		}

		void NotifyComponentAdded(EntityHandle id, Entity& entity, EntityComponent& component)
		{
			// 観測者へ配る**前**に索引へ入れる(OnComponentAdded の中で ComponentsOf を引くと FindComponentByType と同じものが
			// 見える)。コールバック中の再入 AddComponent(ScriptHost の RequireComponent 解決)は実在するので、通知ループの間は
			// 索引コンテナの要素参照・イテレータを握らない(D7 / §3.3)。
			IndexComponent(component);
			for (WorldObserver* observer : _observers)
			{
				observer->OnComponentAdded(id, entity, component);
			}
		}

		void NotifyComponentRemoving(EntityHandle id, Entity& entity, EntityComponent& component)
		{
			for (WorldObserver* observer : _observers)
			{
				observer->OnComponentRemoving(id, entity, component);
			}
			// 観測者へ配った**後**に外す(OnComponentRemoving の中ではまだ索引に居る。D7)。
			UnindexComponent(component);
		}

		// ----- 型索引の維持(Docs/Design/WorldTypeIndex.md §4.3)。ゲームスレッドの追加・削除・同期点の中だけで呼ぶ -----

		/** type の深さ(EntityComponent = 0)。GetSuper() を nullptr まで数える。 */
		[[nodiscard]] static uint32_t ComponentTypeDepthOf(const TypeInfo& type) noexcept
		{
			uint32_t depth{ 0 };
			for (const TypeInfo* super{ type.GetSuper() }; super != nullptr; super = super->GetSuper())
			{
				++depth;
			}
			return depth;
		}

		/** type の一覧(無ければ空の一覧。索引に挿入しない)。 */
		[[nodiscard]] const ComponentTypeList& FindComponentTypeList(const TypeInfo& type) const noexcept
		{
			const auto it{ _componentsByType.find(&type) };
			return it != _componentsByType.end() ? it->second : _emptyComponentList;
		}

		/** 具象型 → … → EntityComponent の全型の一覧へ末尾追加する(追加順)。NotifyComponentAdded の先頭で呼ぶ。 */
		void IndexComponent(EntityComponent& component)
		{
			const TypeInfo& type{ component.GetTypeInfo() };
			ZEN_CHECK(ComponentTypeDepthOf(type) < EntityComponent::kMaxTypeDepth); // 鎖が深すぎる型 = kMaxTypeDepth を増やす(テスト §7-11 が全型を見る)
			for (const TypeInfo* current{ &type }; current != nullptr; current = current->GetSuper())
			{
				const uint32_t depth{ ComponentTypeDepthOf(*current) }; // 鎖は短い(≤ 2)ので型ごとに数え直してよい
				ComponentTypeList& list{ _componentsByType[current] };
				// 走査中で見送った詰めを、走査が終わっていれば先に済ませる(同期点を持たない headless World 向け)。
				if (list.pendingCompact && list.iterating.load(std::memory_order_relaxed) == 0)
				{
					CompactComponentTypeList(list);
				}
				list.depth = depth;
				component._typeIndexPos[depth] = static_cast<uint32_t>(list.items.size());
				list.items.push_back(&component);
				++list.live;
			}
		}

		/**
		* 全型の一覧から外す(墓石 = nullptr。相対順は変わらない)。NotifyComponentRemoving の末尾、および
		* DestroyEntityImmediate の _entities.erase 直前(dying の全コンポーネント)で呼ぶ。
		*/
		void UnindexComponent(EntityComponent& component)
		{
			for (const TypeInfo* current{ &component.GetTypeInfo() }; current != nullptr; current = current->GetSuper())
			{
				const auto it{ _componentsByType.find(current) };
				ZEN_CHECK(it != _componentsByType.end()); // 索引に無い = IndexComponent を通っていない(維持点の抜け)
				ComponentTypeList& list{ it->second };
				if (list.pendingCompact && list.iterating.load(std::memory_order_relaxed) == 0)
				{
					CompactComponentTypeList(list);
				}
				const uint32_t pos{ component._typeIndexPos[list.depth] };
				ZEN_CHECK(pos < list.items.size() && list.items[pos] == &component);
				list.items[pos] = nullptr;
				--list.live;
				++list.tombstones;
				MaybeCompact(list);
			}
		}

		/**
		* 墓石が生存数を超え(かつ kCompactMinTombstones 以上)たら詰める。走査中(iterating > 0)なら pendingCompact を立てて
		* 見送る(同期点 FlushPendingDestroys / 次の追加・削除で再試行)。
		*/
		void MaybeCompact(ComponentTypeList& list)
		{
			if (list.tombstones < kCompactMinTombstones || list.tombstones <= list.live)
			{
				return;
			}
			if (list.iterating.load(std::memory_order_relaxed) != 0)
			{
				list.pendingCompact = true;
				_anyPendingCompact = true;
				return;
			}
			CompactComponentTypeList(list);
		}

		/** 安定に詰める(相対順を保つ)。生存要素の _typeIndexPos[list.depth] を書き直す。走査が無いときだけ呼ぶ。 */
		void CompactComponentTypeList(ComponentTypeList& list)
		{
			ZEN_CHECK(list.iterating.load(std::memory_order_relaxed) == 0);
			uint32_t write{ 0 };
			const uint32_t count{ static_cast<uint32_t>(list.items.size()) };
			for (uint32_t read{ 0 }; read < count; ++read)
			{
				EntityComponent* component{ list.items[read] };
				if (component == nullptr)
				{
					continue;
				}
				component->_typeIndexPos[list.depth] = write;
				list.items[write] = component;
				++write;
			}
			ZEN_CHECK(write == list.live);
			list.items.resize(write);
			list.tombstones = 0;
			list.pendingCompact = false;
		}

		/** 同期点(FlushPendingDestroys の末尾)で、見送った詰めを全部試す。まだ走査中の一覧は次の同期点へ持ち越す。 */
		void CompactPending()
		{
			if (!_anyPendingCompact)
			{
				return;
			}
			bool remaining{ false };
			for (auto& entry : _componentsByType)
			{
				ComponentTypeList& list{ entry.second };
				if (!list.pendingCompact)
				{
					continue;
				}
				if (list.iterating.load(std::memory_order_relaxed) == 0)
				{
					CompactComponentTypeList(list);
				}
				else
				{
					remaining = true;
				}
			}
			_anyPendingCompact = remaining;
		}

		/** 親の階層合成可視性(ルート=親なしは true)。 */
		[[nodiscard]] bool ParentVisibleInHierarchy(EntityHandle parent) const
		{
			if (parent == EntityHandle{})
			{
				return true;
			}
			const Entity* parentEntity{ GetEntity(parent) };
			return parentEntity == nullptr || parentEntity->IsVisibleInHierarchy();
		}

		void SetVisibilityFlag(EntityHandle id, uint8_t flag, bool set)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			const uint8_t next{ static_cast<uint8_t>(set ? (entity->_flags | flag) : (entity->_flags & ~flag)) };
			if (next == entity->_flags)
			{
				return; // 変化なし(変更リストにも積まない)
			}
			entity->_flags = next;
			RecomputeVisibleInHierarchy(id, ParentVisibleInHierarchy(entity->_parent));
		}

		/**
		* id 以下のサブツリーの VisibleInHierarchy を再計算する。合成値が**変わった** entity だけ変更リストへ
		* 積む(描画側の追従点)。変わらなかった枝はそれ以上辿らない(子の合成値も不変)。
		*/
		void RecomputeVisibleInHierarchy(EntityHandle id, bool parentVisible)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			const bool visible{ parentVisible && entity->IsVisible() && !entity->IsEditorHidden() };
			if (visible == entity->IsVisibleInHierarchy())
			{
				return;
			}
			entity->_flags = static_cast<uint8_t>(visible
				? (entity->_flags | Entity::kFlagVisibleInHierarchy)
				: (entity->_flags & ~Entity::kFlagVisibleInHierarchy));
			AddChangedEntity(id);
			const std::vector<EntityHandle> children{ entity->_children }; // 再帰中の再配置に備えてコピー
			for (const EntityHandle child : children)
			{
				RecomputeVisibleInHierarchy(child, visible);
			}
		}

		// 親(無効なら _roots)の子リスト。
		std::vector<EntityHandle>& SiblingList(EntityHandle parent)
		{
			if (!(parent == EntityHandle{}))
			{
				if (Entity* parentEntity{ GetEntity(parent) })
				{
					return parentEntity->_children;
				}
			}
			return _roots;
		}

		void DetachFromParent(EntityHandle id, Entity& entity)
		{
			std::vector<EntityHandle>& siblings{ SiblingList(entity._parent) };
			std::erase(siblings, id);
			entity._parent = EntityHandle{};
		}

		static void InsertChild(std::vector<EntityHandle>& siblings, EntityHandle id, int32_t index)
		{
			if (index < 0 || static_cast<size_t>(index) >= siblings.size())
			{
				siblings.push_back(id);
			}
			else
			{
				siblings.insert(siblings.begin() + index, id);
			}
		}

		EntityRegistry _entities{};
		std::vector<EntityHandle> _roots{};
		uint64_t _spawnSerial{ 0 };               // 安定キー(Spawned)の通し番号。再利用しない
		const uint64_t _runtimeId{ AllocateWorldRuntimeId() }; // RuntimeId(プロセス内で一意)
		DebugDrawQueue* _debugDrawSink{ nullptr }; // 非所有(描画の添付が付け外しする)
		uint32_t _changeTick{ 1 };                // 1 始まり(コンポーネント初期値 0 と衝突しない=「一度もマークされていない」と区別する)
		std::vector<WorldObserver*> _observers{}; // 非所有(購読者が RAII で登録/解除。dtor で残存 check)
		/** 変更の購読 1 件 = sink と、その未消費表(records が積まれた順の本体、index は entity → records の添字)。 */
		struct ChangeSubscription final
		{
			ChangeSink* sink{ nullptr };
			std::vector<EntityChangeRecord> records{};
			std::unordered_map<uint64_t, uint32_t> index{};
		};
		std::vector<ChangeSubscription> _changeSubscriptions{}; // 非所有の sink(RAII で購読/解除。dtor で残存 check)
		[[nodiscard]] ChangeSubscription* FindChangeSubscription(const ChangeSink& sink) noexcept
		{
			for (ChangeSubscription& s : _changeSubscriptions)
			{
				if (s.sink == &sink)
				{
					return &s;
				}
			}
			return nullptr;
		}
		std::vector<PendingDestroy> _pendingDestroys{}; // 遅延破棄の要求キュー(同期点で要求順に実行。dtor では通知なしで捨てる)
		bool _flushingDestroys{ false };              // FlushPendingDestroys の再入検出
		// 型索引: 型キー(TypeInfo = 単一実体。GetTypeId はキーに使わない)→ その型(と派生)を持つコンポーネントの一覧。
		// unordered_map は rehash で要素の参照が無効化されないので、Range が const ComponentTypeList* を持てる。
		// _subsystems より前に宣言 = サブシステムの Deinitialize 中も引ける。dtor では何もしない(索引は Entity と同時に死ぬ)。
		std::unordered_map<const TypeInfo*, ComponentTypeList> _componentsByType{};
		ComponentTypeList _emptyComponentList{};      // 未知の型の問い合わせが返す空の一覧(索引に型を挿入しない)
		bool _anyPendingCompact{ false };             // pendingCompact の一覧がある(CompactPending の早期 return 用)
		static constexpr uint32_t kCompactMinTombstones{ 16 }; // この数未満の墓石は詰めない(小さな一覧の詰めの往復を避ける)
		// 型キー(TypeInfo=単一実体)→ 所有サブシステム(型消去)。順序を持たない=破棄順が要る添付は
		// 合成ルートが明示 Detach。
		// per-world サブシステム(所有)。**最後に宣言**=最初に破棄(添付物の dtor が _observers/_entities を
		// 参照するため、それらより先に畳む)。owner は *this(ctor 初期化リストで束縛)。
		WorldSubsystemCollection _subsystems;
	};
	//------------------------------------------------------------------
	// ComponentHandle / TComponentHandle<T> の解決(宣言は EntityComponent.h)。
	// owner を slot_map で O(1) に引き(世代照合つき)、その Entity の数要素を serial で走査する。
	// World は型 → 一覧の索引(ComponentsOf)は持つが、Resolve は per-entity 走査のまま
	// (1 Entity の問い合わせに World 単位の索引は関係ない。serial → 位置の表も持たない)。
	//------------------------------------------------------------------
	inline const EntityComponent* ComponentHandle::Resolve(const World& world) const
	{
		if (!IsValid())
		{
			return nullptr;
		}
		const Entity* entity{ world.GetEntity(owner) };
		if (entity == nullptr)
		{
			return nullptr;
		}
		const EntityComponent* found{ nullptr };
		entity->ForEachComponent([this, &found](const EntityComponent& component)
		{
			if (found == nullptr && component.GetComponentHandle().serial == serial) { found = &component; }
		});
		return found;
	}

	inline EntityComponent* ComponentHandle::Resolve(World& world) const
	{
		return const_cast<EntityComponent*>(Resolve(static_cast<const World&>(world)));
	}

	template<typename T>
	inline const T* TComponentHandle<T>::Resolve(const World& world) const
	{
		return Cast<T>(ComponentHandle::Resolve(world));
	}

	template<typename T>
	inline T* TComponentHandle<T>::Resolve(World& world) const
	{
		return Cast<T>(ComponentHandle::Resolve(world));
	}
}
