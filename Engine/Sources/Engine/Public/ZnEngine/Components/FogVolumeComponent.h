#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* 局所フォグボリューム(Docs/Design/VolumetricFog.md)。entity の TransformComponent が作る箱(ローカル [-1,1]³ ×
	* スケール)の内側に密度を足す。縁は Falloff(m)でフェード。最大 16 個(超過は無視・警告)。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Environment/Fog Volume")
	class ZNENGINE_API FogVolumeComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float Density() const noexcept { return _density; }
		void SetDensity(float value) noexcept { _density = value; MarkChanged(); }
		[[nodiscard]] float AlbedoR() const noexcept { return _albedoR; }
		[[nodiscard]] float AlbedoG() const noexcept { return _albedoG; }
		[[nodiscard]] float AlbedoB() const noexcept { return _albedoB; }
		[[nodiscard]] float Falloff() const noexcept { return _falloff; }

	private:
		ZNPROPERTY() float _density{ 0.1f };  // σt(1/m)。大域に加算
		ZNPROPERTY() float _albedoR{ 0.9f };
		ZNPROPERTY() float _albedoG{ 0.9f };
		ZNPROPERTY() float _albedoB{ 0.9f };
		ZNPROPERTY() float _falloff{ 1.0f };  // 縁のフェード幅(m)
	};
}
