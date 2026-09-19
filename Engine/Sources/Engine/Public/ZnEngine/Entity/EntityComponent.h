#pragma once
#include <ZnEngine/EngineApi.h> // class ZNENGINE_API用。派生コンポーネント全ヘッダへ連鎖
#include <ZnEngine/Entity/EntityHandle.h> // 所有 Entity の焼き込み(MarkChanged が変更リストへ積む)
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

namespace zen
{
	class World;

	/** コンポーネントの安定 ID(当面プロセス内ユニーク。将来 Guid/永続化へ差し替え可)。 */
	struct ComponentID final
	{
		uint64_t value{ 0 };
		[[nodiscard]] bool IsValid() const noexcept { return value != 0; }
		[[nodiscard]] bool operator==(const ComponentID&) const noexcept = default;
	};

	/**
	* 全コンポーネントの基底。Entity が所有する(基底経由 delete のため virtual dtor が必須)。
	* ID は Entity が AddComponent/CreateComponent 時に採番する。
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
		virtual ~EntityComponent() = default;
		[[nodiscard]] ComponentID GetComponentID() const noexcept { return _id; }

		/**
		* 変更マーク(change tick 方式の変更検出)。値を書いた側(セッター/reflection 適用)が呼ぶ。
		* `_changedTick != World::CurrentChangeTick()` のときだけ World の「今フレームの変更 Entity リスト」へ
		* 所有 Entity を積む(フレーム内の重複マークは tick 比較で自動 dedup)。リストの消費者は
		* RenderSceneBinder::FlushChangedEntities(PreRender で SyncEntity → クリア)。tick 自体は消し込まない
		* (将来の遅延消費者=ネット同期/セーブ用に残す)。World 未所属(単体構築のテスト等)は no-op。
		*/
		void MarkChanged();

		/**
		* この component の変更が子孫まで波及するか(<see cref="ChangePropagation"/>)。既定は Entity。
		* TransformComponent だけが Subtree を返す。
		*/
		[[nodiscard]] virtual ChangePropagation GetChangePropagation() const noexcept
		{
			return ChangePropagation::Entity;
		}

		/** 最後に MarkChanged された時点の change tick(0 = 一度もマークされていない)。 */
		[[nodiscard]] uint32_t GetChangedTick() const noexcept { return _changedTick; }
		/** 所有 Entity(未所属 = 無効 id)/ 所属 World(未所属 = null)。可視化など「同エンティティの他 component」を引く用途。 */
		[[nodiscard]] EntityHandle GetOwner() const noexcept { return _owner; }
		[[nodiscard]] World* GetWorld() const noexcept { return _world; }

	private:
		friend class Entity; // _world/_owner は Entity::AddComponent が焼き込む(slot_map 移動でも値ごと安定)
		ComponentID _id{};
		World* _world{ nullptr };   // 所属 World(未所属=null なら MarkChanged は no-op)
		EntityHandle _owner{};          // 所有 Entity(変更リストへ積む ID)
		uint32_t _changedTick{ 0 }; // 最終マーク時の World change tick(World 側は 1 始まり=0 と衝突しない)
	};
}
