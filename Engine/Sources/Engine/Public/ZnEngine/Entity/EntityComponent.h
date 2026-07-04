#pragma once
#include <ZnEngine/EngineApi.h> // class ZNENGINE_API(UE 同様クラスごと export)用。派生コンポーネント全ヘッダへ連鎖
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

namespace zen
{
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
	ZNCLASS()
	class ZNENGINE_API EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		virtual ~EntityComponent() = default;
		[[nodiscard]] ComponentID GetComponentID() const noexcept { return _id; }

	private:
		friend class Entity;
		ComponentID _id{};
	};
}
