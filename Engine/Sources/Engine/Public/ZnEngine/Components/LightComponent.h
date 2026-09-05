#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Color.h>

namespace zen
{
	// ライト種別(GPU 収集時の分岐。RTTI 非依存の判別子)。GpuLightType と値を揃える。
	enum class LightKind : uint32_t
	{
		Directional = 0,
		Point = 1,
		Spot = 2,
	};

	// 具象は DirectionalLightComponent / PointLightComponent。
	ZNCLASS(RequireComponent = TransformComponent)
	class ZNENGINE_API LightComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:

		// 種別(派生が上書き)。既定は Directional。
		[[nodiscard]] virtual LightKind GetLightKind() const noexcept { return LightKind::Directional; }

		void SetColor(const LinearColor& color) noexcept { _color = color; MarkChanged(); }
		[[nodiscard]] const LinearColor& GetColor() const noexcept { return _color; }

		void SetIntensity(float intensity) noexcept { _intensity = intensity; MarkChanged(); }
		[[nodiscard]] float GetIntensity() const noexcept { return _intensity; }

		// このライトが影を落とすか(オーサリング指定)。false のライトはシャドウ割当から外れる。
		void SetCastShadows(bool castShadows) noexcept { _castShadows = castShadows; MarkChanged(); }
		[[nodiscard]] bool GetCastShadows() const noexcept { return _castShadows; }

	protected:
		ComponentID _transformComponentId{};

		ZNPROPERTY(Keyable)
		LinearColor _color{ 1.0f, 1.0f, 1.0f, 1.0f };

		// 光の強さ。単位は派生種別で定義: DirectionalLight = lux(照度)/ Point・Spot = cd(カンデラ=光度)。
		// 物理既定値は各派生コンストラクタで設定する(基底単体は 1.0)。
		ZNPROPERTY(Keyable)
		float _intensity{ 1.0f };

		ZNPROPERTY(Keyable)
		bool _castShadows{ true };
	};
}
