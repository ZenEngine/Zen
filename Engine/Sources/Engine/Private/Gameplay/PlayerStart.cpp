#include <ZnEngine/Gameplay/PlayerStart.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>

namespace zen
{
	namespace
	{
		/** 地点側の番号と問い合わせ側の番号の突き合わせ(どちらかが「誰でも可」なら通る)。 */
		[[nodiscard]] bool AcceptsPlayer(const int32_t startIndex, const int32_t requestedIndex) noexcept
		{
			return startIndex == kAnyPlayerStartIndex
				|| requestedIndex == kAnyPlayerStartIndex
				|| startIndex == requestedIndex;
		}
	}

	void CollectPlayerStarts(World& world, const int32_t playerIndex, TArray<PlayerStartPoint>& outPoints)
	{
		// 型索引を追加順に回す(= 置いた順。Entity 数に依存しない。Docs/Design/WorldTypeIndex.md §6)。個体ごとに 1 件。
		for (const PlayerStartComponent* start : world.ComponentsOf<PlayerStartComponent>())
		{
			if (!start->IsEnabled() || !AcceptsPlayer(start->GetPlayerIndex(), playerIndex))
			{
				continue;
			}
			const EntityHandle owner{ start->GetOwner() };
			outPoints.Add(PlayerStartPoint{
				.entity = owner,
				.transform = ComputeWorldTransform(world, owner),
				.playerIndex = start->GetPlayerIndex() });
		}
	}

	bool FindPlayerStart(World& world, const int32_t playerIndex, PlayerStartPoint& outPoint)
	{
		// 番号一致を優先し、誰でも可は「一致が無かったとき」の控えに回す(1 走査で両方拾う)。
		// 選んだ**個体**を保持する(Entity を保持して再検索しない = 返す番号は選んだ個体のもの)。
		const PlayerStartComponent* exact{ nullptr };
		const PlayerStartComponent* fallback{ nullptr };
		for (const PlayerStartComponent* start : world.ComponentsOf<PlayerStartComponent>())
		{
			if (!start->IsEnabled() || !AcceptsPlayer(start->GetPlayerIndex(), playerIndex))
			{
				continue;
			}
			if (start->GetPlayerIndex() != kAnyPlayerStartIndex)
			{
				exact = start;
				break;
			}
			if (fallback == nullptr)
			{
				fallback = start;
			}
		}
		const PlayerStartComponent* const chosen{ exact != nullptr ? exact : fallback };
		if (chosen == nullptr)
		{
			return false;
		}
		const EntityHandle owner{ chosen->GetOwner() };
		outPoint.entity = owner;
		outPoint.transform = ComputeWorldTransform(world, owner);
		outPoint.playerIndex = chosen->GetPlayerIndex();
		return true;
	}
}
