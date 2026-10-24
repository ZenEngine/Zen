#pragma once
#include <ZnEngine/Entity/EntityComponent.h>

namespace zen
{
	/**
	* Volumetric Fog(froxel 型。Docs/Design/VolumetricFog.md)の大域パラメータ。1 世界 1 個(複数あれば最後に同期した
	* ものが勝つ)。単位は物理: 密度 = 消散係数 σt [1/m]、アルベド = 散乱/消散、位相 = Henyey-Greenstein(g)。
	* 高さフォグ(基準高度から上へ指数減衰)+ 任意の 3D ノイズ。局所的な濃さは FogVolumeComponent で足す。
	*/
	ZNCLASS(AddComponentMenu = "Rendering/Environment/Volumetric Fog")
	class ZNENGINE_API VolumetricFogComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float Density() const noexcept { return _density; }
		void SetDensity(float value) noexcept { _density = value; MarkChanged(); }
		[[nodiscard]] float AlbedoR() const noexcept { return _albedoR; }
		[[nodiscard]] float AlbedoG() const noexcept { return _albedoG; }
		[[nodiscard]] float AlbedoB() const noexcept { return _albedoB; }
		[[nodiscard]] float Anisotropy() const noexcept { return _anisotropy; }
		void SetAnisotropy(float value) noexcept { _anisotropy = value; MarkChanged(); }
		[[nodiscard]] float BaseHeight() const noexcept { return _baseHeight; }
		[[nodiscard]] float HeightFalloff() const noexcept { return _heightFalloff; }
		[[nodiscard]] float MaxDistance() const noexcept { return _maxDistance; }
		[[nodiscard]] float SunScale() const noexcept { return _sunScale; }
		[[nodiscard]] float AmbientScale() const noexcept { return _ambientScale; }
		[[nodiscard]] float NoiseScale() const noexcept { return _noiseScale; }
		[[nodiscard]] float NoiseStrength() const noexcept { return _noiseStrength; }
		[[nodiscard]] float WindX() const noexcept { return _windX; }
		[[nodiscard]] float WindZ() const noexcept { return _windZ; }
		[[nodiscard]] float TemporalBlend() const noexcept { return _temporalBlend; }

	private:
		ZNPROPERTY() float _density{ 0.02f };       // σt(1/m)。0.02 = 50m で e^-1
		ZNPROPERTY() float _albedoR{ 0.9f };
		ZNPROPERTY() float _albedoG{ 0.9f };
		ZNPROPERTY() float _albedoB{ 0.9f };
		ZNPROPERTY() float _anisotropy{ 0.3f };     // HG g(前方散乱 = 太陽方向が明るい)
		ZNPROPERTY() float _baseHeight{ 0.0f };     // ワールド Y
		ZNPROPERTY() float _heightFalloff{ 0.02f }; // 1/m(基準高度より上で減衰。0 = 一様)
		ZNPROPERTY() float _maxDistance{ 500.0f };  // froxel の最終スライス(m)
		ZNPROPERTY() float _sunScale{ 1.0f };
		ZNPROPERTY() float _ambientScale{ 1.0f };
		ZNPROPERTY() float _noiseScale{ 0.0f };     // 1/m。0 = ノイズなし
		ZNPROPERTY() float _noiseStrength{ 0.5f };
		ZNPROPERTY() float _windX{ 0.0f };          // m/s
		ZNPROPERTY() float _windZ{ 0.0f };
		ZNPROPERTY() float _temporalBlend{ 0.9f };  // 履歴の重み
	};
}
