#pragma once
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

namespace zen
{
	class SpatialComponent;
	class LightComponent;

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
	* spatial 判定は RTTI を使わず仮想 `AsSpatial()` で行う(RTTI 無効ビルドでも動く)。
	*/
	ZNCLASS()
	class EntityComponent
	{
		ZEN_REFLECT_BODY();
	public:
		virtual ~EntityComponent() = default;
		[[nodiscard]] ComponentID GetComponentID() const noexcept { return _id; }
		[[nodiscard]] virtual SpatialComponent* AsSpatial() noexcept { return nullptr; }
		// ライト判定も RTTI を使わず仮想で行う(AsSpatial と同じ流儀)。
		[[nodiscard]] virtual LightComponent* AsLight() noexcept { return nullptr; }

	private:
		friend class Entity;
		ComponentID _id{};
	};
}
