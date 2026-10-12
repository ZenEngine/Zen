#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Containers/Array.h>
#include <cstdint>

namespace zen
{
	class World;

	/** 「誰でも可」を表すプレイヤー番号(component 側の既定・問い合わせ側の「番号を問わない」の両方)。 */
	inline constexpr int32_t kAnyPlayerStartIndex{ -1 };

	/** 見つかった開始地点 1 件(エンティティと、階層を合成したワールド TRS)。 */
	struct PlayerStartPoint final
	{
		EntityHandle entity{};
		WorldTransform transform{};
		/** 地点が受け入れるプレイヤー番号(<see cref="kAnyPlayerStartIndex"/> = 誰でも可)。 */
		int32_t playerIndex{ kAnyPlayerStartIndex };
	};

	/**
	* World から PlayerStartComponent を集める(**選び方の方針は持たない** = 見つかった順に並べて返すだけ。
	* ランダム/近い順/空いている所、はゲーム側が決める)。
	*
	* 突き合わせ規則: 無効化された地点は除外。`playerIndex` が <see cref="kAnyPlayerStartIndex"/> なら
	* 全部、そうでなければ「番号が一致」か「地点側が誰でも可」。並びは PlayerStartComponent の**追加順**
	* (World の型索引 `World::ComponentsOf`。Docs/Design/WorldTypeIndex.md §4.5。レベルを読み直しても同じ = 決定的)。
	*/
	ZNENGINE_API void CollectPlayerStarts(World& world, int32_t playerIndex, TArray<PlayerStartPoint>& outPoints);

	/**
	* 上の規則で最初の 1 件を返す(見つからなければ false、outPoint は触らない)。
	* **番号が一致する地点を、誰でも可の地点より優先する** — 一致が 1 つも無いときだけ誰でも可へ落ちる。
	*/
	[[nodiscard]] ZNENGINE_API bool FindPlayerStart(World& world, int32_t playerIndex, PlayerStartPoint& outPoint);
}
