#pragma once
#include "EntityComponent.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	/**
	* 空間コンポーネント(ローカル transform を持つ。UE USceneComponent 相当だが<b>コンポーネント階層は持たない</b>)。
	* transform の親子は Entity(GameObject)階層で表す(Unity 流)。1 エンティティ内のコンポーネントはフラット。
	*/
	ZNCLASS()
	class SpatialComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY();
	public:
		[[nodiscard]] SpatialComponent* AsSpatial() noexcept override { return this; }

		void SetLocalTransform(const Vector3f& translation, const Quaternion& rotation, const Vector3f& scale)
		{
			_translation = translation;
			_rotation = rotation;
			_scale = scale;
		}

		const Vector3f& GetLocalTranslation() const noexcept { return _translation; }
		const Quaternion& GetLocalRotation() const noexcept { return _rotation; }
		const Vector3f& GetLocalScale() const noexcept { return _scale; }

	private:
		ZNPROPERTY()
		Vector3f _translation{};

		ZNPROPERTY()
		Quaternion _rotation{};

		ZNPROPERTY()
		Vector3f _scale{};
	};
}
