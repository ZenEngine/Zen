#include <ZnCore/Math/Vector3.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>

namespace zen
{
	namespace
	{
		[[nodiscard]] Vector3f ComponentwiseMultiply(const Vector3f& a, const Vector3f& b)
		{
			return Vector3f{ a.GetX() * b.GetX(), a.GetY() * b.GetY(), a.GetZ() * b.GetZ() };
		}
	}

	WorldTransform CombineTransforms(const WorldTransform& parent, const WorldTransform& local)
	{
		WorldTransform result{};
		result.scale = ComponentwiseMultiply(parent.scale, local.scale);
		result.rotation = parent.rotation * local.rotation;
		result.translation = parent.translation
			+ parent.rotation.RotateVector(ComponentwiseMultiply(parent.scale, local.translation));
		return result;
	}

	WorldTransform ComputeWorldTransform(World& world, EntityId id)
	{
		Entity* entity{ world.GetEntity(id) };
		if (entity == nullptr)
		{
			return WorldTransform{};
		}
		// 親を先に合成する(再帰。階層は浅い前提=スタック安全)。
		const WorldTransform parent{ !(entity->GetParent() == EntityId{})
			? ComputeWorldTransform(world, entity->GetParent())
			: WorldTransform{} };

		const TransformComponent* transform{ entity->FindComponentByType<TransformComponent>() };
		if (transform == nullptr)
		{
			return parent; // transform 無し=identity として素通し
		}
		return CombineTransforms(parent, WorldTransform{
			transform->GetLocalTranslation(), transform->GetLocalRotation(), transform->GetLocalScale() });
	}

	WorldTransform ToLocalTransform(const WorldTransform& parentWorld, const WorldTransform& world)
	{
		const Quaternion inverseRotation{ parentWorld.rotation.Conjugated() };
		const Vector3f delta{ inverseRotation.RotateVector(world.translation - parentWorld.translation) };

		const auto safeDivide{ [](float value, float divisor) noexcept
			{
				return divisor != 0.0f ? value / divisor : value; // scale 0 軸は除算しない(退化の保険)
			} };

		WorldTransform local{};
		local.translation = Vector3f{
			safeDivide(delta.GetX(), parentWorld.scale.GetX()),
			safeDivide(delta.GetY(), parentWorld.scale.GetY()),
			safeDivide(delta.GetZ(), parentWorld.scale.GetZ()) };
		local.rotation = inverseRotation * world.rotation;
		local.scale = Vector3f{
			safeDivide(world.scale.GetX(), parentWorld.scale.GetX()),
			safeDivide(world.scale.GetY(), parentWorld.scale.GetY()),
			safeDivide(world.scale.GetZ(), parentWorld.scale.GetZ()) };
		return local;
	}
}
