#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Color.h>

namespace zen
{
	/**
	* 空の環境光(IBL)の強さを場面のデータとして持つ(Docs/Design/SkyLight.md)。1 ワールドに 1 つ置く想定
	* (複数あれば最後に同期されたものが勝つ。SkyAtmosphereComponent と同じ)。
	* 無ければ描画は従来どおり(大気から導出した物理値 = 強さ 1.0・下半球あり)。
	* 強さ × 色は IBL を焼く前のソースキューブに掛けるので、消費側(ライティング・反射・プローブの空補完・水面・
	* パストレーサ)は全部同じ値を見る。背景の空には掛けない(環境光だけ)。
	* 描画側は Renderer の SkyLightFeature(結線は RenderIntegration の SkyLightRenderBinder)。
	*/
	ZNCLASS(AddComponentMenu = "Rendering/Environment/Sky Light")
	class ZNENGINE_API SkyLightComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetIntensity() const noexcept { return _intensity; }
		void SetIntensity(float value) noexcept { _intensity = value; MarkChanged(); }
		[[nodiscard]] const LinearColor& GetColor() const noexcept { return _color; }
		void SetColor(const LinearColor& value) noexcept { _color = value; MarkChanged(); }
		[[nodiscard]] bool GetLowerHemisphereBlack() const noexcept { return _lowerHemisphereBlack; }
		void SetLowerHemisphereBlack(bool value) noexcept { _lowerHemisphereBlack = value; MarkChanged(); }

	protected:
		/** 空の環境光の倍率。1.0 = 大気から導出した物理値そのまま。1.0 以外は見た目のための上書き(比較の条件として場面に残す)。 */
		ZNPROPERTY()
		float _intensity{ 1.0f };

		/** 倍率に掛ける色。 */
		ZNPROPERTY()
		LinearColor _color{ 1.0f, 1.0f, 1.0f, 1.0f };

		/** true で下半球(地面側)を 0 にして焼く。false は大気の地面側(地面アルベド)をそのまま使う。 */
		ZNPROPERTY()
		bool _lowerHemisphereBlack{ false };
	};
}
