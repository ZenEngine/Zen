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
		for (Entity& entity : world.Entities())
		{
			const PlayerStartComponent* const start{ entity.FindComponentByType<PlayerStartComponent>() };
			if (start == nullptr || !start->IsEnabled() || !AcceptsPlayer(start->GetPlayerIndex(), playerIndex))
			{
				continue;
			}
			outPoints.Add(PlayerStartPoint{
				.entity = entity.GetId(),
				.transform = ComputeWorldTransform(world, entity.GetId()),
				.playerIndex = start->GetPlayerIndex() });
		}
	}

	bool FindPlayerStart(World& world, const int32_t playerIndex, PlayerStartPoint& outPoint)
	{
		// 番号一致を優先し、誰でも可は「一致が無かったとき」の控えに回す(1 走査で両方拾う)。
		Entity* exact{ nullptr };
		Entity* fallback{ nullptr };
		for (Entity& entity : world.Entities())
		{
			const PlayerStartComponent* const start{ entity.FindComponentByType<PlayerStartComponent>() };
			if (start == nullptr || !start->IsEnabled() || !AcceptsPlayer(start->GetPlayerIndex(), playerIndex))
			{
				continue;
			}
			if (start->GetPlayerIndex() != kAnyPlayerStartIndex)
			{
				exact = &entity;
				break;
			}
			if (fallback == nullptr)
			{
				fallback = &entity;
			}
		}
		Entity* const chosen{ exact != nullptr ? exact : fallback };
		if (chosen == nullptr)
		{
			return false;
		}
		outPoint.entity = chosen->GetId();
		outPoint.transform = ComputeWorldTransform(world, chosen->GetId());
		outPoint.playerIndex = chosen->FindComponentByType<PlayerStartComponent>()->GetPlayerIndex();
		return true;
	}
}
