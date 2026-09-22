#pragma once
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnCore/Math/MathUtility.h> // Math::DegreesToRadians(正典)

namespace zen
{
	/**
	* アクティブなカメラ(CameraComponent を持つエンティティ)を CameraState へ解決する。
	* エンジンは C# を知らない: C#(Blueprint 相当)はカメラエンティティの transform を動かす/将来 primary
	* フラグを立てるだけで、ここはそれを「読む」だけ(C#-agnostic)。
	*
	* v0: World 内で最初に見つかった CameraComponent を採用する(primary フラグ導入後はそれを優先)。
	* 姿勢は ComputeWorldTransform(親子合成)、FOV は度→ラジアン。near/far は CameraState 既定
	* (near=0.1 / far=0=reverse-Z 無限遠)。カメラが無ければ false(呼び手は自由カメラ等へフォールバック)。
	*/
	[[nodiscard]] inline bool ResolveActiveCamera(World& world, CameraState& outCamera)
	{
		CameraComponent* camera{ nullptr };
		EntityHandle cameraId{};
		for (Entity& entity : world.Entities())
		{
			if (CameraComponent* found{ entity.FindComponentByType<CameraComponent>() })
			{
				camera = found;
				cameraId = entity.GetId();
				break;
			}
		}
		if (camera == nullptr)
		{
			return false;
		}

		const WorldTransform world_transform{ ComputeWorldTransform(world, cameraId) };
		outCamera.position = world_transform.translation;
		outCamera.rotation = world_transform.rotation;
		outCamera.fovYRadians = Math::DegreesToRadians(camera->GetFieldOfView());
		outCamera.sourceEntityRaw = static_cast<uint64_t>(cameraId); // ポストプロセスのカメラ層の紐づけ
		// near/far は CameraState 既定(reverse-Z 無限遠)を維持する。
		return true;
	}
}
