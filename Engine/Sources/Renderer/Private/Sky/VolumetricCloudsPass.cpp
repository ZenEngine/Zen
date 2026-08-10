#include "VolumetricCloudsPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PsoCache.h>
#include <algorithm>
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
#include <ZnShaders/VolumetricClouds/NoiseGen.CsCloudNoiseComposite.g.h>
#include <ZnShaders/VolumetricClouds/CloudRayMarching.PsCloudRayMarching.g.h>
#include <ZnShaders/VolumetricClouds/CloudTemporalResolve.CsCloudTemporalResolve.g.h>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// 雲の見た目チューニング用 CVar(ライブ調整/自動チューニング用。既定 <0 は「未設定=Settings を使う」)。
	// 負の既定値にして、設定されたときだけ _settings を上書きする(ノイズ再ベイクは不要な項目のみ)。
	namespace
	{
		CVarFloat GCloudCoverage{ u8"r.cloud.coverage", -1.0f, u8"雲量 [0,1](<0=既定)" };
		CVarFloat GCloudType{ u8"r.cloud.type", -1.0f, u8"0=層雲 1=積雲(<0=既定)" };
		CVarFloat GCloudExtinction{ u8"r.cloud.extinction", -1.0f, u8"消散係数 1/km(<0=既定)" };
		CVarFloat GCloudAmbient{ u8"r.cloud.ambient", -1.0f, u8"環境光強度(<0=既定)" };
		CVarFloat GCloudPhase1{ u8"r.cloud.phase1", -2.0f, u8"一次散乱HG g(<-1=既定)" };
		CVarFloat GCloudPhase2{ u8"r.cloud.phase2", -2.0f, u8"二次散乱HG g(<-1=既定)" };
		CVarFloat GCloudMsDepth{ u8"r.cloud.msDepth", -1.0f, u8"多重散乱の深さ乗数(<0=既定)" };
		CVarFloat GCloudMsHeight{ u8"r.cloud.msHeight", -1.0f, u8"多重散乱の高さ乗数(<0=既定)" };
		CVarFloat GCloudBottomKm{ u8"r.cloud.bottomKm", -1.0f, u8"雲層下端 km(<0=既定)" };
		CVarFloat GCloudTopKm{ u8"r.cloud.topKm", -1.0f, u8"雲頂上限 km(<0=既定)" };
		CVarFloat GCloudNoiseScale{ u8"r.cloud.noiseScale", -1.0f, u8"ノイズ周波数 1/km(<0=既定)" };
		CVarFloat GCloudTemporalBlend{ u8"r.cloud.temporalBlend", -1.0f, u8"時間蓄積の履歴混合率(<0=既定)" };
	}

	VolumetricCloudsPass::VolumetricCloudsPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// ノイズベイク CS ×2(1 ファイル 2 エントリ)。
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.NoiseGen", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_noisePipeline = makeComputePipeline("CsCloudNoiseComposite", u8"CloudNoiseCompositePipeline");
		_weatherMapPipeline = makeComputePipeline("CsCloudWeatherMap", u8"CloudWeatherMapPipeline");

		// 雲レイマーチ: フルスクリーン、深度なし、MRT2(散乱 RGBA16F + 代表距離 R16F)へ書く。
		// 合成はしない(時間蓄積 → CloudComposite が担う)。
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

		// 時間蓄積 CS(再投影 + 履歴ブレンド)。
		rhi::ComputePipelineDesc resolveDesc{};
		resolveDesc.computeShader = shaders.GetBytecode("ZnShaders.VolumetricClouds.CloudTemporalResolve", "CsCloudTemporalResolve");
		resolveDesc.debugName = u8"CloudTemporalResolvePipeline";
		_temporalResolvePipeline = psoCache.GetOrCreate(resolveDesc);

		// 蓄積結果をシーンカラーへ premultiplied alpha で合成(SkyAtmosphere と同じブレンド)。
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

		// 永続テクスチャ(初回フレームに一度だけ焼く。SkyLightFeature と同じパターン)。
		// ノイズ合成は MIP チェーン付き(レイマーチが距離に応じて MIP を上げてサンプルする)。
		rhi::TextureCreateDesc noiseDesc{};
		noiseDesc.width = kNoiseResolution;
		noiseDesc.height = kNoiseResolution;
		noiseDesc.depthOrArraySize = static_cast<uint16_t>(kNoiseResolution);
		noiseDesc.dimension = rhi::TextureDimension::Texture3D;
		noiseDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		noiseDesc.numMipLevels = static_cast<uint8_t>(kNoiseMipCount);
		noiseDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		noiseDesc.debugName = u8"CloudNoiseComposite";
		_noiseComposite = device.CreateTexture(noiseDesc);
		_noiseCompositeSrv = device.GetSrvIndex(_noiseComposite);

		rhi::TextureCreateDesc weatherDesc{};
		weatherDesc.width = kWeatherMapResolution;
		weatherDesc.height = kWeatherMapResolution;
		weatherDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		weatherDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		weatherDesc.debugName = u8"CloudWeatherMap";
		_weatherMap = device.CreateTexture(weatherDesc);
		_weatherMapSrv = device.GetSrvIndex(_weatherMap);
	}

	VolumetricCloudsPass::~VolumetricCloudsPass()
	{
		if (_weatherMap.IsValid()) { _device.DestroyTexture(_weatherMap); }
		if (_noiseComposite.IsValid()) { _device.DestroyTexture(_noiseComposite); }
	}

	RGTextureHandle VolumetricCloudsPass::AddPasses(RenderGraph& graph, const SkyAtmosphereParams& skyParams,
		const DirectionalLightFeature* directionalLights, RenderView& view,
		RGTextureHandle sceneDepth, RGTextureHandle sceneColor, uint32_t debugMode, uint32_t skyIrradianceShSrv,
		RGTextureHandle skyTransmittanceLut, HistoryTexture& viewHistory)
	{
		// ベイク翌フレームからサンプル可能(終端 SRV 遷移がグラフ末尾のため。SkyLightFeature と同様)。
		_readyForSampling = _noiseBaked;

		// ---- ノイズベイク(初回のみ)。永続テクスチャを import し、CS ×2 を 1 パスで焼く。 ----
		if (!_noiseBaked)
		{
			_noiseBaked = true;

			const RGTextureHandle noise{ graph.ImportTexture(u8"CloudNoiseComposite", _noiseComposite,
				_device.GetTextureDesc(_noiseComposite), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle weather{ graph.ImportTexture(u8"CloudWeatherMap", _weatherMap,
				_device.GetTextureDesc(_weatherMap), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

			struct CloudNoiseBakePassData
			{
				RGTextureUAV noiseMips[kNoiseMipCount]{};
				RGTextureUAV weather{};
			};
			(void)graph.AddComputePass<CloudNoiseBakePassData>(
				u8"CloudNoiseBake",
				[&](ComputePassBuilder& builder, CloudNoiseBakePassData& passData)
				{
					for (uint16_t mip{ 0 }; mip < kNoiseMipCount; ++mip)
					{
						passData.noiseMips[mip] = builder.Write(
							graph.CreateUAV(noise, RGTextureSubresourceRange::Mip(mip)));
					}
					passData.weather = builder.Write(graph.CreateUAV(weather));
					// import への書き込みは自動で SideEffect(グラフ内で消費されなくてもカリングされない)
				},
				[device = &_device, noisePipeline = _noisePipeline, weatherPipeline = _weatherMapPipeline](
					const RenderGraphRegistry& registry, const CloudNoiseBakePassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gCloudNoiseGenConstantsCB constants{};
					constants.noiseResolution = kNoiseResolution;
					constants.weatherResolution = kWeatherMapResolution;

					// ノイズ合成は MIP ごとに焼く(各 MIP = 連続ノイズ場のスーパーサンプル平均)。
					// 異なるサブリソースへの書き込みなのでディスパッチ間バリアは不要。
					commandContext.SetPipeline(noisePipeline);
					for (uint32_t mip{ 0 }; mip < kNoiseMipCount; ++mip)
					{
						const uint32_t mipRes{ kNoiseResolution >> mip };
						constants.outputMip = mip;
						constants.noiseUavIndex = registry.GetUavIndex(passData.noiseMips[mip]);
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Dispatch((mipRes + 7) / 8, (mipRes + 7) / 8, (mipRes + 7) / 8);
					}

					commandContext.SetPipeline(weatherPipeline);
					constants.outputMip = 0;
					constants.weatherUavIndex = registry.GetUavIndex(passData.weather);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(kWeatherMapResolution / 8, kWeatherMapResolution / 8, 1);
				});
		}

		if (!_readyForSampling)
		{
			return sceneColor; // 初回フレームはベイクのみ(ノイズの終端 SRV 遷移待ち)
		}

		// CVar が設定されていれば _settings を上書き(ライブ調整/自動チューニング)。
		VolumetricCloudsSettings s{ _settings };
		const auto over = [](float cvar, float& target, float sentinel = 0.0f)
		{
			if (cvar >= sentinel) { target = cvar; }
		};
		over(GCloudCoverage.Get(), s.coverage);
		over(GCloudType.Get(), s.cloudType);
		over(GCloudExtinction.Get(), s.extinction);
		over(GCloudAmbient.Get(), s.ambientStrength);
		over(GCloudPhase1.Get(), s.phasePrimaryG, -1.0f);
		over(GCloudPhase2.Get(), s.phaseSecondaryG, -1.0f);
		over(GCloudMsDepth.Get(), s.msDepthPower);
		over(GCloudMsHeight.Get(), s.msHeightPower);
		over(GCloudBottomKm.Get(), s.cloudBottomKm);
		over(GCloudTopKm.Get(), s.cloudTopKm);
		over(GCloudNoiseScale.Get(), s.noiseScale);
		over(GCloudTemporalBlend.Get(), s.temporalBlend);

		// ---- 値域クランプ(CVar/設定の異常値でシェーダの位相・密度・積分が破綻しないように) ----
		s.coverage = std::clamp(s.coverage, 0.0f, 1.0f);
		s.cloudType = std::clamp(s.cloudType, 0.0f, 1.0f);
		s.temporalBlend = std::clamp(s.temporalBlend, 0.0f, 0.98f); // >1 は履歴の外挿(発散)
		s.phasePrimaryG = std::clamp(s.phasePrimaryG, -0.95f, 0.95f); // |g|→1 で HG が発散
		s.phaseSecondaryG = std::clamp(s.phaseSecondaryG, -0.95f, 0.95f);
		s.extinction = (std::max)(s.extinction, 0.0001f);   // <=0 は密度/積分が壊れる
		s.noiseScale = (std::max)(s.noiseScale, 0.0001f);
		s.maxMarchKm = (std::max)(s.maxMarchKm, 0.001f);
		s.ambientStrength = (std::max)(s.ambientStrength, 0.0f);
		s.msDepthPower = (std::max)(s.msDepthPower, 0.0f);
		s.msHeightPower = (std::max)(s.msHeightPower, 0.0f);
		s.cloudBottomKm = (std::max)(s.cloudBottomKm, 0.0f);
		s.cloudTopKm = (std::max)(s.cloudTopKm, s.cloudBottomKm + 0.01f); // 雲頂 > 雲底(等号/逆転で層が消える)

		// ---- GPU 定数(Common.slang の VolumetricCloudsConstants の生成ミラー)。 ----
		// スカイ空間(惑星中心・Z-up・km)の構成は AddSkyAtmospherePasses と同一。
		shadergen::VolumetricCloudsConstants clouds{};

		const float km{ skyParams.kilometersPerWorldUnit };
		const Matrix44f skyFromWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ km, km, km },
			Quaternion::FromRotationX(0.5f * Math::Pi),
			Vector3f{ 0.0f, 0.0f, skyParams.bottomRadiusKm }) };
		const Matrix44f skyInvViewProj{ skyFromWorld * view.ViewProj().InverseFast() };
		static_assert(sizeof(Matrix44f) == 4 * sizeof(Vector4f));
		std::memcpy(&clouds.skyInvViewProjCol0, &skyInvViewProj, sizeof(Matrix44f));

		const Matrix44f worldFromView{ view.WorldToView().InverseFast() };
		float worldFromViewM[16];
		std::memcpy(worldFromViewM, &worldFromView, sizeof(worldFromViewM));
		clouds.cameraPosKm = Vector3f{
			worldFromViewM[12] * km,
			-worldFromViewM[14] * km,
			worldFromViewM[13] * km + skyParams.bottomRadiusKm };
		clouds.bottomRadiusKm = skyParams.bottomRadiusKm;

		// 太陽方向とイルミナンス(SkyAtmosphere と同じ連動規則: 既定はシーン先頭の DirectionalLight)。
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
		clouds.sunDirection = Vector3f{ sunWorld[0], -sunWorld[2], sunWorld[1] }; // world(Y-up)→スカイ空間(Z-up)
		clouds.sunIlluminance = Vector3f{ sunIlluminance[0], sunIlluminance[1], sunIlluminance[2] };

		clouds.cloudBottomKm = s.cloudBottomKm;
		clouds.cloudTopKm = s.cloudTopKm;
		clouds.screenResolution = Vector2f{ static_cast<float>(view.Width()), static_cast<float>(view.Height()) };
		clouds.coverage = s.coverage;
		clouds.cloudType = s.cloudType;
		clouds.noiseScale = s.noiseScale;
		clouds.msDepthPower = s.msDepthPower;
		clouds.msHeightPower = s.msHeightPower;
		clouds.extinction = s.extinction;
		clouds.ambientStrength = s.ambientStrength;
		clouds.phasePrimaryG = s.phasePrimaryG;
		clouds.phaseSecondaryG = s.phaseSecondaryG;
		clouds.maxMarchKm = s.maxMarchKm;
		clouds.stepCount = s.stepCount;
		clouds.noiseIndex = _noiseCompositeSrv;
		clouds.weatherMapIndex = _weatherMapSrv;
		clouds.debugMode = debugMode;
		clouds.skyIrradianceShIndex = skyIrradianceShSrv; // 環境光色 = 天頂の空 SH(無効=太陽色フォールバック)
		clouds.topRadiusKm = skyParams.topRadiusKm;
		clouds.transmittanceLutIndex = rhi::InvalidBindlessIndex; // 有効なら raymarch パス内で SRV index を充填

		// ---- 1) 雲レイマーチ: 深度を読み、散乱(premult)+ 代表距離を MRT へ書く。 ----
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		rhi::TextureDesc scatteringDesc{};
		scatteringDesc.width = width;
		scatteringDesc.height = height;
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
			RGTextureHandle scattering{};
			RGTextureHandle distance{};
		};
		(void)graph.AddRasterPass<CloudRayMarchPassData>(
			u8"CloudRayMarching",
			[&](RasterPassBuilder& builder, CloudRayMarchPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				if (skyTransmittanceLut.IsValid())
				{
					passData.transmittanceLut = builder.Read(graph.CreateSRV(skyTransmittanceLut));
				}
				passData.scattering = builder.UseColorTarget(graph.CreateRTV(scattering), rhi::RenderTargetAction::Clear_Store);
				passData.distance = builder.UseColorTarget(graph.CreateRTV(cloudDistance), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline = _rayMarchingPipeline, clouds, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& registry, const CloudRayMarchPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudRayMarchingConstantsCB constants{};
				constants.clouds = clouds;
				constants.clouds.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				if (passData.transmittanceLut.IsValid())
				{
					constants.clouds.transmittanceLutIndex = registry.GetSrvIndex(passData.transmittanceLut);
				}
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(frameIndex ジッタ用)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			});

		// ---- 2) 時間蓄積: 再投影した履歴とブレンドし、履歴(cur)へ書く。 ----
		// ジッタが常時アニメーションなので、蓄積がステップの縞とノイズを数フレームで消す
		// (資料の temporal upscaling の第一段階。1/16 部分更新は次段)。
		HistoryTexture& history{ viewHistory }; // view 状態(ViewportId 対応。RenderViewState)が所有
		if (debugMode != 0)
		{
			history.Invalidate(); // デバッグ表示を履歴に混ぜない(毎フレーム無効化)
		}

		rhi::TextureDesc historyDesc{};
		historyDesc.width = width;
		historyDesc.height = height;
		historyDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		historyDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const HistoryTextureHandles hist{ history.Import(graph, historyDesc, view.FrameIndex()) };

		struct CloudResolvePassData
		{
			RGTextureSRV scattering{};
			RGTextureSRV distance{};
			RGTextureSRV prev{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<CloudResolvePassData>(
			u8"CloudTemporalResolve",
			[&](ComputePassBuilder& builder, CloudResolvePassData& passData)
			{
				passData.scattering = builder.Read(graph.CreateSRV(scattering));
				passData.distance = builder.Read(graph.CreateSRV(cloudDistance));
				if (hist.valid)
				{
					passData.prev = builder.Read(graph.CreateSRV(hist.prev));
				}
				passData.output = builder.Write(graph.CreateUAV(hist.cur));
			},
			[device = &_device, pipeline = _temporalResolvePipeline, width, height,
				historyValid = hist.valid, blend = s.temporalBlend, km,
				viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& registry, const CloudResolvePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudTemporalConstantsCB constants{};
				constants.currentIndex = registry.GetSrvIndex(passData.scattering);
				constants.distanceIndex = registry.GetSrvIndex(passData.distance);
				constants.historyIndex = historyValid
					? registry.GetSrvIndex(passData.prev)
					: rhi::InvalidBindlessIndex;
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.blendFactor = blend;
				constants.width = width;
				constants.height = height;
				constants.kmPerWorldUnit = km;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/prevViewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		// ---- 3) 合成: 蓄積結果を lit color へ premultiplied alpha でブレンドする。 ----
		struct CloudCompositePassData
		{
			RGTextureSRV resolved{};
			RGTextureHandle output{};
		};
		const CloudCompositePassData& compositePass{ graph.AddRasterPass<CloudCompositePassData>(
			u8"CloudComposite",
			[&](RasterPassBuilder& builder, CloudCompositePassData& passData)
			{
				passData.resolved = builder.Read(graph.CreateSRV(hist.cur));
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _compositePipeline](
				const RenderGraphRegistry& registry, const CloudCompositePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gCloudTemporalConstantsCB constants{};
				constants.resolvedIndex = registry.GetSrvIndex(passData.resolved);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return compositePass.output;
	}
}
