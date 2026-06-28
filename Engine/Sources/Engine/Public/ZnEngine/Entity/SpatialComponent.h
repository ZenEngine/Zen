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
	ZNCLASS()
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

		ZNPROPERTY()
		Vector3f _location{};

		ZNPROPERTY()
		Quaternion _rotation{};

		ZNPROPERTY()
		Vector3f _scale{};

		SpatialComponent* _parent{ nullptr };
		std::vector<SpatialComponent*> _children{};
	};
}
