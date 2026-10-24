#pragma once
// ColliderComponent 派生(Box/Sphere/Capsule)→ PhysicsShapeDesc の変換(モジュール Private 共有)。
// ボディ結線(WorldPhysicsAttachment)とボディ無しクエリ(WorldQueryAttachment)が同じ規則で形状を作る。
#include <ZnPhysics/PhysicsTypes.h>
#include <ZnEngine/Components/ColliderComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/Cast.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	/** collider + ワールドスケールから物理形状記述を作る(スケールは寸法へ焼き込み)。未知の派生は false。 */
	[[nodiscard]] inline bool BuildColliderShapeDesc(const ColliderComponent& collider, const Vector3f& worldScale,
		PhysicsShapeDesc& outShape)
	{
		const Vector3f absScale{ std::fabs(worldScale.GetX()), std::fabs(worldScale.GetY()),
			std::fabs(worldScale.GetZ()) };
		if (const BoxColliderComponent* box{ Cast<const BoxColliderComponent>(&collider) })
		{
			outShape.type = PhysicsShapeType::Box;
			outShape.halfExtents = Vector3f{
				box->GetHalfExtents().GetX() * absScale.GetX(),
				box->GetHalfExtents().GetY() * absScale.GetY(),
				box->GetHalfExtents().GetZ() * absScale.GetZ() };
			return true;
		}
		if (const SphereColliderComponent* sphere{ Cast<const SphereColliderComponent>(&collider) })
		{
			outShape.type = PhysicsShapeType::Sphere;
			outShape.radius = sphere->GetRadius()
				* (std::max)({ absScale.GetX(), absScale.GetY(), absScale.GetZ() });
			return true;
		}
		if (const CapsuleColliderComponent* capsule{ Cast<const CapsuleColliderComponent>(&collider) })
		{
			outShape.type = PhysicsShapeType::Capsule;
			outShape.radius = capsule->GetRadius() * (std::max)(absScale.GetX(), absScale.GetZ());
			outShape.halfHeight = capsule->GetHalfHeight() * absScale.GetY();
			return true;
		}
		return false; // 未知の collider 派生(結線しない)
	}

	/**
	* MeshCollider の形状ソース(Collision.md D5): 自身の _shapeSource が有効ならそれ、無効なら同エンティティの
	* StaticMeshComponent のメッシュ。どちらも無ければ null(結線せず警告 = §4-6「メッシュ源が無い」)。
	* 返す参照はコンポーネントの TResourcePtr(id + lazy 解決結果)。
	*/
	[[nodiscard]] inline const TResourcePtr<ResStaticMesh>* ResolveMeshColliderSource(
		Entity& entity, const MeshColliderComponent& collider)
	{
		if (collider.ShapeSource().GetResourceId().IsValid())
		{
			return &collider.ShapeSource();
		}
		if (const StaticMeshComponent* mesh{ entity.FindComponentByType<StaticMeshComponent>() };
			mesh != nullptr && mesh->Mesh().GetResourceId().IsValid())
		{
			return &mesh->Mesh();
		}
		return nullptr;
	}

	/** エンティティの ColliderComponent 派生を全部集める(§3-5: 複数 collider = 1 ボディの複合形状)。 */
	template<typename F>
	void ForEachCollider(const Entity& entity, F&& fn)
	{
		entity.ForEachComponent([&fn](const EntityComponent& component)
		{
			if (const ColliderComponent* collider{ Cast<const ColliderComponent>(&component) })
			{
				fn(*collider);
			}
		});
	}
}
