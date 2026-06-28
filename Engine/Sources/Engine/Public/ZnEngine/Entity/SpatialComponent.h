#pragma once
#include "EntityComponent.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <vector>

namespace zen
{
	/**
	* 空間コンポーネント(transform と親子階層を持つ。UE USceneComponent 相当)。
	* 階層の張り替えは Entity が管理する(attach/detach)。Transform 等の中身は次段で足す。
	*/
	ZEN_CLASS()
	class SpatialComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY();
	public:
		[[nodiscard]] SpatialComponent* AsSpatial() noexcept override { return this; }

		void SetLocalTransform(const Vector3f& location, const Quaternion& rotation, const Vector3f& scale)
		{
			_location = location;
			_rotation = rotation;
			_scale = scale;
		}

		const Vector3f& GetLocalLocation() const noexcept { return _location; }
		const Quaternion& GetLocalRotation() const noexcept { return _rotation; }
		const Vector3f& GetLocalScale() const noexcept { return _scale; }

	private:
		friend class Entity;

		ZEN_PROPERTY()
		Vector3f _location{};

		ZEN_PROPERTY()
		Quaternion _rotation{};

		ZEN_PROPERTY()
		Vector3f _scale{};

		SpatialComponent* _parent{ nullptr };
		std::vector<SpatialComponent*> _children{};
	};
}
