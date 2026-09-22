#pragma once
#include "LightComponent.h"

namespace zen
{
	// 点光源。
	ZNCLASS(AddComponentMenu = "Rendering/Light/Point Light")
	class ZNENGINE_API PointLightComponent : public LightComponent
	{
		ZEN_REFLECT_BODY()
	public:
		// 既定 100 cd(明るめの電球目安)。intensity は cd(カンデラ=光度)。lumen 入力なら cd = lm / 4π。
		PointLightComponent() { _intensity = 100.0f; }

		[[nodiscard]] LightKind GetLightKind() const noexcept override { return LightKind::Point; }

		void SetAttenuationRadius(float radius) noexcept { _attenuationRadius = radius; MarkChanged(); }
		[[nodiscard]] float GetAttenuationRadius() const noexcept { return _attenuationRadius; }

		void SetSourceRadius(float radius) noexcept { _sourceRadius = radius; MarkChanged(); }
		[[nodiscard]] float GetSourceRadius() const noexcept { return _sourceRadius; }

	private:
		// 影響半径(m)。物理的な逆二乗 1/d² をこの距離でスムーズに 0 へ落とすソフトカットオフ(= カリング距離)。
		ZNPROPERTY(Keyable)
		float _attenuationRadius{ 10.0f };

		// 発光体の半径(m)。0 = 点光源。0 より大きいと鏡面ハイライトが球面積光源として広がる
		//(代表点法 + エネルギー正規化。拡散と減衰は中心点のまま)。電球 ≈ 0.03、シーリングライト ≈ 0.2。
		ZNPROPERTY(Keyable)
		float _sourceRadius{ 0.0f };
	};
}
