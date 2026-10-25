#pragma once
#include <ZnEngine/EngineApi.h> // class ZNENGINE_API用。派生コンポーネント全ヘッダへ連鎖
#include <ZnEngine/Entity/EntityHandle.h> // 所有 Entity の焼き込み(MarkChanged が変更リストへ積む)
#include <ZnEngine/Entity/ChangeSink.h>    // ChangeKind(変更の種類。MarkChanged の引数)
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>
#include <functional>  // std::hash
#include <type_traits>

namespace zen
{
	class World;
	class EntityComponent;

	/**
	* コンポーネントを指す**実行時ハンドル**(型なし)。`EntityHandle` と同じ位置づけで、**保存してはならない**
	* — `serial` はプロセス内の単調カウンタ、`owner` は World のセッション内でしか意味を持たない。
	*
	* - **同一性は `serial` だけで決まる**(等値・ハッシュ)。再利用されないので「既に無いものを名指す値」として
	*   使える(binder の冪等な遅延解放)。`owner` は `Resolve` を O(1) にするための付加情報で、World の外で
	*   組み立てている間は未定(無効)であり得る = 等値に含めると World へ入る前後で一致しなくなる。
	* - `ComponentHandle{ serial }` は「serial だけ分かっている」ハンドル(等値比較・binder の表引きには足りる。
	*   `Resolve` はできない)。`EntityComponent::GetComponentHandle()` は `owner` を詰めて返す。
	* - `ZNPROPERTY() ComponentHandle` は**型を問わないコンポーネント参照**として reflection に載る
	*   (`ReflectedKind::ComponentRef`)。型で絞るなら `TComponentHandle<T>`。どちらも値は保存されず、シリアライズの
	*   境界で `ObjectRefTranslator` が id へ変換する(`Docs/Design/EntityReference.md` §2)。
	*
	* 永続する同一性が要る場合は編集側の `ComponentId`(C# `EntityDocument` が採番しレベル/Prefab に保存する)を
	* 使うこと。両者は Entity と同じく**別の型として併存**する(ランタイム側を永続 ID へ「差し替える」のではない)。
	*/
	struct ComponentHandle
	{
		uint64_t serial{ 0 };
		EntityHandle owner{};

		[[nodiscard]] bool IsValid() const noexcept { return serial != 0; }
		[[nodiscard]] friend bool operator==(const ComponentHandle& a, const ComponentHandle& b) noexcept
		{
			return a.serial == b.serial;
		}

		/** 指しているコンポーネント(居なければ nullptr)。`owner` を引いて `serial` で走査する。定義は World.h。 */
		[[nodiscard]] inline EntityComponent* Resolve(World& world) const;
		[[nodiscard]] inline const EntityComponent* Resolve(const World& world) const;

		/** reflection の分類シグナル(`DescribeReflectedType` がダックタイプで読む)。型なし = 型制約なし。 */
		static constexpr bool kIsComponentRef{ true };
		[[nodiscard]] static const TypeInfo* ComponentRefType() noexcept { return nullptr; }
	};

	/**
	* 型つきのコンポーネント参照。**メンバは足さない**(`ComponentHandle` と同じレイアウト。型なしへ暗黙に渡せて、
	* スライスしても何も落ちない)。`T` はエディタのピッカーの絞り込みと `Resolve` 時の検査(`Cast<T>`)に使う。
	* 型なし → 型つきは明示変換(この時点では検査しない。合わなければ `Resolve` が nullptr を返す)。
	*/
	template<typename T>
	struct TComponentHandle final : ComponentHandle
	{
		TComponentHandle() = default;
		explicit TComponentHandle(const ComponentHandle& untyped) noexcept : ComponentHandle{ untyped } {}
		template<typename U>
			requires (!std::is_same_v<U, T> && std::is_base_of_v<T, U>)
		TComponentHandle(const TComponentHandle<U>& other) noexcept : ComponentHandle{ other } {} // Derived → Base

		/** 居なければ / 型が合わなければ nullptr。定義は World.h。 */
		[[nodiscard]] inline T* Resolve(World& world) const;
		[[nodiscard]] inline const T* Resolve(const World& world) const;

		[[nodiscard]] static const TypeInfo* ComponentRefType() noexcept { return &T::StaticTypeInfo(); }
	};

	static_assert(sizeof(TComponentHandle<EntityComponent>) == sizeof(ComponentHandle)); // 型つきはメンバを足さない

	/**
	* 全コンポーネントの基底。Entity が所有する(基底経由 delete のため virtual dtor が必須)。
	* ハンドルは Entity が AddComponent/CreateComponent 時に採番する。
	* 型判定は RTTI を使わず reflection の `Cast<T>`(`ZnCore/Reflection/Cast.h`)で行う
	* (旧 AsSpatial/AsLight 等の型ごとの手書き仮想は撤廃。ZEN_REFLECT_BODY の GetTypeInfo が動的型を返す)。
	*/
	/**
	* 変更マークの伝播範囲。「この component が変わったとき、子孫 Entity まで再導出が要るか」を型で決める。
	* 子孫の world transform は親チェーンの TransformComponent だけで決まる(ComputeWorldTransform)ので、
	* Subtree を返すのは TransformComponent のみ。それ以外の component に閉じた値(ライトの強度など)は
	* 子孫に影響しないため Entity で足りる。
	* 呼び出し側ではなく**型**で決めるのは、reflection / C# からの書き込み(ComponentFieldAccess)も
	* 同じ MarkChanged を通るため = 書き込み経路を増やしても取りこぼさない。
	*/
	enum class ChangePropagation : uint8_t
	{
		Entity = 0,
		Subtree = 1,
	};

