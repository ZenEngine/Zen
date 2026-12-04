#include "CloudNdfGeneration.h"
#include "CloudLightDirection.h"
#include "VolumetricCloudsPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PsoCache.h>
#include <algorithm>
#include <cmath>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
// パス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <ZnShaders/VolumetricClouds/NoiseGen.CsCloudBaseNoise.g.h>
#include <ZnShaders/VolumetricClouds/CloudRayMarching.PsCloudRayMarching.g.h>
#include <ZnShaders/VolumetricClouds/CloudTemporalResolve.CsCloudTemporalResolve.g.h>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// 品質/デバッグ用 CVar(UE の r.VolumetricCloud.* と同じ性格)。見た目のパラメータは VolumetricCloudComponent
	// (→ VolumetricCloudsFeature → ApplySceneParams)だけが真実で、CVar では上書きしない。
	namespace
	{
		constexpr uint32_t kCloudDebugShapeOnly{ 5 }; // Common.slang の kCloudDebugShapeOnly と一致させる
		CVarInt GCloudResolutionDivisor{ u8"r.VolumetricClouds.ResolutionDivisor", 4, u8"マーチ解像度の除数 1/2/4(4 = 4x4 の 1/16 更新 = 2022)" };
		CVarInt GCloudShadow{ u8"r.VolumetricClouds.Shadow", 1, u8"雲影マップ 0=強制無効 1=コンポーネント設定に従う" };
		CVarInt GCloudSunGrid{ u8"r.VolumetricClouds.SunGrid", 1, u8"太陽/天頂密度グリッド(2023 p123) 0=無効(層出口まで明示積分) 1=有効" };
		CVarFloat GCloudSunGridExtentKm{ u8"r.VolumetricClouds.SunGridKm", 24.0f, u8"密度グリッドの XY 1 辺 km" };
		CVarInt GCloudSunGridSlices{ u8"r.VolumetricClouds.SunGridSlices", 2, u8"1 フレームに更新するスライス数(32 スライス。2 = 16 フレーム償却)" };
		CVarFloat GCloudCoarseStep{ u8"r.VolumetricClouds.CoarseStep", 1.0f, u8"粗/細ステップの粗倍率(1=無効)。2022 型は dp 判定が安価で実測では逆効果" };
		CVarInt GCloudStepModel{ u8"r.VolumetricClouds.StepModel", 0, u8"雲の中の歩幅 0=2022 年の式 + ステップ数の予算 1=2023 年の式(max(1 m, sqrt(距離) × 0.08)。ステップ数が数倍〜十数倍。確認用)" };
		CVarInt GCloudNoiseSet{ u8"r.VolumetricClouds.NoiseSet", 0, u8"3D ノイズ 0=2022(Perlin-Worley+Worley) 1=2023(Alligator)。変更で再ベイク" };
		CVarFloat GCloudNdfWarpTiles{ u8"r.VolumetricClouds.NdfWarpTiles", 0.25f, u8"NDF の繰り返しを崩す読み位置のずらし量(タイルの割合。0.25 = 4km)。0 = ずらさない(Influence NDF を狙った位置に置いて確かめるとき)" };
		CVarInt GCloudShapeOnly{ u8"r.VolumetricClouds.ShapeOnly", 0, u8"1 = 3D ノイズを掛ける前の形(dimensional profile)を通常の照明で描く。照明用の密度にも同じく効く(2022 p35 と見比べる用)" };
		// 既定は Forbidden West(Nubis Evolved 2022)の式。1 は前作(Horizon Zero Dawn。2015 / 2017 の資料)の式で、資料の絵と見比べる用。
		CVarInt GCloudDensityModel{ u8"r.VolumetricClouds.DensityModel", 0, u8"雲の密度の式 0=Forbidden West(2022 の Vertical Profile) 1=前作 Horizon Zero Dawn(2017: remap を 2 段・雲の地図は RGB・雲層の高さは一定)" };
		CVarInt GCloudMapCoverage{ u8"r.VolumetricClouds.CloudMapCoverage", 0, u8"DensityModel 1 のときだけ: 被覆に使う地図のチャンネル 0=Perlin(つながった雲。2017 p57) 1=Perlin-Worley(離れた島。2017 p58)" };
		CVarInt GCloudPreviousLightModel{ u8"r.VolumetricClouds.PreviousLightModel", 1, u8"DensityModel 1 のときだけ: 太陽光の式 0=GPU Pro 7(Beer × powdered sugar × HG 0.2) 1=2017 年の講演(減衰 2 本の max × in-scatter probability × HG 0.6)" };
		CVarFloat GCloudNdfEvolutionStep{ u8"r.VolumetricClouds.NdfEvolutionStep", 0.1f, u8"NDF 生成器を再生成する進化時間の刻み(秒)。入力(天候/Influence/進化時間)が変わらない限り再生成しない" };
	}

	VolumetricCloudsPass::VolumetricCloudsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* module, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(module, entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_bakeBasePipeline = makeComputePipeline("ZnShaders.VolumetricClouds.NoiseGen", "CsCloudBaseNoise", u8"CloudBaseNoisePipeline");
		_bakeVpLutPipeline = makeComputePipeline("ZnShaders.VolumetricClouds.NoiseGen", "CsCloudVpLut", u8"CloudVpLutPipeline");
		_bakeCirrusPipeline = makeComputePipeline("ZnShaders.VolumetricClouds.NoiseGen", "CsCloudCirrusTex", u8"CloudCirrusTexPipeline");
		_ndfGeneratePipeline = makeComputePipeline("ZnShaders.VolumetricClouds.NoiseGen", "CsCloudNdfGenerate", u8"CloudNdfGeneratePipeline");
		_ndfDownsamplePipeline = makeComputePipeline("ZnShaders.VolumetricClouds.NoiseGen", "CsCloudNdfDownsample", u8"CloudNdfDownsamplePipeline");
		_shadowMapPipeline = makeComputePipeline("ZnShaders.VolumetricClouds.CloudRayMarching", "CsCloudShadowMap", u8"CloudShadowMapPipeline");
		_sunGridPipeline = makeComputePipeline("ZnShaders.VolumetricClouds.CloudRayMarching", "CsCloudSunDensityGrid", u8"CloudSunDensityGridPipeline");
		_temporalResolvePipeline = makeComputePipeline("ZnShaders.VolumetricClouds.CloudTemporalResolve", "CsCloudTemporalResolve", u8"CloudTemporalResolvePipeline");

		rhi::GraphicsPipelineDesc rayDesc{};
		rayDesc.vertexShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.CloudRayMarching", "VsCloudRayMarching");
		rayDesc.pixelShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.CloudRayMarching", "PsCloudRayMarching");
		rayDesc.topology = rhi::PrimitiveTopology::TriangleList;
		rayDesc.raster.cullMode = rhi::CullMode::None;
		rayDesc.depthStencil.depthTestEnable = false;
		rayDesc.depthStencil.depthWriteEnable = false;
		rayDesc.numColorTargets = 2;
		rayDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		rayDesc.colorFormats[1] = rhi::TextureFormat::R16_Float;
		rayDesc.depthFormat = rhi::TextureFormat::Undefined;
		rayDesc.debugName = u8"CloudRayMarchingPipeline";
		_rayMarchingPipeline = psoCache.GetOrCreate(rayDesc);

		rhi::GraphicsPipelineDesc compositeDesc{};
		compositeDesc.vertexShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.CloudTemporalResolve", "VsCloudComposite");
		compositeDesc.pixelShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.CloudTemporalResolve", "PsCloudComposite");
		compositeDesc.topology = rhi::PrimitiveTopology::TriangleList;
		compositeDesc.raster.cullMode = rhi::CullMode::None;
		compositeDesc.depthStencil.depthTestEnable = false;
		compositeDesc.depthStencil.depthWriteEnable = false;
		compositeDesc.numColorTargets = 1;
		compositeDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		compositeDesc.depthFormat = rhi::TextureFormat::Undefined;
		compositeDesc.blend[0].blendEnable = true;
		compositeDesc.blend[0].srcColor = rhi::BlendFactor::One;
		compositeDesc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		compositeDesc.blend[0].colorOp = rhi::BlendOp::Add;
		compositeDesc.blend[0].srcAlpha = rhi::BlendFactor::One;
		compositeDesc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		compositeDesc.blend[0].alphaOp = rhi::BlendOp::Add;
		compositeDesc.debugName = u8"CloudCompositePipeline";
		_compositePipeline = psoCache.GetOrCreate(compositeDesc);

		const auto make2D = [&](uint32_t res, const char8_t* name, uint32_t mips = 1)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = res;
			desc.height = res;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.numMipLevels = static_cast<uint8_t>(mips);
			desc.debugName = name;
			return device.CreateTexture(desc);
		};
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kBaseNoiseResolution;
			desc.height = kBaseNoiseResolution;
			desc.depthOrArraySize = static_cast<uint16_t>(kBaseNoiseResolution);
			desc.dimension = rhi::TextureDimension::Texture3D;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.numMipLevels = static_cast<uint8_t>(kBaseNoiseMipCount);
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = u8"CloudBaseNoise";
			_baseNoise = device.CreateTexture(desc);
			desc.width = kDetailNoiseResolution;
			desc.height = kDetailNoiseResolution;
			desc.depthOrArraySize = static_cast<uint16_t>(kDetailNoiseResolution);
			desc.numMipLevels = static_cast<uint8_t>(kDetailNoiseMipCount);
			desc.debugName = u8"CloudDetailNoise";
			_detailNoise = device.CreateTexture(desc);
		}
		_vpLut = make2D(kVpLutResolution, u8"CloudVpLut");
		_cirrusTex = make2D(kCirrusResolution, u8"CloudCirrusTex");
		_ndfA[0] = make2D(kNdfResolution, u8"CloudNdfA0", kNdfMipCount);
		_ndfB[0] = make2D(kNdfResolution, u8"CloudNdfB0", kNdfMipCount);
		_ndfA[1] = make2D(kNdfResolution, u8"CloudNdfA1", kNdfMipCount);
		_ndfB[1] = make2D(kNdfResolution, u8"CloudNdfB1", kNdfMipCount);
		for (uint32_t i{ 0 }; i < 2; ++i)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kSunGridResolutionXY;
			desc.height = kSunGridResolutionXY;
			desc.depthOrArraySize = static_cast<uint16_t>(kSunGridResolutionZ);
			desc.dimension = rhi::TextureDimension::Texture3D;
			desc.format = rhi::TextureFormat::R16G16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = i == 0 ? u8"CloudSunGrid0" : u8"CloudSunGrid1";
			_sunGrid[i] = device.CreateTexture(desc);
			_sunGridSrv[i] = device.GetSrvIndex(_sunGrid[i]);
		}
		_baseNoiseSrv = device.GetSrvIndex(_baseNoise);
		_detailNoiseSrv = device.GetSrvIndex(_detailNoise);
		_vpLutSrv = device.GetSrvIndex(_vpLut);
		_cirrusSrv = device.GetSrvIndex(_cirrusTex);
		for (uint32_t i{ 0 }; i < 2; ++i)
		{
			_ndfASrv[i] = device.GetSrvIndex(_ndfA[i]);
			_ndfBSrv[i] = device.GetSrvIndex(_ndfB[i]);
		}

		_weatherTarget = _weather;
	}

	VolumetricCloudsPass::~VolumetricCloudsPass()
	{
		for (rhi::TextureHandle* handle : { &_sunGrid[1], &_sunGrid[0], &_ndfB[1], &_ndfA[1], &_ndfB[0], &_ndfA[0], &_cirrusTex, &_vpLut, &_detailNoise, &_baseNoise })
		{
			if (handle->IsValid()) { _device.DestroyTexture(*handle); }
		}
	}

	void VolumetricCloudsPass::SetWeatherState(const CloudWeatherState& target, float blendSeconds) noexcept
	{
		_weatherTarget = target;
		_weather.patternRepeat = target.patternRepeat; // 整数なので補間しない
		_weatherBlendRemaining = (std::max)(blendSeconds, 0.0f);
		if (_weatherBlendRemaining <= 0.0f)
		{
			_weather = target;
		}
	}

	void VolumetricCloudsPass::ApplySceneParams(const VolumetricCloudsParams& params, uint32_t revision) noexcept
	{
		if (revision == _appliedSceneRevision)
		{
			return;
		}
		const bool first{ _appliedSceneRevision == 0 };
		_appliedSceneRevision = revision;
		_settings = params.settings;
		SetWeatherState(params.weather, first ? 0.0f : params.weatherBlendSeconds);
		if (!first)
		{
			// 層高度/消散/位相/ノイズ等の即時変更: 古い条件で積んだ密度グリッドと雲履歴は無関係な値になるので捨てる。
			_sunGridRestartPending = true;
			_historyInvalidatePending = true;
		}
	}

	void VolumetricCloudsPass::AdvanceWeather(float dtSeconds) noexcept
	{
		if (_weatherBlendRemaining <= 0.0f || dtSeconds <= 0.0f)
		{
			return;
		}
		const float t{ std::clamp(dtSeconds / _weatherBlendRemaining, 0.0f, 1.0f) };
		const auto mix = [t](float& a, float b) { a += (b - a) * t; };
		mix(_weather.coverageBias, _weatherTarget.coverageBias);
		mix(_weather.coverageScale, _weatherTarget.coverageScale);
		mix(_weather.typeBias, _weatherTarget.typeBias);
		mix(_weather.bottomTypeBias, _weatherTarget.bottomTypeBias);
		mix(_weather.minHeight01, _weatherTarget.minHeight01);
		mix(_weather.maxHeight01, _weatherTarget.maxHeight01);
		mix(_weather.heightVariation, _weatherTarget.heightVariation);
		mix(_weather.cirrusCoverage, _weatherTarget.cirrusCoverage);
		mix(_weather.cirrusType, _weatherTarget.cirrusType);
		mix(_weather.evolutionSpeed, _weatherTarget.evolutionSpeed);
		mix(_weather.windSpeedMps, _weatherTarget.windSpeedMps);
		{
			// 角度は最短弧で補間(350°→10° を 340° 回さない)。
			const float delta{ std::fmod(_weatherTarget.windDirectionDeg - _weather.windDirectionDeg + 540.0f, 360.0f) - 180.0f };
			_weather.windDirectionDeg = std::fmod(_weather.windDirectionDeg + delta * t + 360.0f, 360.0f);
		}
		mix(_weather.precipitation, _weatherTarget.precipitation);
		_weatherBlendRemaining = (std::max)(_weatherBlendRemaining - dtSeconds, 0.0f);
		if (_weatherBlendRemaining <= 0.0f)
		{
			_weather = _weatherTarget;
		}
	}

	struct VolumetricCloudsPass::FrameConstants
	{
		VolumetricCloudsSettings settings{};
		CloudWeatherState weather{};
		shadergen::VolumetricCloudsConstants clouds{};
		float km{ 0.001f };
		Vector3f windDeltaWorld{};
		Vector3f sunDirectionWs{};
		Vector3f cameraPosWs{};
		Vector3f cameraForwardWs{}; // カメラカット検出用(向き)
		RGTextureHandle ndfA{};
		RGTextureHandle ndfB{};
	};

	void VolumetricCloudsPass::BuildFrameConstants(const SkyAtmosphereParams& skyParams,
		const DirectionalLightFeature* directionalLights, RenderView& view, FrameConstants& out)
	{
		// 周期の剰余は double の時刻から取る(float にしてから剰余を取っても、失った精度は戻らない。
		// Docs/Design/GameTime.md §4.3)。時刻はビューが映すシーンの時計(PlayPause.md §7.2)。
		const double wrapSeconds{ 3600.0 * 24.0 };
		const float timeSeconds{ static_cast<float>(std::fmod((std::max)(view.GetTimeSecondsPrecise(), 0.0), wrapSeconds)) };
		if (view.GetFrameIndex() != _prevFrameIndex)
		{
			// 履歴の世代が変わった(シーン差し替え・リサイズ・カメラカット)フレームは、前の時刻との差を取らない
			// (別のシーンの時計との差になり得る)。
			const bool sameHistory{ view.GetTemporalEpoch() == _prevTemporalEpoch };
			_frameDtSeconds = (_prevTimeSeconds >= 0.0f && sameHistory)
				? std::clamp(timeSeconds - _prevTimeSeconds, 0.0f, 0.1f) : 0.0f;
			_prevTimeSeconds = timeSeconds;
			_prevTemporalEpoch = view.GetTemporalEpoch();
			_prevFrameIndex = view.GetFrameIndex();
			// 履歴無効化 pending は「最初に捨てたフレーム」を記録し、そのフレームが過ぎてから下ろす(全ビューが 1 回ずつ捨てる)。
			// 旧実装はここで無条件に下ろしていたため、ApplySceneParams → 最初の BuildFrameConstants で消え、resolve に届かなかった。
			if (_historyInvalidatePending && _historyInvalidateArmedFrame != ~0ull && view.GetFrameIndex() > _historyInvalidateArmedFrame)
			{
				_historyInvalidatePending = false;
				_historyInvalidateArmedFrame = ~0ull;
			}
			AdvanceWeather(_frameDtSeconds);
			_evolutionTime += _frameDtSeconds * (std::max)(_weather.evolutionSpeed, 0.0f);
			// 風の累積(壁時計 × 速度だと 24h wrap や dt クランプで履歴とずれる)。同じ delta を再投影補償にも使う。
			const float windRadNow{ Math::DegreesToRadians(_weather.windDirectionDeg) };
			const float windKmNow{ (std::max)(_weather.windSpeedMps, 0.0f) * 0.001f };
			_windDeltaKm[0] = std::cos(windRadNow) * windKmNow * _frameDtSeconds;
			_windDeltaKm[1] = std::sin(windRadNow) * windKmNow * _frameDtSeconds;
			_windOffsetKm[0] += _windDeltaKm[0];
			_windOffsetKm[1] += _windDeltaKm[1];
			_windRiseKm += windKmNow * (std::max)(_settings.windRiseRatio, 0.0f) * _frameDtSeconds;
			// fp32 の桁を保つため大きな周期で wrap(不連続は再投影補償が吸収しない 1 フレームのみ。10000km ≈ 18 日)。
			// wrap 周期は NDF/ノイズ/cirrus の全タイル周期の公倍数にする(そこで巻き戻せば見た目は連続)。
			// NDF の読み位置のずらしの向きの場(Common.slang の kCloudNdfWarpPeriodTiles = 8 タイル周期)も同じ移動量で動くので、
			// NDF の側は 8 タイルの倍数だけを候補にする(揃えないと、折り返した瞬間に雲の並びが飛ぶ)。
			constexpr int32_t kNdfWarpPeriodTiles{ 8 };
			float wrapKm{ 10000.0f };
			for (int32_t n{ kNdfWarpPeriodTiles }; n <= 512; n += kNdfWarpPeriodTiles)
			{
				const float period{ static_cast<float>(n) * _settings.ndfExtentKm };
				const float noiseCycles{ period * _settings.noiseScale };
				const float cirrusCycles{ period / (std::max)(_settings.cirrusScaleKm, 0.001f) };
				if (std::abs(noiseCycles - std::round(noiseCycles)) < 1.0e-3f && std::abs(cirrusCycles - std::round(cirrusCycles)) < 1.0e-3f)
				{
					wrapKm = period;
					break;
				}
			}
			for (float& v : _windOffsetKm)
			{
				if (std::abs(v) > wrapKm * 4.0f) { v = std::fmod(v, wrapKm); }
			}
			if (_windRiseKm > wrapKm * 4.0f) { _windRiseKm = std::fmod(_windRiseKm, wrapKm); }
		}

		VolumetricCloudsSettings& s{ out.settings };
		s = _settings;
		CloudWeatherState& w{ out.weather };
		w = _weather;
		if (GCloudShadow.Get() == 0) { s.shadowEnabled = false; }

		// ---- 値域クランプ ----
		w.coverageBias = std::clamp(w.coverageBias, -1.0f, 1.0f);
		w.coverageScale = (std::max)(w.coverageScale, 0.0f);
		w.typeBias = std::clamp(w.typeBias, -1.0f, 1.0f);
		w.bottomTypeBias = std::clamp(w.bottomTypeBias, -1.0f, 1.0f);
		w.minHeight01 = std::clamp(w.minHeight01, 0.0f, 0.95f);
		w.maxHeight01 = std::clamp(w.maxHeight01, w.minHeight01 + 0.05f, 1.0f);
		w.heightVariation = std::clamp(w.heightVariation, 0.0f, 2.0f);
		w.cirrusCoverage = std::clamp(w.cirrusCoverage, 0.0f, 2.0f);
		w.cirrusType = std::clamp(w.cirrusType, 0.0f, 1.0f);
		w.patternRepeat = std::clamp<uint32_t>(w.patternRepeat, 1, 16);
		w.windSpeedMps = (std::max)(w.windSpeedMps, 0.0f);
		w.precipitation = std::clamp(w.precipitation, 0.0f, 1.0f);
		s.layerMinKm = (std::max)(s.layerMinKm, 0.05f);
		s.layerMaxKm = (std::max)(s.layerMaxKm, s.layerMinKm + 0.1f);
		s.cirrusAltitudeKm = (std::max)(s.cirrusAltitudeKm, s.layerMaxKm);
		s.ndfExtentKm = (std::max)(s.ndfExtentKm, 0.1f);
		s.cirrusScaleKm = (std::max)(s.cirrusScaleKm, 0.1f);
		s.noiseScale = (std::max)(s.noiseScale, 0.0001f);
		s.hhfDistanceKm = (std::max)(s.hhfDistanceKm, 0.0f);
		s.mipDistanceScale = (std::max)(s.mipDistanceScale, 0.0f);
		s.billowyScale = (std::max)(s.billowyScale, 0.0f);
		s.extinction = (std::max)(s.extinction, 0.0001f);
		s.phaseForwardG = std::clamp(s.phaseForwardG, -0.95f, 0.95f);
		s.phaseBackwardG = std::clamp(s.phaseBackwardG, -0.95f, 0.95f);
		s.phaseLobeMix = std::clamp(s.phaseLobeMix, 0.0f, 1.0f);
		s.msDepthPower = (std::max)(s.msDepthPower, 0.0f);
		s.msHeightPower = (std::max)(s.msHeightPower, 0.0f);
		s.lightEnergyScale = (std::max)(s.lightEnergyScale, 0.0f);
		s.ambientStrength = (std::max)(s.ambientStrength, 0.0f);
		s.groundAlbedo = std::clamp(s.groundAlbedo, 0.0f, 1.0f);
		s.rainAbsorption = (std::max)(s.rainAbsorption, 0.0f);
		s.lightSampleCount = std::clamp<uint32_t>(s.lightSampleCount, 1u, 16u);
		s.lightMarchKm = (std::max)(s.lightMarchKm, 0.01f);
		s.stepCountZenith = std::clamp<uint32_t>(s.stepCountZenith, 8u, 512u);
		s.stepCountHorizon = std::clamp<uint32_t>(s.stepCountHorizon, 8u, 512u);
		s.maxMarchKm = (std::max)(s.maxMarchKm, 0.001f);
		s.temporalBlend = std::clamp(s.temporalBlend, 0.0f, 0.98f);
		s.msOctaves = std::clamp(s.msOctaves, 1u, 8u);
		s.msAttenuation = std::clamp(s.msAttenuation, 0.0f, 1.0f);
		s.msContribution = std::clamp(s.msContribution, 0.0f, 1.0f);
		s.msEccentricity = std::clamp(s.msEccentricity, 0.0f, 1.0f);
		s.stepLodScale = (std::max)(s.stepLodScale, 0.0f);
		s.farFilterStartKm = (std::max)(s.farFilterStartKm, 0.0f);
		s.farFilterRangeKm = (std::max)(s.farFilterRangeKm, 0.001f);
		s.farFilterStrength = std::clamp(s.farFilterStrength, 0.0f, 1.0f);

		// ---- GPU 定数 ----
		shadergen::VolumetricCloudsConstants& clouds{ out.clouds };
		clouds = shadergen::VolumetricCloudsConstants{};

		const float km{ skyParams.kilometersPerWorldUnit };
		out.km = km;
		const Matrix44f skyFromWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ km, km, km },
			Quaternion::FromRotationX(0.5f * Math::Pi),
			Vector3f{ 0.0f, 0.0f, skyParams.bottomRadiusKm }) };
		// unjittered を使う。4x4 の時間再構成は各サブ画素を「別フレーム」で確定するので、TAA ジッタ入りだと
		// 位相ごとに別のサブ画素ずれが固定され、地平線帯(縦方向の勾配が急)で 2x2 市松として残る
		// (計測: 位相平均 136〜147、r.AA 0 で消失)。再構成側の再投影も unjittered 規約(prevViewProj)。
		const Matrix44f skyInvViewProj{ skyFromWorld * view.GetUnjitteredViewProj().InverseFast() };
		static_assert(sizeof(Matrix44f) == 4 * sizeof(Vector4f));
		std::memcpy(&clouds.skyInvViewProjCol0, &skyInvViewProj, sizeof(Matrix44f));

		const Vector3f cameraPosWs{ view.GetCameraPosition() };
		clouds.cameraPosKm = Vector3f{
			cameraPosWs.GetX() * km,
			-cameraPosWs.GetZ() * km,
			cameraPosWs.GetY() * km + skyParams.bottomRadiusKm };
		clouds.bottomRadiusKm = skyParams.bottomRadiusKm;

		float sunWorld[3]{ skyParams.sunDirection[0], skyParams.sunDirection[1], skyParams.sunDirection[2] };
		float sunIlluminance[3]{ skyParams.sunIlluminance[0], skyParams.sunIlluminance[1], skyParams.sunIlluminance[2] };
		if (skyParams.useDirectionalLightAsSun && directionalLights != nullptr)
		{
			GpuDirectionalLight light{};
			if (directionalLights->TryGetFirstLight(light))
			{
				sunWorld[0] = -light.direction[0];
				sunWorld[1] = -light.direction[1];
				sunWorld[2] = -light.direction[2];
				sunIlluminance[0] = light.color[0] * light.intensity;
				sunIlluminance[1] = light.color[1] * light.intensity;
				sunIlluminance[2] = light.color[2] * light.intensity;
			}
		}
		out.sunDirectionWs = NormalizeCloudSunDirection(Vector3f{ sunWorld[0], sunWorld[1], sunWorld[2] });
		clouds.sunDirection = Vector3f{ out.sunDirectionWs.GetX(), -out.sunDirectionWs.GetZ(), out.sunDirectionWs.GetY() };
		out.cameraPosWs = cameraPosWs;
		out.cameraForwardWs = CameraBackFromWorldToView(view.GetWorldToView()).NormalizedUnsafe(); // view の Z 軸(符号は問わない: 前後比較のみ)
		clouds.sunIlluminance = Vector3f{ sunIlluminance[0], sunIlluminance[1], sunIlluminance[2] };

		clouds.layerMinKm = s.layerMinKm;
		clouds.layerMaxKm = s.layerMaxKm;
		clouds.screenResolution = Vector2f{ static_cast<float>(view.GetWidth()), static_cast<float>(view.GetHeight()) };
		clouds.cirrusAltitudeKm = s.cirrusAltitudeKm;
		clouds.ndfExtentKm = s.ndfExtentKm;
		clouds.ndfTexelKm = s.ndfExtentKm / static_cast<float>(kNdfResolution);

		clouds.windOffsetKm = Vector3f{ _windOffsetKm[0], _windOffsetKm[1], _windRiseKm };
		{
			const float windRad{ Math::DegreesToRadians(w.windDirectionDeg) };
			const float skewKm{ (std::max)(s.windSkewKm, 0.0f) };
			clouds.windSkewKm = Vector3f{ std::cos(windRad) * skewKm, std::sin(windRad) * skewKm, 0.0f };
		}
		// 再投影の風補償(スカイ空間 (x,y,z) → world (x, z, -y))。累積に使ったのと同じ delta。
		out.windDeltaWorld = Vector3f{ _windDeltaKm[0] / km, 0.0f, -_windDeltaKm[1] / km };
		clouds.noiseScale = s.noiseScale;
		clouds.hhfDistanceKm = s.hhfDistanceKm;
		clouds.mipDistanceScale = s.mipDistanceScale;
		clouds.extinction = s.extinction;
		clouds.billowyScale = s.billowyScale;
		clouds.phaseForwardG = s.phaseForwardG;
		clouds.phaseBackwardG = s.phaseBackwardG;
		clouds.phaseLobeMix = s.phaseLobeMix;
		clouds.msDepthPower = s.msDepthPower;
		clouds.msHeightPower = s.msHeightPower;
		clouds.ambientStrength = s.ambientStrength;
		clouds.groundAlbedo = s.groundAlbedo;
		clouds.lightEnergyScale = s.lightEnergyScale;
		clouds.baseNoiseIndex = _baseNoiseOverrideSrv != 0xFFFFFFFFu ? _baseNoiseOverrideSrv : _baseNoiseSrv;
		clouds.ndfAIndex = _ndfASrv[_ndfRead];
		clouds.ndfBIndex = _ndfBSrv[_ndfRead];
		clouds.vpLutIndex = _vpLutSrv;
		clouds.cirrusTexIndex = _cirrusSrv;
		clouds.depthTextureIndex = rhi::InvalidBindlessIndex;
		clouds.skyIrradianceShIndex = rhi::InvalidBindlessIndex;
		clouds.transmittanceLutIndex = rhi::InvalidBindlessIndex;
		clouds.aerialPerspectiveLutIndex = rhi::InvalidBindlessIndex;
		clouds.debugMode = GCloudShapeOnly.Get() != 0 ? kCloudDebugShapeOnly : 0u; // 視線・太陽グリッド・雲影の全部に効かせる
		clouds.resolutionDivisor = 1;
		clouds.subPixelIndex = 0;
		clouds.topRadiusKm = skyParams.topRadiusKm;
		clouds.noiseTexelKm = 1.0f / (s.noiseScale * static_cast<float>(kBaseNoiseResolution));
		clouds.timeSeconds = timeSeconds;
		clouds.maxMarchKm = s.maxMarchKm;
		clouds.stepCountZenith = s.stepCountZenith;
		clouds.stepCountHorizon = s.stepCountHorizon;
		clouds.lightSampleCount = s.lightSampleCount;
		clouds.lightMarchKm = s.lightMarchKm;
		clouds.cirrusScaleKm = s.cirrusScaleKm;
		clouds.precipitation = w.precipitation;
		clouds.rainAbsorption = s.rainAbsorption;
		clouds.ambientOcclusionScale = (std::max)(s.ambientOcclusionScale, 0.0f);
		clouds.coarseStepScale = (std::max)(GCloudCoarseStep.Get(), 1.0f);
		clouds.msOctaves = s.msOctaves;
		clouds.msAttenuation = s.msAttenuation;
		clouds.msContribution = s.msContribution;
		clouds.msEccentricity = s.msEccentricity;
		clouds.stepLodScale = s.stepLodScale;
		clouds.ndfWarpTiles = (std::max)(GCloudNdfWarpTiles.Get(), 0.0f);
		clouds.densityModel = GCloudDensityModel.Get() != 0 ? 1u : 0u;
		clouds.detailNoiseIndex = _detailNoiseSrv;
		clouds.cloudMapCoverage = GCloudMapCoverage.Get() != 0 ? 1u : 0u;
		clouds.detailNoiseScale = (std::max)(s.detailNoiseScale, 0.01f);
		clouds.previousLightModel = GCloudPreviousLightModel.Get() != 0 ? 1.0f : 0.0f;
		clouds.noiseSet = GCloudNoiseSet.Get() != 0 ? 1u : 0u;
		clouds.stepModel = GCloudStepModel.Get() != 0 ? 1.0f : 0.0f;
		clouds.sunGridIndex = rhi::InvalidBindlessIndex; // AddSunGridPass(メインパスのみ)が充填
		clouds.sunGridValid = 0;
	}

	bool VolumetricCloudsPass::NdfInputs::operator==(const NdfInputs& o) const noexcept
	{
		const CloudWeatherState& a{ weather };
		const CloudWeatherState& b{ o.weather };
		return a.coverageBias == b.coverageBias && a.coverageScale == b.coverageScale && a.typeBias == b.typeBias
			&& a.bottomTypeBias == b.bottomTypeBias && a.minHeight01 == b.minHeight01 && a.maxHeight01 == b.maxHeight01
			&& a.heightVariation == b.heightVariation && a.cirrusCoverage == b.cirrusCoverage && a.cirrusType == b.cirrusType
			&& a.patternRepeat == b.patternRepeat && a.precipitation == b.precipitation
			&& evolutionTimeQuantized == o.evolutionTimeQuantized
			&& influenceA == o.influenceA && influenceB == o.influenceB && influenceStrength == o.influenceStrength
			&& densityModel == o.densityModel;
	}

	// NDF: 毎フレーム import(読み側の Read 宣言に必要)するが、生成は「生成器の入力が変わったとき」だけ。
	// 風はサンプル時のスクロールで NDF 自体は静止しているため、天候状態が一定で進化が止まっていれば
	// 一度も再生成しない(進化中は ndfEvolutionStep 秒ごと)。シャドウ/メインのどちらが先に呼んでも 1 フレーム 1 回。
	void VolumetricCloudsPass::EnsureNdf(RenderGraph& graph, const FrameConstants& fc, RenderView& view)
	{
		// import はグラフごと(RenderGraph のハンドルはグラフ内の index。複数窓 = 同フレームに複数グラフ)。
		// 再生成/周回の判断はフレーム 1 回(最初のグラフが担い、後続グラフは import だけ)。
		const bool newFrame{ _ndfDecisionFrameIndex != view.GetFrameIndex() };
		if (!newFrame && _ndfImportGraph == &graph && _ndfImportFrameIndex == view.GetFrameIndex())
		{
			return;
		}
		_ndfImportFrameIndex = view.GetFrameIndex();
		_ndfImportGraph = &graph;
		for (uint32_t i{ 0 }; i < 2; ++i)
		{
			const rhi::PipelineAccess current{ _ndfImported[i] ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined };
			_ndfAHandle[i] = graph.ImportTexture(i == 0 ? u8"CloudNdfA0" : u8"CloudNdfA1", _ndfA[i], _device.GetTextureDesc(_ndfA[i]),
				current, rhi::PipelineAccess::SrvPixel);
			_ndfBHandle[i] = graph.ImportTexture(i == 0 ? u8"CloudNdfB0" : u8"CloudNdfB1", _ndfB[i], _device.GetTextureDesc(_ndfB[i]),
				current, rhi::PipelineAccess::SrvPixel);
			_ndfImported[i] = true;
		}
		if (!newFrame)
		{
			return; // 同フレームの別グラフ: 生成済み(先行グラフが実行済み)の NDF を読むだけ
		}
		_ndfDecisionFrameIndex = view.GetFrameIndex();

		// 太陽グリッドの周回制御はここ(AddSunGridPass より前)で 1 フレーム 1 回決める。再開始が今フレーム起こるなら
		// 周回頭 = NDF を再生成してよいフレームなので、判定を AddSunGridPass に置くと「古い NDF で新周回を開始」になる。
		const bool gridOn{ GCloudSunGrid.Get() != 0 };
		const uint32_t gridSlices{ std::clamp<uint32_t>(static_cast<uint32_t>((std::max)(GCloudSunGridSlices.Get(), 1)), 1u, kSunGridResolutionZ) };
		if (gridOn)
		{
			// A settings/noise change invalidates the completed cache as well as the bake.
			if (_sunGridRestartPending) { _sunGridReadValid = false; }
			if (_sunGridSliceCursor != 0 && ShouldRestartSunGrid(fc))
			{
				_sunGridSliceCursor = 0;
			}
			_sunGridRestartPending = false;
		}
		else
		{
			_ndfRead = _ndfLatest; // グリッド無し: 最新世代を直接読む
		}

		NdfInputs inputs{};
		inputs.weather = fc.weather;
		const float step{ (std::max)(GCloudNdfEvolutionStep.Get(), 1.0e-3f) };
		inputs.evolutionTimeQuantized = std::floor(_evolutionTime / step) * step;
		inputs.influenceA = _influenceASrv;
		inputs.influenceB = _influenceBSrv;
		inputs.influenceStrength = _influenceStrength;
		inputs.densityModel = fc.clouds.densityModel;
		if (_ndfEverGenerated && inputs.densityModel != _lastNdfInputs.densityModel)
		{
			// 密度の式を切り替えた: 旧い式で積んだ密度グリッドと雲の履歴は無関係な値なので捨てる。
			_sunGridRestartPending = true;
			_historyInvalidatePending = true;
		}
		// 入力不変でも周回完成時の読み世代公開は必要。省略するのは再生成だけ。
		// 太陽/天頂密度グリッドは 32 スライスを複数フレームで焼く。途中で NDF を更新すると 1 枚のグリッドに
		// 複数時点の天候/進化が混在し(Z 方向の帯・光量の泳ぎ)、再生成はサイクル境界(スライス 0)まで先送りする。
		// 進化の刻み(ndfEvolutionStep)がサイクル長より短くても、サイクル頭で最新の入力に追いつく。
		const bool inputsChanged{ !_ndfEverGenerated || !(inputs == _lastNdfInputs) };
		const auto update = PlanCloudNdfUpdate(inputsChanged, _ndfEverGenerated, gridOn,
			_sunGridSliceCursor, gridSlices, kSunGridResolutionZ, _ndfRead, _ndfLatest,
			_sunGridNdfIndex[_sunGridWriteIndex]);
		if (update.generate) // 周回途中なら次の周回頭まで先送り
		{
			// 生成先: グリッド有りなら読み側と別の世代(進行中の周回が読む世代は周回頭なので存在しない)。
			// グリッド無し/初回は読み側へ直接(_ndfRead == _ndfLatest)。
			const uint32_t target{ update.target };
			_lastNdfInputs = inputs;
			_ndfEverGenerated = true;
			_ndfFrameIndex = view.GetFrameIndex();
			_ndfLatest = target;
			AddNdfGeneratePass(graph, fc, target);
			AddNdfMipPasses(graph, target);
		}
		_ndfRead = update.read;

	}

	bool VolumetricCloudsPass::ShouldRestartSunGrid(const FrameConstants& fc) const noexcept
	{
		// 周回途中で太陽方向/層/設定が変わったり、カメラがグリッド原点から大きく離れたら周回をやり直す
		// (古いスライスと新しいスライスの混在を防ぐ。完成グリッドは最大 2 周回ぶん古いので、条件が変わった
		// ときの鮮度はここで担保する)。
		const uint32_t write{ _sunGridWriteIndex };
		const Vector3f snapSun{ _sunGridSnapshot[write].sunDirection };
		const float sunDot{ Vector3f::Dot(snapSun, fc.clouds.sunDirection) };
		const bool layerChanged{ _sunGridLayerMinKm[write] != fc.settings.layerMinKm || _sunGridLayerMaxKm[write] != fc.settings.layerMaxKm };
		const Vector3f originDelta{ fc.clouds.cameraPosKm - _sunGridOriginKm[write] };
		const float movedKm{ std::sqrt(originDelta.GetX() * originDelta.GetX() + originDelta.GetY() * originDelta.GetY()) };
		const bool cameraLeft{ movedKm > _sunGridExtentKm[write] * 0.25f };
		return sunDot < 0.9994f || layerChanged || cameraLeft || _sunGridRestartPending; // ≈2°
	}

	void VolumetricCloudsPass::AddNdfGeneratePass(RenderGraph& graph, const FrameConstants& fc, const uint32_t target)
	{
		const RGTextureHandle ndfA{ _ndfAHandle[target] };
		const RGTextureHandle ndfB{ _ndfBHandle[target] };
		struct CloudNdfPassData
		{
			RGTextureUAV a{};
			RGTextureUAV b{};
		};
		(void)graph.AddComputePass<CloudNdfPassData>(
			u8"CloudNdfGenerate",
			[&](ComputePassBuilder& builder, CloudNdfPassData& passData)
			{
				passData.a = builder.Write(graph.CreateUAV(ndfA, RGTextureSubresourceRange::Mip(0)));
				passData.b = builder.Write(graph.CreateUAV(ndfB, RGTextureSubresourceRange::Mip(0)));
			},
			[device = &_device, pipeline = _ndfGeneratePipeline, w = fc.weather, evolutionTime = _lastNdfInputs.evolutionTimeQuantized,
				densityModel = _lastNdfInputs.densityModel,
				infA = _influenceASrv, infB = _influenceBSrv, infStrength = _influenceStrength](
				const RenderGraphRegistry& registry, const CloudNdfPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudNoiseGenConstantsCB constants{};
				constants.ndfAUavIndex = registry.GetUavIndex(passData.a);
				constants.ndfBUavIndex = registry.GetUavIndex(passData.b);
				constants.ndfResolution = kNdfResolution;
				constants.evolutionTime = evolutionTime;
				constants.coverageBias = w.coverageBias;
				constants.coverageScale = w.coverageScale;
				constants.typeBias = w.typeBias;
				constants.bottomTypeBias = w.bottomTypeBias;
				constants.minHeight01 = w.minHeight01;
				constants.maxHeight01 = w.maxHeight01;
				constants.heightVariation = w.heightVariation;
				constants.cirrusCoverage = w.cirrusCoverage;
				constants.cirrusType = w.cirrusType;
				constants.patternRepeat = w.patternRepeat;
				constants.precipitation = w.precipitation;
				constants.influenceAIndex = infA;
				constants.influenceBIndex = infB;
				constants.influenceStrength = infStrength;
				constants.densityModel = densityModel;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(kNdfResolution / 8, kNdfResolution / 8, 1);
			});
	}

	// NDF の mip チェーン(生成直後)。mip m-1 の SRV(その mip だけの範囲)→ mip m の UAV。
	void VolumetricCloudsPass::AddNdfMipPasses(RenderGraph& graph, const uint32_t target)
	{
		const RGTextureHandle ndfA{ _ndfAHandle[target] };
		const RGTextureHandle ndfB{ _ndfBHandle[target] };
		struct CloudNdfMipPassData
		{
			RGTextureSRV srcA{};
			RGTextureSRV srcB{};
			RGTextureUAV dstA{};
			RGTextureUAV dstB{};
		};
		for (uint32_t mip{ 1 }; mip < kNdfMipCount; ++mip)
		{
			const uint32_t dstResolution{ kNdfResolution >> mip };
			(void)graph.AddComputePass<CloudNdfMipPassData>(
				u8"CloudNdfMip",
				[&](ComputePassBuilder& builder, CloudNdfMipPassData& passData)
				{
					passData.srcA = builder.Read(graph.CreateSRV(ndfA, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip - 1))));
					passData.srcB = builder.Read(graph.CreateSRV(ndfB, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip - 1))));
					passData.dstA = builder.Write(graph.CreateUAV(ndfA, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
					passData.dstB = builder.Write(graph.CreateUAV(ndfB, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
				},
				[device = &_device, pipeline = _ndfDownsamplePipeline, dstResolution](
					const RenderGraphRegistry& registry, const CloudNdfMipPassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gCloudNoiseGenConstantsCB constants{};
					constants.ndfSrcAIndex = registry.GetSrvIndex(passData.srcA);
					constants.ndfSrcBIndex = registry.GetSrvIndex(passData.srcB);
					constants.ndfAUavIndex = registry.GetUavIndex(passData.dstA);
					constants.ndfBUavIndex = registry.GetUavIndex(passData.dstB);
					constants.ndfDstResolution = dstResolution;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((dstResolution + 7) / 8, (dstResolution + 7) / 8, 1);
				});
		}
	}

	bool VolumetricCloudsPass::RefreshNoiseSet()
	{
		const int32_t noiseSet{ GCloudNoiseSet.Get() != 0 ? 1 : 0 };
		if (_bakedNoiseSet != noiseSet)
		{
			// ノイズセット変更: 今フレームは再ベイク(AddPasses が積む)。同一グラフ内で bake の UAV 書き込みより前に
			// 影パスが未宣言の bindless 読みをするとレースになるので、変更フレームは両パスともサンプルしない。
			_noiseBaked = false;
			_readyForSampling = false;
			// 旧ノイズで積んだ密度グリッドと雲履歴は新ノイズと無関係な値なので捨てる(初回ベイクは対象外)。
			if (_bakedNoiseSet >= 0)
			{
				_sunGridRestartPending = true;
				_historyInvalidatePending = true;
			}
		}
		return _readyForSampling;
	}

	// 太陽/天頂密度グリッド(2023 p123-124): 書き込み側へ毎フレーム数スライスずつ積み、全スライス完了で読み出し側と交換。
	// 読み出し側の SRV/原点を fc.clouds へ充填し、raymarch パスが Read 宣言するためのハンドルを返す。
	void VolumetricCloudsPass::AddSunGridPass(RenderGraph& graph, FrameConstants& fc, RenderView& view, RGTextureHandle& outReadGrid)
	{
		(void)view;
		outReadGrid = RGTextureHandle{};
		if (GCloudSunGrid.Get() == 0)
		{
			_sunGridReadValid = false;
			_sunGridSliceCursor = 0;
			return;
		}
		const uint32_t write{ _sunGridWriteIndex };
		// 周回のやり直し判定は EnsureNdf(同フレーム・先行)が済ませている(NDF 再生成と同じ判断を共有するため)。
		const bool writeThisFrame{ _sunGridFrameIndex != view.GetFrameIndex() };
		_sunGridFrameIndex = view.GetFrameIndex();
		if (writeThisFrame && _sunGridSliceCursor == 0)
		{
			// 新しい周回: 定数のスナップショット(太陽方向/風/NDF/層/消散)を固定し、全スライスを同じ条件で生成する
			// (フレームごとの定数を使うと 16 フレーム分の状態が 1 枚に混在し、Z 方向の帯や光の泳ぎになる)。
			// NDF は「直近に生成した世代」(_ndfLatest)。完成時にメイン/影の読み側をこの世代へ切り替える。
			_sunGridSnapshot[write] = fc.clouds;
			_sunGridNdfIndex[write] = _ndfLatest;
			_sunGridSnapshot[write].ndfAIndex = _ndfASrv[_ndfLatest];
			_sunGridSnapshot[write].ndfBIndex = _ndfBSrv[_ndfLatest];
			_sunGridOriginKm[write] = fc.clouds.cameraPosKm;
			_sunGridExtentKm[write] = (std::max)(GCloudSunGridExtentKm.Get(), 1.0f);
			_sunGridLayerMinKm[write] = fc.settings.layerMinKm;
			_sunGridLayerMaxKm[write] = fc.settings.layerMaxKm;
		}
		const RGTextureHandle writeGrid{ graph.ImportTexture(write == 0 ? u8"CloudSunGrid0" : u8"CloudSunGrid1", _sunGrid[write],
			_device.GetTextureDesc(_sunGrid[write]),
			_sunGridImported[write] ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
		_sunGridImported[write] = true;

		const uint32_t slices{ writeThisFrame ? std::clamp<uint32_t>(static_cast<uint32_t>((std::max)(GCloudSunGridSlices.Get(), 1)), 1u, kSunGridResolutionZ) : 0u };
		const uint32_t sliceBegin{ _sunGridSliceCursor };
		const uint32_t sliceCount{ (std::min)(slices, kSunGridResolutionZ - sliceBegin) };
		if (sliceCount != 0)
		{
		struct CloudSunGridPassData
		{
			RGTextureUAV output{};
			RGTextureSRV ndfA{};
			RGTextureSRV ndfB{};
		};
		(void)graph.AddComputePass<CloudSunGridPassData>(
			u8"CloudSunDensityGrid",
			[&](ComputePassBuilder& builder, CloudSunGridPassData& passData)
			{
				passData.output = builder.Write(graph.CreateUAV(writeGrid));
				passData.ndfA = builder.Read(graph.CreateSRV(_ndfAHandle[_sunGridNdfIndex[write]]), rhi::PipelineAccess::SrvCompute);
				passData.ndfB = builder.Read(graph.CreateSRV(_ndfBHandle[_sunGridNdfIndex[write]]), rhi::PipelineAccess::SrvCompute);
			},
			[device = &_device, pipeline = _sunGridPipeline, clouds = _sunGridSnapshot[write], sliceBegin, sliceCount,
				originKm = _sunGridOriginKm[write], extentKm = _sunGridExtentKm[write]](
				const RenderGraphRegistry& registry, const CloudSunGridPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudRayMarchingConstantsCB constants{};
				constants.clouds = clouds;
				constants.clouds.ndfAIndex = registry.GetSrvIndex(passData.ndfA);
				constants.clouds.ndfBIndex = registry.GetSrvIndex(passData.ndfB);
				constants.sunGridUavIndex = registry.GetUavIndex(passData.output);
				constants.sunGridWriteOriginKm = originKm;
				constants.sunGridWriteExtentKm = extentKm;
				constants.sunGridSliceBegin = sliceBegin;
				constants.sunGridResolutionXY = kSunGridResolutionXY;
				constants.sunGridResolutionZ = kSunGridResolutionZ;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(kSunGridResolutionXY / 8, kSunGridResolutionXY / 8, sliceCount);
			});
		}
		_sunGridSliceCursor += sliceCount;
		bool completedThisFrame{ false };
		if (_sunGridSliceCursor >= kSunGridResolutionZ)
		{
			_sunGridSliceCursor = 0;
			_sunGridWriteIndex = 1 - write;
			_sunGridReadValid = true;
			completedThisFrame = true;
		}
		// メイン/影の NDF 読み側(EnsureNdf が完成予定を織り込んで決めた世代)。
		fc.clouds.ndfAIndex = _ndfASrv[_ndfRead];
		fc.clouds.ndfBIndex = _ndfBSrv[_ndfRead];

		// 読み出し側(直前に完成したバッファ)。通常は書き込み側と別テクスチャ。
		// ただし今フレームで完成した場合は read == write(いま UAV で書いたテクスチャ)。これを別名で import し直すと
		// グラフ上は別リソースになり UAV→SRV のバリアが出ない(描画が UNORDERED_ACCESS レイアウトのまま SRV で読む =
		// GPU 検証エラー)。同じ RG ハンドルを使い、書き込みパス→raymarch の依存と遷移をグラフに任せる。
		if (_sunGridReadValid)
		{
			const uint32_t read{ 1 - _sunGridWriteIndex };
			outReadGrid = completedThisFrame
				? writeGrid
				: graph.ImportTexture(read == 0 ? u8"CloudSunGrid0" : u8"CloudSunGrid1", _sunGrid[read],
					_device.GetTextureDesc(_sunGrid[read]), rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
			fc.clouds.sunGridIndex = _sunGridSrv[read];
			fc.clouds.sunGridValid = 1;
			fc.clouds.sunGridOriginKm = _sunGridOriginKm[read];
			fc.clouds.sunGridExtentKm = _sunGridExtentKm[read];
			fc.clouds.sunGridMinZKm = _sunGridLayerMinKm[read];
			fc.clouds.sunGridMaxZKm = _sunGridLayerMaxKm[read];
		}
	}

	CloudShadowMapOutput VolumetricCloudsPass::AddShadowMapPass(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
		const DirectionalLightFeature* directionalLights, RenderView& view)
	{
		CloudShadowMapOutput result{};
		if (!RefreshNoiseSet())
		{
			return result;
		}
		FrameConstants fc{};
		BuildFrameConstants(skyParams, directionalLights, view, fc);
		if (!fc.settings.shadowEnabled || fc.sunDirectionWs.LengthSquared() < 1.0e-6f)
		{
			return result;
		}
		EnsureNdf(graph, fc, view);

		const Vector3f sun{ fc.sunDirectionWs.NormalizedUnsafe() };
		const Vector3f seed{ (std::abs(sun.GetY()) > 0.99f) ? Vector3f{ 1.0f, 0.0f, 0.0f } : Vector3f{ 0.0f, 1.0f, 0.0f } };
		const Vector3f axisU{ Vector3f::Cross(seed, sun).NormalizedUnsafe() };
		const Vector3f axisV{ Vector3f::Cross(sun, axisU) };
		const auto toSky = [](const Vector3f& v) { return Vector3f{ v.GetX(), -v.GetZ(), v.GetY() }; };

		const uint32_t resolution{ (std::max)(fc.settings.shadowResolution, 64u) };
		rhi::TextureDesc desc{};
		desc.width = resolution;
		desc.height = resolution;
		desc.format = rhi::TextureFormat::R16_Float;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle map{ graph.CreateTexture(u8"CloudShadowMap", desc) };

		struct CloudShadowPassData
		{
			RGTextureUAV output{};
			RGTextureSRV ndfA{};
			RGTextureSRV ndfB{};
		};
		(void)graph.AddComputePass<CloudShadowPassData>(
			u8"CloudShadowMap",
			[&](ComputePassBuilder& builder, CloudShadowPassData& passData)
			{
				passData.output = builder.Write(graph.CreateUAV(map));
				passData.ndfA = builder.Read(graph.CreateSRV(_ndfAHandle[_ndfRead]), rhi::PipelineAccess::SrvCompute);
				passData.ndfB = builder.Read(graph.CreateSRV(_ndfBHandle[_ndfRead]), rhi::PipelineAccess::SrvCompute);
			},
			[device = &_device, pipeline = _shadowMapPipeline, clouds = fc.clouds, resolution,
				centerKm = fc.clouds.cameraPosKm, axisUKm = toSky(axisU), axisVKm = toSky(axisV),
				extentKm = fc.settings.shadowExtentKm](
				const RenderGraphRegistry& registry, const CloudShadowPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudRayMarchingConstantsCB constants{};
				constants.clouds = clouds;
				constants.clouds.ndfAIndex = registry.GetSrvIndex(passData.ndfA);
				constants.clouds.ndfBIndex = registry.GetSrvIndex(passData.ndfB);
				constants.shadowCenterKm = centerKm;
				constants.shadowUavIndex = registry.GetUavIndex(passData.output);
				constants.shadowAxisU = axisUKm;
				constants.shadowExtentKm = extentKm;
				constants.shadowAxisV = axisVKm;
				constants.shadowResolution = resolution;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((resolution + 7) / 8, (resolution + 7) / 8, 1);
			});

		result.map = map;
		result.centerWs = fc.cameraPosWs;
		result.axisU = axisU;
		result.axisV = axisV;
		result.extentWs = fc.settings.shadowExtentKm / fc.km;
		result.valid = true;
		return result;
	}

	RGTextureHandle VolumetricCloudsPass::AddPasses(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
		const DirectionalLightFeature* directionalLights, RenderView& view,
		RGTextureHandle sceneDepth, RGTextureHandle sceneColor, uint32_t debugMode, uint32_t skyIrradianceShSrv,
		RGTextureHandle skyTransmittanceLut, RGTextureHandle skyAerialPerspectiveLut, HistoryTexture& viewHistory,
		HistoryTexture& viewDistanceHistory)
	{
		const int32_t noiseSet{ GCloudNoiseSet.Get() != 0 ? 1 : 0 };
		(void)RefreshNoiseSet();
		_readyForSampling = _noiseBaked;

		// ---- 起動時ベイク(ノイズ / VP LUT / cirrus) ----
		if (!_noiseBaked)
		{
			_noiseBaked = true;
			_bakedNoiseSet = noiseSet;
			const auto import = [&](const char8_t* name, rhi::TextureHandle handle)
			{
				return graph.ImportTexture(name, handle, _device.GetTextureDesc(handle),
					rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel);
			};
			const RGTextureHandle base{ import(u8"CloudBaseNoise", _baseNoise) };
			const RGTextureHandle detail{ import(u8"CloudDetailNoise", _detailNoise) };
			const RGTextureHandle lut{ import(u8"CloudVpLut", _vpLut) };
			const RGTextureHandle cirrus{ import(u8"CloudCirrusTex", _cirrusTex) };

			struct CloudBakePassData
			{
				RGTextureUAV baseMips[kBaseNoiseMipCount]{};
				RGTextureUAV detailMips[kDetailNoiseMipCount]{};
				RGTextureUAV lut{};
				RGTextureUAV cirrus{};
			};
			(void)graph.AddComputePass<CloudBakePassData>(
				u8"CloudTextureBake",
				[&](ComputePassBuilder& builder, CloudBakePassData& passData)
				{
					for (uint16_t mip{ 0 }; mip < kBaseNoiseMipCount; ++mip)
					{
						passData.baseMips[mip] = builder.Write(graph.CreateUAV(base, RGTextureSubresourceRange::Mip(mip)));
					}
					for (uint16_t mip{ 0 }; mip < kDetailNoiseMipCount; ++mip)
					{
						passData.detailMips[mip] = builder.Write(graph.CreateUAV(detail, RGTextureSubresourceRange::Mip(mip)));
					}
					passData.lut = builder.Write(graph.CreateUAV(lut));
					passData.cirrus = builder.Write(graph.CreateUAV(cirrus));
				},
				[device = &_device, basePipeline = _bakeBasePipeline, lutPipeline = _bakeVpLutPipeline, cirrusPipeline = _bakeCirrusPipeline, noiseSet](
					const RenderGraphRegistry& registry, const CloudBakePassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gCloudNoiseGenConstantsCB constants{};
					constants.baseResolution = kBaseNoiseResolution;
					constants.lutResolution = kVpLutResolution;
					constants.cirrusResolution = kCirrusResolution;
					constants.vpLutUavIndex = registry.GetUavIndex(passData.lut);
					constants.cirrusUavIndex = registry.GetUavIndex(passData.cirrus);
					constants.influenceAIndex = rhi::InvalidBindlessIndex;
					constants.influenceBIndex = rhi::InvalidBindlessIndex;
					constants.noiseSet = static_cast<uint32_t>(noiseSet);

					commandContext.SetPipeline(basePipeline);
					for (uint32_t mip{ 0 }; mip < kBaseNoiseMipCount; ++mip)
					{
						const uint32_t mipRes{ kBaseNoiseResolution >> mip };
						constants.outputMip = mip;
						constants.baseUavIndex = registry.GetUavIndex(passData.baseMips[mip]);
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Dispatch((mipRes + 7) / 8, (mipRes + 7) / 8, (mipRes + 7) / 8);
					}
					// 前作(Horizon Zero Dawn)の密度の式用の高周波ノイズ(NoiseGen.slang の kNoiseSetDetail2015)。同じエントリで解像度とノイズの種類だけ替える。
					constants.noiseSet = 2;
					constants.baseResolution = kDetailNoiseResolution;
					for (uint32_t mip{ 0 }; mip < kDetailNoiseMipCount; ++mip)
					{
						const uint32_t mipRes{ kDetailNoiseResolution >> mip };
						constants.outputMip = mip;
						constants.baseUavIndex = registry.GetUavIndex(passData.detailMips[mip]);
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Dispatch((mipRes + 7) / 8, (mipRes + 7) / 8, (mipRes + 7) / 8);
					}
					constants.noiseSet = static_cast<uint32_t>(noiseSet);
					constants.baseResolution = kBaseNoiseResolution;
					constants.outputMip = 0;
					constants.baseUavIndex = registry.GetUavIndex(passData.baseMips[0]);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.SetPipeline(lutPipeline);
					commandContext.Dispatch(kVpLutResolution / 8, kVpLutResolution / 8, 1);
					commandContext.SetPipeline(cirrusPipeline);
					commandContext.Dispatch(kCirrusResolution / 8, kCirrusResolution / 8, 1);
				});
		}

		if (!_readyForSampling)
		{
			return sceneColor;
		}

		FrameConstants fc{};
		BuildFrameConstants(skyParams, directionalLights, view, fc);
		EnsureNdf(graph, fc, view);
		RGTextureHandle sunGridRead{};
		AddSunGridPass(graph, fc, view, sunGridRead);
		const VolumetricCloudsSettings& s{ fc.settings };
		shadergen::VolumetricCloudsConstants& clouds{ fc.clouds };
		const float km{ fc.km };
		const Vector3f windDeltaWorld{ fc.windDeltaWorld };
		if (debugMode != 0) { clouds.debugMode = debugMode; } // 0 のときは BuildFrameConstants の値(ShapeOnly)を保つ
		clouds.skyIrradianceShIndex = skyIrradianceShSrv;

		// ---- 1) レイマーチ(1/divisor 解像度) ----
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		const int32_t divisorCvar{ GCloudResolutionDivisor.Get() };
		const uint32_t divisor{ divisorCvar >= 4 ? 4u : (divisorCvar >= 2 ? 2u : 1u) };
		const uint32_t marchWidth{ (width + divisor - 1) / divisor };
		const uint32_t marchHeight{ (height + divisor - 1) / divisor };
		clouds.resolutionDivisor = divisor;
		// 担当画素の順番は周回(divisor² フレーム)ごとに入れ替える。順番が毎周回同じだと、カメラの動きの周期と揃ったとき
		// (例: 1 フレーム 8/3 画素 = 3 フレームで 2 ブロック)に、新しいサンプルが雲の同じ位置にだけ入り続け、
		// 4 画素周期の格子状の点になる。周回の中では全画素を 1 回ずつ担当する(奇数倍 + ずらしは 2 の冪の上で全単射)。
		{
			const uint32_t cycleLength{ divisor * divisor };
			const uint32_t frameIndex{ static_cast<uint32_t>(view.GetFrameIndex()) };
			const uint32_t slot{ frameIndex % cycleLength };
			uint32_t cycleHash{ (frameIndex / cycleLength) * 747796405u + 2891336453u };
			cycleHash = ((cycleHash >> ((cycleHash >> 28u) + 4u)) ^ cycleHash) * 277803737u;
			cycleHash ^= cycleHash >> 22u;
			const uint32_t multiplier{ ((cycleHash >> 8u) & 0xFu) | 1u };
			clouds.subPixelIndex = (slot * multiplier + (cycleHash & 0xFu)) % cycleLength;
		}

		rhi::TextureDesc scatteringDesc{};
		scatteringDesc.width = marchWidth;
		scatteringDesc.height = marchHeight;
		scatteringDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		scatteringDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle scattering{ graph.CreateTexture(u8"CloudScattering", scatteringDesc) };

		rhi::TextureDesc distanceDesc{ scatteringDesc };
		distanceDesc.format = rhi::TextureFormat::R16_Float;
		const RGTextureHandle cloudDistance{ graph.CreateTexture(u8"CloudDistance", distanceDesc) };

		struct CloudRayMarchPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV transmittanceLut{};
			RGTextureSRV aerialPerspectiveLut{};
			RGTextureSRV ndfA{};
			RGTextureSRV ndfB{};
			RGTextureSRV sunGrid{};
			RGTextureHandle scattering{};
			RGTextureHandle distance{};
		};
		(void)graph.AddRasterPass<CloudRayMarchPassData>(
			u8"CloudRayMarching",
			[&](RasterPassBuilder& builder, CloudRayMarchPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.ndfA = builder.Read(graph.CreateSRV(_ndfAHandle[_ndfRead]));
				passData.ndfB = builder.Read(graph.CreateSRV(_ndfBHandle[_ndfRead]));
				if (sunGridRead.IsValid())
				{
					passData.sunGrid = builder.Read(graph.CreateSRV(sunGridRead));
				}
				if (skyTransmittanceLut.IsValid())
				{
					passData.transmittanceLut = builder.Read(graph.CreateSRV(skyTransmittanceLut));
				}
				if (skyAerialPerspectiveLut.IsValid())
				{
					passData.aerialPerspectiveLut = builder.Read(graph.CreateSRV(skyAerialPerspectiveLut));
				}
				passData.scattering = builder.UseColorTarget(graph.CreateRTV(scattering), rhi::RenderTargetAction::Clear_Store);
				passData.distance = builder.UseColorTarget(graph.CreateRTV(cloudDistance), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline = _rayMarchingPipeline, clouds, viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& registry, const CloudRayMarchPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudRayMarchingConstantsCB constants{};
				constants.clouds = clouds;
				constants.clouds.ndfAIndex = registry.GetSrvIndex(passData.ndfA);
				constants.clouds.ndfBIndex = registry.GetSrvIndex(passData.ndfB);
				constants.clouds.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				if (passData.transmittanceLut.IsValid())
				{
					constants.clouds.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittanceLut);
				}
				if (passData.aerialPerspectiveLut.IsValid())
				{
					constants.clouds.aerialPerspectiveLutIndex = registry.GetSrvIndex(passData.aerialPerspectiveLut);
				}
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			});

		// ---- 2) 時間再構成 ----
		HistoryTexture& history{ viewHistory };
		if (debugMode != 0 || _historyInvalidatePending)
		{
			// デバッグ表示、または設定(feature revision)の即時変更: 旧条件の色/距離履歴は捨てる。
			// pending は「全ビューが 1 回ずつ捨てる」のが理想だが、view 数は不定なので次フレームまで立てたままにし、
			// フレームが進んだら下ろす(_prevFrameIndex で判定)。
			history.Invalidate();
			viewDistanceHistory.Invalidate();
			if (_historyInvalidatePending && _historyInvalidateArmedFrame == ~0ull)
			{
				_historyInvalidateArmedFrame = view.GetFrameIndex();
			}
		}
		// カメラカット検出(テレポート/シネマティック/エディタ視点切替): 1 フレームで位置が大きく飛ぶか
		// 向きが大きく変わったら履歴を捨てる(再投影は成立しても内容が無関係な旧雲になる)。
		{
			PrevCamera* slot{ nullptr };
			for (PrevCamera& cam : _prevCameras)
			{
				if (cam.key == static_cast<const void*>(&viewHistory)) { slot = &cam; break; }
			}
			if (slot == nullptr)
			{
				for (PrevCamera& cam : _prevCameras)
				{
					if (cam.key == nullptr) { slot = &cam; break; }
				}
			}
			if (slot == nullptr) { slot = &_prevCameras[0]; }
			const Vector3f forwardWs{ fc.cameraForwardWs };
			const float projScaleY{ view.GetProjectionScaleY() }; // 1/tan(fovY/2)。FOV 変更(ズーム/シネマティック)もカット扱い
			if (slot->valid && slot->key == static_cast<const void*>(&viewHistory))
			{
				const float jumpWorld{ (fc.cameraPosWs - slot->positionWs).Length() };
				const float jumpKm{ jumpWorld * km };
				const float turnDot{ Vector3f::Dot(forwardWs, slot->forwardWs) };
				const bool fovChanged{ std::abs(projScaleY - slot->projScaleY) > 0.01f * (std::max)(slot->projScaleY, 1.0e-3f) };
				if (jumpKm > 0.05f || turnDot < 0.866f || fovChanged) // 50m/フレーム超 or 30° 超 or FOV 1% 超
				{
					history.Invalidate();
					viewDistanceHistory.Invalidate();
				}
			}
			slot->key = static_cast<const void*>(&viewHistory);
			slot->positionWs = fc.cameraPosWs;
			slot->forwardWs = forwardWs;
			slot->projScaleY = projScaleY;
			slot->valid = true;
		}
		rhi::TextureDesc historyDesc{};
		historyDesc.width = width;
		historyDesc.height = height;
		historyDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		historyDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const HistoryTextureHandles hist{ history.Import(graph, historyDesc, view.GetHistoryKey()) };
		rhi::TextureDesc distanceHistoryDesc{ historyDesc };
		distanceHistoryDesc.format = rhi::TextureFormat::R16G16_Float; // x=代表距離 km(負=遮蔽) y=収束度(0=フォールバック直後 … 1=確定)
		const HistoryTextureHandles distHist{ viewDistanceHistory.Import(graph, distanceHistoryDesc, view.GetHistoryKey()) };

		struct CloudResolvePassData
		{
			RGTextureSRV scattering{};
			RGTextureSRV distance{};
			RGTextureSRV prev{};
			RGTextureSRV prevDistance{};
			RGTextureSRV depth{};
			RGTextureUAV output{};
			RGTextureUAV outputDistance{};
		};
		(void)graph.AddComputePass<CloudResolvePassData>(
			u8"CloudTemporalResolve",
			[&](ComputePassBuilder& builder, CloudResolvePassData& passData)
			{
				passData.scattering = builder.Read(graph.CreateSRV(scattering));
				passData.distance = builder.Read(graph.CreateSRV(cloudDistance));
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				if (hist.valid && distHist.valid)
				{
					passData.prev = builder.Read(graph.CreateSRV(hist.prev));
					passData.prevDistance = builder.Read(graph.CreateSRV(distHist.prev));
				}
				passData.output = builder.Write(graph.CreateUAV(hist.cur));
				passData.outputDistance = builder.Write(graph.CreateUAV(distHist.cur));
			},
			[device = &_device, pipeline = _temporalResolvePipeline, width, height, divisor,
				subPixelIndex = clouds.subPixelIndex, windDeltaWorld,
				historyValid = hist.valid && distHist.valid, blend = s.temporalBlend, km,
				farFilterStartKm = s.farFilterStartKm, farFilterRangeKm = s.farFilterRangeKm, farFilterStrength = s.farFilterStrength,
				viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& registry, const CloudResolvePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudTemporalConstantsCB constants{};
				constants.currentIndex = registry.GetSrvIndex(passData.scattering);
				constants.distanceIndex = registry.GetSrvIndex(passData.distance);
				constants.historyIndex = historyValid ? registry.GetSrvIndex(passData.prev) : rhi::InvalidBindlessIndex;
				constants.distanceHistoryIndex = historyValid ? registry.GetSrvIndex(passData.prevDistance) : rhi::InvalidBindlessIndex;
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.distanceOutputUavIndex = registry.GetUavIndex(passData.outputDistance);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.blendFactor = blend;
				constants.width = width;
				constants.height = height;
				constants.kmPerWorldUnit = km;
				constants.resolutionDivisor = divisor;
				constants.subPixelIndex = subPixelIndex;
				constants.windDeltaWorld = windDeltaWorld;
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.farFilterStartKm = farFilterStartKm;
				constants.farFilterRangeKm = farFilterRangeKm;
				constants.farFilterStrength = farFilterStrength;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		// ---- 3) 合成 ----
		struct CloudCompositePassData
		{
			RGTextureSRV resolved{};
			RGTextureSRV distance{};
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const CloudCompositePassData& compositePass{ graph.AddRasterPass<CloudCompositePassData>(
			u8"CloudComposite",
			[&](RasterPassBuilder& builder, CloudCompositePassData& passData)
			{
				passData.resolved = builder.Read(graph.CreateSRV(hist.cur));
				passData.distance = builder.Read(graph.CreateSRV(distHist.cur)); // 遮蔽判定(合成で画素ごとに深度と比較)
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _compositePipeline, width, height, km, viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& registry, const CloudCompositePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudTemporalConstantsCB constants{};
				constants.resolvedIndex = registry.GetSrvIndex(passData.resolved);
				constants.distanceIndex = registry.GetSrvIndex(passData.distance);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.width = width;
				constants.height = height;
				constants.kmPerWorldUnit = km;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0);
			}) };

		return compositePass.output;
	}
}
