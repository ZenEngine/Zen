#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	/**
	* 物理ベースの大気散乱(Hillaire 2020)コンポーネント。1 ワールドに 1 つ置く想定
	* (複数あれば最後に同期されたものが勝つ)。散乱係数などの単位は 1/km、半径・高度は km。
	* 太陽方向は既定でシーンの DirectionalLight に連動する(_useDirectionalLightAsSun)。
	* 連動を切った場合はこのエンティティの回転から取る(DirectionalLight と同じ規約:
	* forward(-Z) = 光の進行方向。つまり太陽へ向かう方向 = 回転 × (0,0,+1))。
	* 描画側は Renderer の SkyAtmosphereFeature(結線は RenderSceneBinder::SyncSkyAtmosphere)。
	*/
	ZNCLASS(AddComponentMenu = "Rendering/Environment/Sky Atmosphere")
	class ZNENGINE_API SkyAtmosphereComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float GetBottomRadiusKm() const noexcept { return _bottomRadiusKm; }
		[[nodiscard]] float GetTopRadiusKm() const noexcept { return _topRadiusKm; }
		[[nodiscard]] const Vector3f& GetRayleighScattering() const noexcept { return _rayleighScattering; }
		[[nodiscard]] float GetRayleighScaleHeightKm() const noexcept { return _rayleighScaleHeightKm; }
		[[nodiscard]] const Vector3f& GetMieScattering() const noexcept { return _mieScattering; }
		[[nodiscard]] const Vector3f& GetMieExtinction() const noexcept { return _mieExtinction; }
		[[nodiscard]] float GetMieScaleHeightKm() const noexcept { return _mieScaleHeightKm; }
		[[nodiscard]] float GetMiePhaseG() const noexcept { return _miePhaseG; }
		[[nodiscard]] const Vector3f& GetAbsorptionExtinction() const noexcept { return _absorptionExtinction; }
		[[nodiscard]] const LinearColor& GetGroundAlbedo() const noexcept { return _groundAlbedo; }
		[[nodiscard]] const LinearColor& GetSunColor() const noexcept { return _sunColor; }
		[[nodiscard]] float GetSunIntensity() const noexcept { return _sunIntensity; }
		[[nodiscard]] float GetMultipleScatteringFactor() const noexcept { return _multipleScatteringFactor; }
		[[nodiscard]] float GetKilometersPerWorldUnit() const noexcept { return _kilometersPerWorldUnit; }
		[[nodiscard]] float GetRayMarchMinSpp() const noexcept { return _rayMarchMinSpp; }
		[[nodiscard]] float GetRayMarchMaxSpp() const noexcept { return _rayMarchMaxSpp; }
		[[nodiscard]] bool GetFastSky() const noexcept { return _fastSky; }
		[[nodiscard]] bool GetFastAerialPerspective() const noexcept { return _fastAerialPerspective; }
		[[nodiscard]] bool GetRenderSunDisk() const noexcept { return _renderSunDisk; }
		[[nodiscard]] bool GetUseDirectionalLightAsSun() const noexcept { return _useDirectionalLightAsSun; }

		void SetSunIntensity(float intensity) noexcept { _sunIntensity = intensity; MarkChanged(); }

	protected:
		// 既定値は地球大気(Hillaire 2020 のデモと同じ)。

		/** 惑星半径(km)。world Y=0 がこの高度=地表になる。 */
		ZNPROPERTY()
		float _bottomRadiusKm{ 6360.0f };

		/** 大気上端の半径(km)。 */
		ZNPROPERTY()
		float _topRadiusKm{ 6460.0f };

		/** Rayleigh 散乱係数(1/km)。 */
		ZNPROPERTY()
		Vector3f _rayleighScattering{ 0.005802f, 0.013558f, 0.033100f };

		/** Rayleigh 密度のスケールハイト(km)。 */
		ZNPROPERTY()
		float _rayleighScaleHeightKm{ 8.0f };

		/** Mie 散乱係数(1/km)。 */
		ZNPROPERTY()
		Vector3f _mieScattering{ 0.003996f, 0.003996f, 0.003996f };

		/** Mie 消散係数(1/km)。散乱以上であること(差が吸収になる)。 */
		ZNPROPERTY()
		Vector3f _mieExtinction{ 0.004440f, 0.004440f, 0.004440f };

		/** Mie 密度のスケールハイト(km)。 */
		ZNPROPERTY()
		float _mieScaleHeightKm{ 1.2f };

		/** Mie 位相関数の異方性 g。 */
		ZNPROPERTY()
		float _miePhaseG{ 0.8f };

		/** オゾン層の吸収係数(1/km)。 */
		ZNPROPERTY()
		Vector3f _absorptionExtinction{ 0.000650f, 0.001881f, 0.000085f };

		/** 地表のアルベド。0 だと地面→大気の多重散乱が消えて空が純青へ寄りすぎる(実地球の平均は 0.1〜0.3 程度)。 */
		ZNPROPERTY()
		LinearColor _groundAlbedo{ 0.25f, 0.22f, 0.18f, 1.0f };

		/** 太陽光の色(イルミナンス = 色 × 強度)。 */
		ZNPROPERTY()
		LinearColor _sunColor{ 1.0f, 1.0f, 1.0f, 1.0f };

		/**
		* 太陽光の強度(物理値 lux。晴天 ≈ 10万)。DirectionalLight 連動時(既定)はライトの強度が
		* 使われ、この値は連動オフ時のみ有効。内部レンジへのプリ露出は同期側(SyncSkyAtmosphere)が掛ける。
		*/
		ZNPROPERTY()
		float _sunIntensity{ 100000.0f };

		/** 多重散乱の寄与倍率(0 で単散乱のみ)。 */
		ZNPROPERTY()
		float _multipleScatteringFactor{ 1.0f };

		/** ワールド単位 → km の変換係数(既定 0.001 = 1 unit = 1 m)。 */
		ZNPROPERTY()
		float _kilometersPerWorldUnit{ 0.001f };

		/** フルレイマーチ時の可変サンプル数 [min, max]。 */
		ZNPROPERTY()
		float _rayMarchMinSpp{ 4.0f };

		ZNPROPERTY()
		float _rayMarchMaxSpp{ 14.0f };

		/** 遠景スカイを SkyView LUT で描く(高速)。false ならフルレイマーチ(高品質)。 */
		ZNPROPERTY()
		bool _fastSky{ true };

		/** ジオメトリ手前の散乱を 3D LUT で描く(高速)。 */
		ZNPROPERTY()
		bool _fastAerialPerspective{ true };

		/** 太陽ディスクを描く。 */
		ZNPROPERTY()
		bool _renderSunDisk{ true };

		/** 太陽方向をシーンの DirectionalLight(先頭)に連動させる。false ならこのエンティティの回転を使う。 */
		ZNPROPERTY()
		bool _useDirectionalLightAsSun{ true };
	};
}
