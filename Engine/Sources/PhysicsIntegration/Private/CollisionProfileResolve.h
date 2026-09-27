#pragma once
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnCore/Strings/String.h>

namespace zen
{
	/**
	* コンポーネントの衝突設定(プリセット名 / 種別チャネル / 応答表)を物理のプロファイルへ解く
	* (Docs/Design/CollisionChannels.md)。プリセット名が空でなく、World の起動構成(WorldGameSettings)に
	* その名前があればそれを使う。無ければ(名前が空・設定未着・未知の名前)コンポーネントの生値をそのまま使う。
	* 結線層(WorldPhysicsAttachment / WorldQueryAttachment)の唯一の解決点。
	*/
	[[nodiscard]] inline PhysicsCollisionProfile ResolveCollisionProfile(const World& world, StringView preset,
		uint8_t objectChannel, uint64_t responses) noexcept
	{
		if (!preset.IsEmpty())
		{
			if (const WorldGameSettings* settings{ world.Subsystems().Get<WorldGameSettings>() })
			{
				if (const CollisionPresetDefinition* found{ settings->FindCollisionPreset(preset) })
				{
					return PhysicsCollisionProfile{ found->objectChannel, found->responses };
				}
			}
		}
		return PhysicsCollisionProfile{ objectChannel, responses };
	}
}
