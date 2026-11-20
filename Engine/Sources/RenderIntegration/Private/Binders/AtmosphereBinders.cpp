// 単一レコード系(SkyAtmosphere / SkyLight / VolumetricClouds / VolumetricFog / Wind)の binder。
// いずれも「1 シーン 1 レコード」で、複数 component があれば最後に同期されたものが勝つ。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 値を作って、Feature の設定の
// メソッドをコマンドで積む(最後の 1 個が外れたら「無し」= 既定へ戻すコマンドを積む)。書くのは描画側のコマンドの適用。
#include "BinderCommon.h"
#include <ZnRenderer/RenderScene.h>              // コマンドの宛先(メソッドのポインタを積むだけ。呼ばない)。風は scene の欄
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/VolumetricCloudsFeature.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure
#include <ZnEngine/Components/SkyAtmosphereComponent.h>
#include <ZnEngine/Components/SkyLightComponent.h>
#include <ZnEngine/Components/VolumetricCloudComponent.h>
#include <ZnEngine/Components/VolumetricFogComponent.h>
#include <ZnEngine/Components/WindComponent.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace zen
{
	namespace
	{
		/** 単一レコード feature の共通骨格: 追跡 = ComponentHandle 集合。最後の 1 個が外れたら Clear。 */
		class SingleRecordBinderBase : public IComponentRenderBinder
		{
		public:
			void Release(const ComponentHandle componentHandle) override
			{
				if (_tracked.erase(componentHandle.serial) != 0 && _tracked.empty())
				{
					ClearRecord();
				}
			}

			void ReleaseAll() override
			{
				if (!_tracked.empty())
				{
					_tracked.clear();
					ClearRecord();
				}
			}

		protected:
			void Track(const uint64_t componentHandle) { _tracked.insert(componentHandle); }
			[[nodiscard]] bool IsTracked(const uint64_t componentHandle) const { return _tracked.contains(componentHandle); }
			[[nodiscard]] size_t TrackedCount() const noexcept { return _tracked.size(); }
			virtual void ClearRecord() = 0;

		private:
			std::unordered_set<uint64_t> _tracked{};
		};

		class SkyAtmosphereRenderBinder final : public SingleRecordBinderBase
		{
		public:
			explicit SkyAtmosphereRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~SkyAtmosphereRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return SkyAtmosphereComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const SkyAtmosphereComponent& component{ *Cast<SkyAtmosphereComponent>(&base) };
				SkyAtmosphereParams params{};
				params.bottomRadiusKm = component.GetBottomRadiusKm();
				params.topRadiusKm = component.GetTopRadiusKm();
				const Vector3f rayleigh{ component.GetRayleighScattering() };
				const Vector3f mieScattering{ component.GetMieScattering() };
				const Vector3f mieExtinction{ component.GetMieExtinction() };
				const Vector3f absorption{ component.GetAbsorptionExtinction() };
				std::memcpy(params.rayleighScattering, &rayleigh, sizeof(params.rayleighScattering));
				std::memcpy(params.mieScattering, &mieScattering, sizeof(params.mieScattering));
				std::memcpy(params.mieExtinction, &mieExtinction, sizeof(params.mieExtinction));
				std::memcpy(params.absorptionExtinction, &absorption, sizeof(params.absorptionExtinction));
				params.rayleighScaleHeightKm = component.GetRayleighScaleHeightKm();
				params.mieScaleHeightKm = component.GetMieScaleHeightKm();
				params.miePhaseG = component.GetMiePhaseG();

				const LinearColor groundAlbedo{ component.GetGroundAlbedo() };
				params.groundAlbedo[0] = groundAlbedo.GetR();
				params.groundAlbedo[1] = groundAlbedo.GetG();
				params.groundAlbedo[2] = groundAlbedo.GetB();

				// 太陽方向 = 「太陽へ向かう」方向。DirectionalLight と同じ規約(forward(-Z) = 光の進行方向)
				// なので、その逆 = 回転 × (0,0,+1)。
				const Vector3f sunDirection{ state.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
				std::memcpy(params.sunDirection, &sunDirection, sizeof(params.sunDirection));

				const LinearColor sunColor{ component.GetSunColor() };
				// SunIntensity は物理値(lux)。useDirectionalLightAsSun 経路が渡す GpuLight 値(プリ露出済み)と
				// 同じ空間に揃える=ここでもプリ露出を掛ける。
				const float sunIntensity{ component.GetSunIntensity() * kLightPreExposure };
				params.sunIlluminance[0] = sunColor.GetR() * sunIntensity;
				params.sunIlluminance[1] = sunColor.GetG() * sunIntensity;
				params.sunIlluminance[2] = sunColor.GetB() * sunIntensity;

				params.multipleScatteringFactor = component.GetMultipleScatteringFactor();
				params.kilometersPerWorldUnit = component.GetKilometersPerWorldUnit();
				params.rayMarchMinSpp = component.GetRayMarchMinSpp();
				params.rayMarchMaxSpp = component.GetRayMarchMaxSpp();
				params.fastSky = component.GetFastSky();
				params.fastAerialPerspective = component.GetFastAerialPerspective();
				params.renderSunDisk = component.GetRenderSunDisk();
				params.useDirectionalLightAsSun = component.GetUseDirectionalLightAsSun();

				_context.commands.Push<u8"SkyAtmosphere.SetParameters">(&SkyAtmosphereFeature::SetParameters, params);
				Track(component.GetComponentHandle().serial);
				return ComponentSyncResult::Tracked;
			}

		protected:
			void ClearRecord() override
			{
				_context.commands.Push<u8"SkyAtmosphere.ClearParameters">(&SkyAtmosphereFeature::ClearParameters);
			}

		private:
			const RenderBindContext& _context;
		};

		/** SkyLightComponent → SkyLightFeature の手続きスカイの倍率(Docs/Design/SkyLight.md)。無ければ既定(1・下半球あり)。 */
		class SkyLightRenderBinder final : public SingleRecordBinderBase
		{
		public:
			explicit SkyLightRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~SkyLightRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return SkyLightComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& /*state*/, ChangeKind /*kind*/) override
			{
				const SkyLightComponent& component{ *Cast<SkyLightComponent>(&base) };
				const uint64_t handle{ component.GetComponentHandle().serial };
				if (!_warnedMultiple && TrackedCount() != 0 && !IsTracked(handle))
				{
					_warnedMultiple = true;
					ZEN_LOG(LogRenderSceneBinder, Warning, u8"SkyLightComponent が 1 つの世界に複数あります。最後に同期したものが勝ちます");
				}
				const LinearColor color{ component.GetColor() };
				const float intensity{ (std::max)(component.GetIntensity(), 0.0f) };
				// 手続きスカイの環境光の倍率(色 × 強さ)と、下半球を黒にするか。
				_context.commands.Push<u8"SkyLight.SetProceduralScale">(&SkyLightFeature::SetProceduralScale,
					color.GetR() * intensity, color.GetG() * intensity, color.GetB() * intensity, component.GetLowerHemisphereBlack());
				Track(handle);
				return ComponentSyncResult::Tracked;
			}

		protected:
			void ClearRecord() override // 無し = 1 倍・下半球あり
			{
				_context.commands.Push<u8"SkyLight.SetProceduralScale">(&SkyLightFeature::SetProceduralScale, 1.0f, 1.0f, 1.0f, false);
			}

		private:
			const RenderBindContext& _context;
			bool _warnedMultiple{ false };
		};

		/**
		* 場面の風(WindComponent → 場面の風の記録)。風向は Entity の向き(前方 = −Z)を水平面へ落とした単位ベクトル。
		* 姿勢だけの変更でも値が変わるので、変更の種類に依らず毎回書く。
		*/
		class WindRenderBinder final : public SingleRecordBinderBase
		{
		public:
			explicit WindRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~WindRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return WindComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const WindComponent& component{ *Cast<WindComponent>(&base) };
				const uint64_t handle{ component.GetComponentHandle().serial };
				if (!_warnedMultiple && TrackedCount() != 0 && !IsTracked(handle))
				{
					_warnedMultiple = true;
					ZEN_LOG(LogRenderSceneBinder, Warning, u8"WindComponent が 1 つの世界に複数あります。最後に同期したものが勝ちます");
				}
				RenderScene::WindSettings settings{};
				// 進行方向 = 回転 × forward(−Z)。水平成分が無い(真上 / 真下)なら既定の +X。
				const Vector3f forward{ state.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
				// 水平成分がごく小さいときは、丸め誤差の向きを拾わないよう既定へ(しきい値 = 単位ベクトルの 1/1000)。
				const float horizontalSq{ forward.GetX() * forward.GetX() + forward.GetZ() * forward.GetZ() };
				const Vector3f horizontal{ horizontalSq > 1.0e-6f
					? Vector3f{ forward.GetX(), 0.0f, forward.GetZ() }.NormalizedUnsafe() : Vector3f{ 1.0f, 0.0f, 0.0f } };
				settings.direction[0] = horizontal.GetX();
				settings.direction[1] = 0.0f;
				settings.direction[2] = horizontal.GetZ();
				settings.strength = (std::max)(component.GetStrength(), 0.0f);
				settings.speed = (std::max)(component.GetSpeed(), 0.0f);
				settings.gust = std::clamp(component.GetGust(), 0.0f, 1.0f);
				_context.commands.Push<u8"Scene.SetWindSettings">(&RenderScene::SetWindSettings, settings);
				Track(handle);
				return ComponentSyncResult::Tracked;
			}

		protected:
			void ClearRecord() override // 無し = 既定の風
			{
				_context.commands.Push<u8"Scene.SetWindSettings">(&RenderScene::SetWindSettings, RenderScene::WindSettings{});
			}

		private:
			const RenderBindContext& _context;
			bool _warnedMultiple{ false };
		};

		class VolumetricCloudsRenderBinder final : public SingleRecordBinderBase
		{
		public:
			explicit VolumetricCloudsRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~VolumetricCloudsRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return VolumetricCloudComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState&, ChangeKind /*kind*/) override
			{
				const VolumetricCloudComponent& component{ *Cast<VolumetricCloudComponent>(&base) };
				// component → 純データ(Renderer は Engine の型を知らない)。整数プロパティは描画側で範囲へクランプされる。
				VolumetricCloudsParams params{};
				CloudWeatherState& w{ params.weather };
				w.coverageBias = component.GetCoverageBias();
				w.coverageScale = component.GetCoverageScale();
				w.typeBias = component.GetTypeBias();
				w.bottomTypeBias = component.GetBottomTypeBias();
				w.minHeight01 = component.GetMinHeight01();
				w.maxHeight01 = component.GetMaxHeight01();
				w.heightVariation = component.GetHeightVariation();
				w.cirrusCoverage = component.GetCirrusCoverage();
				w.cirrusType = component.GetCirrusType();
				w.evolutionSpeed = component.GetEvolutionSpeed();
				w.windSpeedMps = component.GetWindSpeedMps();
				w.windDirectionDeg = component.GetWindDirectionDeg();
				w.precipitation = component.GetPrecipitation();
				params.weatherBlendSeconds = component.GetWeatherBlendSeconds();

				VolumetricCloudsSettings& s{ params.settings };
				s.layerMinKm = component.GetLayerMinKm();
				s.layerMaxKm = component.GetLayerMaxKm();
				s.cirrusAltitudeKm = component.GetCirrusAltitudeKm();
				s.ndfExtentKm = component.GetNdfExtentKm();
				s.cirrusScaleKm = component.GetCirrusScaleKm();
				s.noiseScale = component.GetNoiseScale();
				s.hhfDistanceKm = component.GetHhfDistanceKm();
				s.mipDistanceScale = component.GetMipDistanceScale();
				s.billowyScale = component.GetBillowyScale();
				s.extinction = component.GetExtinction();
				s.phaseForwardG = component.GetPhaseForwardG();
				s.phaseBackwardG = component.GetPhaseBackwardG();
				s.phaseLobeMix = component.GetPhaseLobeMix();
				s.msDepthPower = component.GetMsDepthPower();
				s.msHeightPower = component.GetMsHeightPower();
				s.lightEnergyScale = component.GetLightEnergyScale();
				s.ambientStrength = component.GetAmbientStrength();
				s.groundAlbedo = component.GetGroundAlbedo();
				s.rainAbsorption = component.GetRainAbsorption();
				s.ambientOcclusionScale = component.GetAmbientOcclusionScale();
				s.msOctaves = static_cast<uint32_t>((std::max)(component.GetMsOctaves(), 1));
				s.msAttenuation = component.GetMsAttenuation();
				s.msContribution = component.GetMsContribution();
				s.msEccentricity = component.GetMsEccentricity();
				s.stepCountZenith = static_cast<uint32_t>((std::max)(component.GetStepCountZenith(), 1));
				s.stepCountHorizon = static_cast<uint32_t>((std::max)(component.GetStepCountHorizon(), 1));
				s.lightSampleCount = static_cast<uint32_t>((std::max)(component.GetLightSampleCount(), 1));
				s.lightMarchKm = component.GetLightMarchKm();
				s.maxMarchKm = component.GetMaxMarchKm();
				s.stepLodScale = component.GetStepLodScale();
				s.temporalBlend = component.GetTemporalBlend();
				s.farFilterStartKm = component.GetFarFilterStartKm();
				s.farFilterRangeKm = component.GetFarFilterRangeKm();
				s.farFilterStrength = component.GetFarFilterStrength();
				s.shadowEnabled = component.GetShadowEnabled();
				s.shadowExtentKm = component.GetShadowExtentKm();
				s.shadowResolution = static_cast<uint32_t>((std::max)(component.GetShadowResolution(), 64));

				_context.commands.Push<u8"VolumetricClouds.SetParameters">(&VolumetricCloudsFeature::SetParameters, params);
				Track(component.GetComponentHandle().serial);
				return ComponentSyncResult::Tracked;
			}

		protected:
			void ClearRecord() override
			{
				_context.commands.Push<u8"VolumetricClouds.ClearParameters">(&VolumetricCloudsFeature::ClearParameters);
			}

		private:
			const RenderBindContext& _context;
		};

		class VolumetricFogRenderBinder final : public SingleRecordBinderBase
		{
		public:
			explicit VolumetricFogRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~VolumetricFogRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return VolumetricFogComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState&, ChangeKind /*kind*/) override
			{
				const VolumetricFogComponent& component{ *Cast<VolumetricFogComponent>(&base) };
				VolumetricFogParams params{};
				params.density = component.Density();
				params.albedo[0] = component.AlbedoR();
				params.albedo[1] = component.AlbedoG();
				params.albedo[2] = component.AlbedoB();
				params.anisotropy = component.Anisotropy();
				params.baseHeight = component.BaseHeight();
				params.heightFalloff = component.HeightFalloff();
				params.maxDistance = component.MaxDistance();
				params.sunScale = component.SunScale();
				params.ambientScale = component.AmbientScale();
				params.noiseScale = component.NoiseScale();
				params.noiseStrength = component.NoiseStrength();
				params.windX = component.WindX();
				params.windZ = component.WindZ();
				params.temporalBlend = component.TemporalBlend();
				_context.commands.Push<u8"VolumetricFog.SetParameters">(&VolumetricFogFeature::SetParameters, params);
				Track(component.GetComponentHandle().serial);
				return ComponentSyncResult::Tracked;
			}

		protected:
			void ClearRecord() override
			{
				_context.commands.Push<u8"VolumetricFog.ClearParameters">(&VolumetricFogFeature::ClearParameters);
			}

		private:
			const RenderBindContext& _context;
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateSkyAtmosphereRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<SkyAtmosphereRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateSkyLightRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<SkyLightRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateWindRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<WindRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateVolumetricCloudsRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<VolumetricCloudsRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateVolumetricFogRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<VolumetricFogRenderBinder>(context);
	}
}
