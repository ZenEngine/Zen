#pragma once
#include <ZnEngine/Entity/EntityHandle.h> // EntityRegistry(slot_map)。読み取り専用 view の土台

#include <atomic>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace zen
{
	class Entity;
	class EntityComponent;

	/**
	* World の型索引の 1 エントリ = 「型 T(とその派生)を持つコンポーネントの一覧」(Docs/Design/WorldTypeIndex.md §4.1)。
	* World が所有し、追加・削除の通知点で維持する。読み手(<see cref="ComponentRange"/>)は items / live を読むだけで、
	* 書き込みはゲームスレッドの追加・削除・同期点の中だけ。
	*
	* - items は**追加順**。削除は nullptr の墓石(O(1)・相対順を保つ)。詰めは走査が無いとき(iterating == 0)だけ行う
	* - iterating は並列位相(concurrent tick)の複数の読み手が同時に触る唯一の共有状態(atomic・relaxed で足りる:
	*   詰めはゲームスレッドの書き込み点でしか起きず、読み手と競合しない)
	*/
	struct ComponentTypeList final
	{
		std::vector<EntityComponent*> items{}; // 追加順。削除は nullptr の墓石
		uint32_t live{ 0 };                    // 生存数
		uint32_t tombstones{ 0 };              // 墓石数
		uint32_t depth{ 0 };                   // この型の深さ(EntityComponent = 0)。EntityComponent::_typeIndexPos の添字
		bool pendingCompact{ false };          // 走査中で詰めを見送った(同期点 / 次の追加・削除で再試行)
		mutable std::atomic<uint32_t> iterating{ 0 }; // 走査中の Range 数(> 0 の間は詰めない)
	};

	/**
	* <see cref="World::ComponentsOf"/> が返す軽量 Range(配列を作らない・ロックを取らない)。一時オブジェクトとして
	* tick / 関数の中で使い切ること(フレームを跨ぐ参照は ComponentHandle / EntityHandle)。
	*
	*   for (PlayerStartComponent* start : world.ComponentsOf<PlayerStartComponent>()) { ... }
	*   CameraComponent* first{ world.ComponentsOf<CameraComponent>().First() };
	*
	* 契約(Docs/Design/WorldTypeIndex.md §4.5):
	*  - 順序は追加順。基底型で引くと派生型が混ざるが、やはり追加順。First() = 生存する中で最も早く追加されたもの
	*  - 走査中の同型(祖先型)の AddComponent は末尾に付き、その走査でも訪問される。走査中の即時削除は墓石になり飛ばされる
	*    (壊れないが、即時破棄を走査中に呼ぶのは従来どおり禁止。遅延破棄は同期点まで出続ける)
	*  - 例外: **索引に無い型**(その World に一度も追加されていない型)の Range は静的な空の一覧を指し、取った後に初めて
	*    追加された同型を観測しない(索引に型を挿入しないため)。空の Range の本体は走らないので走査中の追加は起きないが、
	*    Range を抱えたまま追加した場合は取り直すこと(Count() / First() も空のまま)
	*  - 生存している間(ctor〜dtor)は一覧の詰めが起きない(list->iterating を RAII で増減)
	*  - 1 Entity に同型が 2 個あれば 2 件出る。Entity 単位の意味を持つ呼び手は
	*    `component == owner->FindComponentByType<T>()` で**その Entity の最初の個体だけ**を処理する
	*/
	template<typename T>
	class ComponentRange final
	{
	public:
		/** 終端の印(比較ごとに items.size() を読み直すので、走査中の push_back に耐える)。 */
		struct Sentinel final
		{
		};

		/** index ベースの前進イテレータ。墓石(nullptr)を飛ばす。 */
		class Iterator final
		{
		public:
			Iterator(const ComponentTypeList* list, const uint32_t index) noexcept
				: _list{ list }
				, _index{ index }
			{
				SkipTombstones();
			}

			[[nodiscard]] T* operator*() const noexcept
			{
				return static_cast<T*>(_list->items[_index]); // 単一継承 = offset 調整なし(Cast<T> と同じ前提)
			}

			Iterator& operator++() noexcept
			{
				++_index;
				SkipTombstones();
				return *this;
			}

			[[nodiscard]] bool operator==(Sentinel) const noexcept { return _index >= _list->items.size(); }
			[[nodiscard]] bool operator!=(Sentinel) const noexcept { return _index < _list->items.size(); }

		private:
			void SkipTombstones() noexcept
			{
				while (_index < _list->items.size() && _list->items[_index] == nullptr)
				{
					++_index;
				}
			}

			const ComponentTypeList* _list;
			uint32_t _index;
		};

		explicit ComponentRange(const ComponentTypeList& list) noexcept
			: _list{ &list }
		{
			_list->iterating.fetch_add(1, std::memory_order_relaxed);
		}

		ComponentRange(const ComponentRange& other) noexcept
			: _list{ other._list }
		{
			_list->iterating.fetch_add(1, std::memory_order_relaxed);
		}

		ComponentRange& operator=(const ComponentRange& other) noexcept
		{
			if (_list != other._list)
			{
				other._list->iterating.fetch_add(1, std::memory_order_relaxed);
				_list->iterating.fetch_sub(1, std::memory_order_relaxed);
				_list = other._list;
			}
			return *this;
		}

		~ComponentRange()
		{
			_list->iterating.fetch_sub(1, std::memory_order_relaxed);
		}

		[[nodiscard]] Iterator begin() const noexcept { return Iterator{ _list, 0 }; }
		[[nodiscard]] Sentinel end() const noexcept { return Sentinel{}; }

		/** 最初の生存要素(無ければ nullptr)。 */
		[[nodiscard]] T* First() const noexcept
		{
			const Iterator it{ begin() };
			return it != end() ? *it : nullptr;
		}

		/** 生存数(墓石を含まない)。 */
		[[nodiscard]] uint32_t Count() const noexcept { return _list->live; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _list->live == 0; }

	private:
		static_assert(std::is_base_of_v<EntityComponent, T>, "ComponentRange<T> の T は EntityComponent 派生であること");

		const ComponentTypeList* _list;
	};

	/**
	* <see cref="World::Entities"/> が返す**読み取り専用**の view(Docs/Design/WorldTypeIndex.md D10)。
	* 範囲 for(Entity& / const Entity&)・items()(key/value)・size()・empty()・get(id)・contains(id) を通す。
	* slot_map そのもの(erase / clear / emplace)は公開しない = 型索引の維持点(World の 3 点)を迂回して
	* Entity を消す経路を API から無くす。Entity の move 代入による差し替えも禁止(索引が追従しない)。
	*
	* TRegistry は EntityRegistry / const EntityRegistry(const は const Entity& を返す)。
	*/
	template<typename TRegistry>
	class BasicEntityView final
	{
	public:
		explicit BasicEntityView(TRegistry& registry) noexcept
			: _registry{ &registry }
		{
		}

		[[nodiscard]] auto begin() const noexcept { return _registry->begin(); }
		[[nodiscard]] auto end() const noexcept { return _registry->end(); }
		/** key/value の走査(`for (const auto& kv : world.Entities().items())`。kv.first = EntityHandle)。 */
		[[nodiscard]] auto items() const noexcept { return _registry->items(); }
		[[nodiscard]] uint32_t size() const noexcept { return _registry->size(); }
		[[nodiscard]] bool empty() const noexcept { return _registry->empty(); }
		[[nodiscard]] auto* get(const EntityHandle id) const noexcept { return _registry->get(id); }
		[[nodiscard]] bool contains(const EntityHandle id) const noexcept { return _registry->contains(id); }

	private:
		TRegistry* _registry;
	};

	using EntityView = BasicEntityView<EntityRegistry>;
	using ConstEntityView = BasicEntityView<const EntityRegistry>;
}
