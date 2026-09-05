#pragma once
#include "LightComponent.h"

namespace zen
{
	// 点光源。
	ZNCLASS()
	class ZNENGINE_API PointLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 100 cd(明るめの電球目安)。intensity は cd(カンデラ=光度)。lumen 入力なら cd = lm / 4π。
		PointLightComponent() { _intensity = 100.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Point; }

		void SetAttenuationRadius(float radius) noexcept { _attenuationRadius = radius; MarkChanged(); }
		[[nodiscard]] float GetAttenuationRadius() const noexcept { return _attenuationRadius; }

	private:
		// 影響半径(m)。物理的な逆二乗 1/d² をこの距離でスムーズに 0 へ落とすソフトカットオフ(= カリング距離)。
		ZNPROPERTY(Keyable)
		float _attenuationRadius{ 10.0f };
	};
}