	ZNCLASS()
	class ZNENGINE_API EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		EntityComponent() = default;
		virtual ~EntityComponent() = default;

		// 値の複製・代入は**個体の identity を持ち込まない**: ハンドル(_id)・所属(_world/_owner)・変更 tick・型索引内の位置
		// (_typeIndexPos)は Entity::AddComponent と World の型索引が焼き込む真実で、別の個体や退避した値から
		// コピーすると「同じ serial が 2 個」「索引位置の巻き戻し(詰めの後に古い位置を持ち込む)」になる。
		// 派生クラスの暗黙のコピー/ムーブはこの基底の演算子を呼ぶので、フィールド(値)だけが複製される。
		EntityComponent(const EntityComponent&) noexcept {}
		EntityComponent& operator=(const EntityComponent&) noexcept { return *this; }
		EntityComponent(EntityComponent&&) noexcept {}
		EntityComponent& operator=(EntityComponent&&) noexcept { return *this; }

		/** 自分を指すハンドル(`owner` 込み = World 所属なら `Resolve` できる)。 */
		[[nodiscard]] ComponentHandle GetComponentHandle() const noexcept { return ComponentHandle{ _id.serial, _owner }; }

		/**
		* 変更マーク(change tick 方式の変更検出)。値を書いた側(セッター/reflection 適用)が呼ぶ。
		* `_changedTick != World::CurrentChangeTick()` のときだけ World の「今フレームの変更 Entity リスト」へ
		* 所有 Entity を積む(フレーム内の重複マークは tick 比較で自動 dedup)。リストの消費者は
		* RenderSceneBinder::FlushChangedEntities(PreRender で SyncEntity → クリア)。tick 自体は消し込まない
		* (将来の遅延消費者=ネット同期/セーブ用に残す)。World 未所属(単体構築のテスト等)は no-op。
		*/
		void MarkChanged() { MarkChanged(DefaultChangeKind()); }
		/**
		* 変更の種類を明示する版(Docs/Design/ComponentBinding.md R2)。購読中の全 sink の未消費表へは**毎回**積む(sink ごとに
		* 無ければ挿入・あれば OR)。従来の変更リストへは tick で dedup して 1 回だけ。
		*/
		void MarkChanged(ChangeKind kind);

		/**
		* この component の変更が子孫まで波及するか(<see cref="ChangePropagation"/>)。既定は Entity。
		* TransformComponent だけが Subtree を返す。
		*/
		[[nodiscard]] virtual ChangePropagation GetChangePropagation() const noexcept
		{
			return ChangePropagation::Entity;
		}

		/**
		* 引数なしの MarkChanged が積む変更の種類。既定は Fields(値の差し替え)。TransformComponent は Transform
		* (姿勢だけ = 消費者は姿勢の更新だけで済ませられる)。型で決めるのは、reflection / C# からの書き込みも同じ
		* MarkChanged() を通るため(GetChangePropagation と同じ理由)。
		*/
		[[nodiscard]] virtual ChangeKind DefaultChangeKind() const noexcept
		{
			return ChangeKind::Fields;
		}

		/** 最後に MarkChanged された時点の change tick(0 = 一度もマークされていない)。 */
		[[nodiscard]] uint32_t GetChangedTick() const noexcept { return _changedTick; }
		/** 所有 Entity(未所属 = 無効 id)/ 所属 World(未所属 = null)。可視化など「同エンティティの他 component」を引く用途。 */
		[[nodiscard]] EntityHandle GetOwner() const noexcept { return _owner; }
		[[nodiscard]] World* GetWorld() const noexcept { return _world; }

		/**
		* 反射の祖先鎖の深さの上限(EntityComponent を 0 とする)。World の型索引(Docs/Design/WorldTypeIndex.md D4)が
		* 深さ別の一覧内位置をコンポーネント側に持つための配列長。登録済みの型は深さ 2 まで。上限以上は World が ZEN_CHECK で止める。
		*/
		static constexpr uint32_t kMaxTypeDepth{ 8 };

	private:
		friend class Entity; // _world/_owner は Entity::AddComponent が焼き込む(値なので Entity の格納場所に依存しない)
		friend class World;  // _typeIndexPos は World の型索引(IndexComponent / UnindexComponent / 詰め)だけが読み書きする
		ComponentHandle _id{};
		World* _world{ nullptr };   // 所属 World(未所属=null なら MarkChanged は no-op)
		EntityHandle _owner{};          // 所有 Entity(変更リストへ積む ID)
		uint32_t _changedTick{ 0 }; // 最終マーク時の World change tick(World 側は 1 始まり=0 と衝突しない)
		uint32_t _typeIndexPos[kMaxTypeDepth]{}; // 深さ d の型一覧(World::_componentsByType)内での自分の位置。World 未所属は未使用
	};
}

template<>
struct std::hash<zen::ComponentHandle>
{
	[[nodiscard]] size_t operator()(const zen::ComponentHandle& handle) const noexcept
	{
		return std::hash<uint64_t>{}(handle.serial);
	}
};
