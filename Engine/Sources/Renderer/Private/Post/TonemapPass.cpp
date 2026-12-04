#include "TonemapPass.h"
#include "Aces2OutputTransform.h"
#include "UcsToneMapping.h"
#include <ZnRenderer/PostProcess/LocalExposureMath.h> // kTilePixels(uv → タイル座標の倍率)
#include <ZnRenderer/PostProcess/ColorGradeMath.h>
#include <ZnRenderer/PostProcess/OutputDitherMath.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Tonemap.PsTonemap.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// トーンマップ演算子の強制(開発用の A/B。ロックフリー読みで毎フレーム参照)。演算子そのものは場面の見た目の値で、
	// ポストプロセスの設定(TonemapParams。既定 ACES 2.0)が持つ。0 = 設定に従う。
	// 2=ACES 2.0(フル出力変換。mid-gray 0.18 → 表示 10%)。1=GT。
	// 3=UCS(SDR と HDR で中間調の絶対輝度を揃える。mid-gray 0.18 → 18 nits。Docs/Design/HdrOutput.md §4)。
	static CVarInt GCVarTonemap(u8"r.Tonemap", 0,
		u8"トーンマップ演算子の強制(開発用): 0=ポストプロセスの設定(Tonemap)に従う 1=GT(Uchimura) 2=ACES 2.0 3=UCS(SDR/HDR で中間調を揃える)");
	// 3D LUT(Docs/Design/HdrOutput.md §13): 演算子 + 符号化を毎フレーム CS で size³ の LUT に焼き、画素は log2 のシェーパーで 1 回サンプルする。
	// 既定 0 = 従来どおり画素ごとに演算子を評価(2026-11-09 時点。精度と GPU の計測の後に既定化を判断)。
	// 格子の精度(CPU 参照との 8 bit の最大差。TonemapPassGpuTest): 33³ = 12/255・49³ = 5/255・65³ = 1/255 → 使うなら 65。
	static CVarInt GCVarTonemapLut(u8"r.Tonemap.Lut", 0,
		u8"トーンマップの 3D LUT: 0=使わない(既定。画素ごとに演算子を評価) 17〜65=一辺のテクセル数(65 で画素ごとの評価と ±1/255。33 は 12/255 ずれる)。毎フレーム焼き直す");

	namespace
	{
		/** このフレームの演算子(シェーダの定数の値)。CVar の強制(1〜3)が設定より優先。範囲外の強制は無視して設定に従う。 */
		[[nodiscard]] uint32_t ResolveTonemapOperator(const TonemapLook& look)
		{
			const int32_t forced{ GCVarTonemap.Get() };
			if (forced >= static_cast<int32_t>(TonemapOperator::Gt) && forced <= static_cast<int32_t>(TonemapOperator::Ucs))
			{
				return static_cast<uint32_t>(forced);
			}
			return static_cast<uint32_t>(look.tonemap.Sanitized().tonemapOperator);
		}

		[[nodiscard]] uint32_t ResolveTonemapLutSize()
		{
			const int32_t value{ GCVarTonemapLut.Get() };
			return value <= 0 ? 0u : static_cast<uint32_t>(std::clamp(value, 17, 65));
		}
	}

	namespace
	{
		// ACES 2.0 パラメータ(~12KB)を GPU へ置く(Upload 常駐・raw SRV。staging コピー不要)。
#include "BlueNoise64.inl" // kBlueNoise64(生成物。gen_blue_noise.py)

		[[nodiscard]] rhi::BufferHandle CreateBlueNoiseBuffer(rhi::Device& device)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeof(kBlueNoise64);
			desc.usage = rhi::BufferUsage::ShaderResource;
			desc.memory = rhi::MemoryAccess::Upload;
			desc.debugName = u8"OutputDitherBlueNoise";
			const rhi::BufferHandle buffer{ device.CreateBuffer(desc) };
			std::memcpy(device.GetMappedAddress(buffer), kBlueNoise64, sizeof(kBlueNoise64));
			return buffer;
		}

		[[nodiscard]] rhi::BufferHandle CreateAcesParamsBuffer(rhi::Device& device, const aces2::Params& params, const char8_t* debugName)
		{
			rhi::BufferDesc acesDesc{};
			acesDesc.sizeInBytes = sizeof(aces2::Params);
			acesDesc.usage = rhi::BufferUsage::ShaderResource;
			acesDesc.memory = rhi::MemoryAccess::Upload;
			acesDesc.debugName = debugName;
			const rhi::BufferHandle buffer{ device.CreateBuffer(acesDesc) };
			std::memcpy(device.GetMappedAddress(buffer), &params, sizeof(aces2::Params));
			return buffer;
		}

		// HDR 用 ACES パラメータの CPU 側キャッシュ(ピーク nits 単位)。パイプラインは viewport ごとで、同じ窓の
		// viewport は同じピークを使うので、表の探索(数 ms)はピークにつき 1 回にする。描画スレッドから呼ばれる。
		[[nodiscard]] std::shared_ptr<const aces2::Params> AcquireHdrAcesParams(const float peakNits)
		{
			struct Entry
			{
				float peakNits{};
				std::shared_ptr<const aces2::Params> params{};
			};
			static std::mutex mutex{};
			static Entry entries[4]{};
			static uint32_t next{ 0 };
			const std::lock_guard lock{ mutex };
			for (const Entry& entry : entries)
			{
				if (entry.params != nullptr && entry.peakNits == peakNits)
				{
					return entry.params;
				}
			}
			auto built{ std::make_shared<aces2::Params>() };
			aces2::BuildParams(*built, peakNits);
			entries[next] = Entry{ peakNits, built };
			next = (next + 1) % 4;
			return built;
		}

		[[nodiscard]] rhi::GraphicsPipelineDesc MakeTonemapPipelineDesc(ShaderLibrary& shaders, const char* entry,
			const rhi::TextureFormat format, const char8_t* debugName)
		{
			// フルスクリーンのトーンマップ PSO。深度・ブレンド無しの単純な変換。
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("ZnShaders.PostProcess.Tonemap", "VsTonemap");
			desc.pixelShader = shaders.GetBytecode("ZnShaders.PostProcess.Tonemap", entry);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = format;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = debugName;
			return desc;
		}

		void CopyUcsParams(shadergen::gTonemapConstantsCB& constants, const ucstonemap::Params& params)
		{
			static_assert(sizeof(constants.ucs) == sizeof(ucstonemap::Params), "UcsTonemapParams のミラーがずれている");
			std::memcpy(&constants.ucs, &params, sizeof(ucstonemap::Params));
		}

		struct TonemapPassData
		{
			RGTextureSRV sceneColor{};
			RGBufferReadAccess autoExposure{};
			RGBufferReadAccess localExposureGrid{};
			RGTextureSRV lut{};
			RGTextureSRV bloom{};
			RGTextureHandle output{};
		};

		// 焼きに効く定数のハッシュ(FNV-1a)。演算子・ピーク・ACES の表(SRV の index = SDR は不変・HDR はピークで作り直す)・UCS の定数・一辺・SDR/HDR。
		[[nodiscard]] uint64_t TonemapLutKey(const shadergen::gTonemapConstantsCB& constants, const uint32_t lutSize, const bool hdrOutput)
		{
			uint64_t hash{ 1469598103934665603ull };
			const auto mix = [&hash](const void* data, const size_t bytes)
			{
				const uint8_t* p{ static_cast<const uint8_t*>(data) };
				for (size_t i = 0; i < bytes; ++i)
				{
					hash ^= p[i];
					hash *= 1099511628211ull;
				}
			};
			mix(&constants.tonemapOperator, sizeof(constants.tonemapOperator));
			mix(&constants.hdrPeak, sizeof(constants.hdrPeak));
			mix(&constants.acesParamsIndex, sizeof(constants.acesParamsIndex));
			mix(&constants.ucs, sizeof(constants.ucs));
			mix(&lutSize, sizeof(lutSize));
			const uint32_t hdr{ hdrOutput ? 1u : 0u };
			mix(&hdr, sizeof(hdr));
			return hash;
		}

		/**
		* 3D LUT(r.Tonemap.Lut > 0)。永続の size³ RGBA16F(cache)を graph へ import し、焼きに効く定数が前回と違うフレームだけ CsTonemapLutBake で
		* 演算子 + 符号化を書き直す(同じなら読むだけ = 焼きの 0.035 ms を払わない)。定数は PS と同じ。戻り = LUT のハンドル(size 0 なら無効)。
		*/
		[[nodiscard]] RGTextureHandle RecordTonemapLutBake(RenderGraph& graph, rhi::Device& device, const rhi::PipelineHandle pipeline,
			const uint32_t lutSize, const bool hdrOutput, const shadergen::gTonemapConstantsCB& baseConstants, TonemapPass::LutCache& cache)
		{
			if (lutSize == 0 || !pipeline.IsValid())
			{
				return RGTextureHandle{};
			}
			if (!cache.texture.IsValid() || cache.size != lutSize)
			{
				if (cache.texture.IsValid())
				{
					device.DestroyTexture(cache.texture); // 破棄は RHI が GPU 完了まで遅らせる
				}
				rhi::TextureCreateDesc lutDesc{};
				lutDesc.width = lutSize;
				lutDesc.height = lutSize;
				lutDesc.depthOrArraySize = static_cast<uint16_t>(lutSize);
				lutDesc.dimension = rhi::TextureDimension::Texture3D;
				lutDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
				lutDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				lutDesc.debugName = hdrOutput ? u8"TonemapLutHdr" : u8"TonemapLut";
				cache.texture = device.CreateTexture(lutDesc);
				cache.size = lutSize;
				cache.baked = false;
			}
			const uint64_t key{ TonemapLutKey(baseConstants, lutSize, hdrOutput) };
			const bool bake{ !cache.baked || cache.key != key };
			constexpr rhi::PipelineAccess kSteady{ rhi::PipelineAccess::SrvPixel };
			const RGTextureHandle lut{ graph.ImportTexture(hdrOutput ? u8"TonemapLutHdr" : u8"TonemapLut", cache.texture, device.GetTextureDesc(cache.texture),
				cache.baked ? kSteady : rhi::PipelineAccess::Undefined, kSteady) };
			if (!bake)
			{
				return lut;
			}
			cache.key = key;
			cache.baked = true;
			struct BakeData
			{
				RGTextureUAV lut{};
			};
			(void)graph.AddComputePass<BakeData>(
				u8"TonemapLutBake",
				[&](ComputePassBuilder& builder, BakeData& data)
				{
					data.lut = builder.Write(graph.CreateUAV(lut));
				},
				[device = &device, pipeline, baseConstants, lutSize, hdrOutput](
					const RenderGraphRegistry& registry, const BakeData& data, rhi::CommandContext& commandContext)
				{
					shadergen::gTonemapConstantsCB constants{ baseConstants };
					constants.lut.srv = rhi::InvalidBindlessIndex;
					constants.bloom.srv = rhi::InvalidBindlessIndex; // 焼きはシーンを読まない
					constants.lut.uav = registry.GetUavIndex(data.lut);
					constants.lut.size = lutSize;
					constants.lut.hdrOutput = hdrOutput ? 1u : 0u;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					const uint32_t groups{ (lutSize + 7) / 8 };
					commandContext.Dispatch(groups, groups, lutSize);
				});
			return lut;
		}

		/** ローカル露出の適用パラメータ(grid の SRV 以外)。localExposure が無効なら「掛けない」。 */
		void FillLocalExposure(shadergen::gTonemapConstantsCB& constants, const FrameLocalExposure* const localExposure)
		{
			constants.localExposure = {};
			constants.localExposure.gridSrv = rhi::InvalidBindlessIndex;
			if (localExposure == nullptr || !localExposure->IsValid())
			{
				return;
			}
			constants.localExposure.gridWidth = localExposure->gridWidth;
			constants.localExposure.gridHeight = localExposure->gridHeight;
			constants.localExposure.strength = localExposure->strength;
			constants.localExposure.shadowContrast = localExposure->shadowContrast;
			constants.localExposure.highlightContrast = localExposure->highlightContrast;
			constants.localExposure.maxBrightenEV = localExposure->maxBrightenEV;
			constants.localExposure.maxDarkenEV = localExposure->maxDarkenEV;
			constants.localExposure.softMix = localExposure->softMix;
			constants.localExposure.tilesPerUvX = static_cast<float>(localExposure->sourceWidth) / static_cast<float>(localexposure::kTilePixels);
			constants.localExposure.tilesPerUvY = static_cast<float>(localExposure->sourceHeight) / static_cast<float>(localexposure::kTilePixels);
			constants.localExposure.middleGray = localExposure->middleGray;
			constants.localExposure.compensationEV = localExposure->compensationEV;
			constants.localExposure.debugMode = localExposure->debugMode;
		}

		/** グレード・ビネット・色収差の定数(Docs/Design/ColorGrading.md)。Params は Sanitized してから使う。 */
		void FillLook(shadergen::gTonemapConstantsCB& constants, const TonemapLook& look, const uint32_t width, const uint32_t height)
		{
			const colorgrade::ColorGradeGpuConstants grade{ colorgrade::MakeGpuConstants(look.grading) };
			static_assert(sizeof(constants.grade) == sizeof(grade), "ColorGradeConstants のミラーがずれている");
			std::memcpy(&constants.grade, &grade, sizeof(grade));
			const VignetteParams vignette{ look.vignette.Sanitized() };
			const ChromaticAberrationParams chromatic{ look.chromaticAberration.Sanitized() };
			constants.lens = {};
			constants.lens.vignetteIntensity = vignette.intensity;
			constants.lens.vignetteSize = vignette.size;
			constants.lens.vignetteFeather = vignette.feather;
			constants.lens.vignetteRoundness = vignette.roundness;
			constants.lens.chromaticIntensity = chromatic.intensity;
			constants.lens.chromaticStart = chromatic.startOffset;
			constants.lens.aspect = height > 0 ? static_cast<float>(width) / static_cast<float>(height) : 1.0f;
		}

		// 両エントリ共通のパス記録。constants の sceneColor / exposure / ローカル露出のグリッド / Bloom 以外は呼び出し側が詰める。
		[[nodiscard]] RGTextureHandle RecordTonemapPass(RenderGraph& graph, rhi::Device& device, const rhi::PipelineHandle pipeline,
			const char8_t* passName, const RGTextureHandle sceneColorHdr, const RGTextureHandle output, const RGBufferHandle autoExposureState,
			const RGBufferHandle localExposureGrid, const FrameBloom& bloom, const shadergen::gTonemapConstantsCB& baseConstants,
			const RGTextureHandle lut = RGTextureHandle{}, const uint32_t lutSize = 0)
		{
			const TonemapPassData& pass{ graph.AddRasterPass<TonemapPassData>(
				passName,
				[&](RasterPassBuilder& builder, TonemapPassData& passData)
				{
					passData.sceneColor = builder.Read(graph.CreateSRV(sceneColorHdr));
					if (lut.IsValid())
					{
						passData.lut = builder.Read(graph.CreateSRV(lut)); // CS が書いた LUT(UAV → SRV のバリアは依存宣言から)
					}
					if (autoExposureState.IsValid())
					{
						// 自動露出の縮約 CS の出力を読む(依存宣言で UAV 書き → SRV 読みのバリアが引かれる)。
						passData.autoExposure = builder.Read(autoExposureState, rhi::PipelineAccess::SrvPixel);
					}
					if (localExposureGrid.IsValid())
					{
						// ローカル露出の平滑化 CS の出力を読む(同上)。
						passData.localExposureGrid = builder.Read(localExposureGrid, rhi::PipelineAccess::SrvPixel);
					}
					if (bloom.IsValid())
					{
						// Bloom のピラミッドの最上段(半解像度)。合成はシェーダがシーンを読むときに行う。
						passData.bloom = builder.Read(graph.CreateSRV(bloom.texture, RGTextureSubresourceRange::Mip(0)));
					}
					passData.output = builder.UseColorTarget(graph.CreateRTV(output), rhi::RenderTargetAction::Clear_Store);
				},
				[device = &device, pipeline, baseConstants, lutSize, bloomStrength = bloom.strength](
					const RenderGraphRegistry& registry, const TonemapPassData& passData, rhi::CommandContext& commandContext)
				{
					// パス定数(b2)。Tonemap.slang の TonemapPassConstants の生成ミラー。
					shadergen::gTonemapConstantsCB constants{ baseConstants };
					constants.sceneColorIndex = registry.GetSrvIndex(passData.sceneColor);
					constants.lut.srv = passData.lut.IsValid() ? registry.GetSrvIndex(passData.lut) : rhi::InvalidBindlessIndex;
					constants.lut.uav = rhi::InvalidBindlessIndex;
					constants.lut.size = lutSize;
					constants.bloom.srv = passData.bloom.IsValid() ? registry.GetSrvIndex(passData.bloom) : rhi::InvalidBindlessIndex;
					constants.bloom.strength = bloomStrength;
					constants.exposureBufferIndex = passData.autoExposure.IsValid()
						? registry.GetSrvIndex(passData.autoExposure)
						: rhi::InvalidBindlessIndex;
					constants.localExposure.gridSrv = passData.localExposureGrid.IsValid()
						? registry.GetSrvIndex(passData.localExposureGrid)
						: rhi::InvalidBindlessIndex;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
				}) };
			return pass.output;
		}
	}

	TonemapPass::TonemapPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		_pipeline = CreateLdrPipelines(psoCache, MakeTonemapPipelineDesc(shaders, "PsTonemap",
			rhi::TextureFormat::B8G8R8A8_Unorm, u8"TonemapPipeline"));
		_hdrPipeline = psoCache.GetOrCreate(MakeTonemapPipelineDesc(shaders, "PsTonemapHdr",
			rhi::TextureFormat::R16G16B16A16_Float, u8"TonemapHdrPipeline"));
		{
			rhi::ComputePipelineDesc lutDesc{};
			lutDesc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.Tonemap", "CsTonemapLutBake");
			lutDesc.debugName = u8"TonemapLutBakePipeline";
			_lutBakePipeline = psoCache.GetOrCreate(lutDesc);
		}

		// ACES 2.0 パラメータ + 色相表(SDR 100 nits / Rec.709)。表の探索は数 ms(Debug ~10ms)で、パイプラインは
		// viewport ごと(プレビュー窓/サムネイルで生成・破棄を繰り返す)なので CPU 側の表はプロセスで
		// 一度だけ作って共有する(GPU バッファはデバイス寿命の都合で per-pass)。
		static const aces2::Params params{ []
		{
			aces2::Params built{}; // ~12KB。静的記憶域へ 1 回だけ(ヒープ無し)
			aces2::BuildParams(built);
			return built;
		}() };
		_acesParams = CreateAcesParamsBuffer(device, params, u8"Aces2OutputTransformParams");
		_blueNoise = CreateBlueNoiseBuffer(device);
	}

	TonemapPass::~TonemapPass()
	{
		if (_acesParams.IsValid()) { _device.DestroyBuffer(_acesParams); }
		if (_acesHdrParams.IsValid()) { _device.DestroyBuffer(_acesHdrParams); }
		if (_blueNoise.IsValid()) { _device.DestroyBuffer(_blueNoise); }
		if (_lutSdr.texture.IsValid()) { _device.DestroyTexture(_lutSdr.texture); }
		if (_lutHdr.texture.IsValid()) { _device.DestroyTexture(_lutHdr.texture); }
	}

	RGTextureHandle TonemapPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RGBufferHandle autoExposureState, const float manualExposure, const float screenFade,
		const FrameLocalExposure* const localExposure, const TonemapLook& look, const rhi::TextureFormat ldrFormat,
		const OutputDitherSettings& dither, const FrameBloom& bloom)
	{
		// LDR 出力(8 bit = B8G8R8A8 / 10 bit = R10G10B10A2。UiRenderer の合成はこれをバックバッファへ 1:1 で写す)。
		rhi::TextureDesc ldrDesc{};
		ldrDesc.width = width;
		ldrDesc.height = height;
		ldrDesc.format = ldrFormat == rhi::TextureFormat::R10G10B10A2_Unorm ? ldrFormat : rhi::TextureFormat::B8G8R8A8_Unorm;
		ldrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle tonemappedColor{ graph.CreateTexture(u8"TonemappedColor", ldrDesc) };

		static const ucstonemap::Params sdrUcs{ ucstonemap::MakeSdrParams() };
		shadergen::gTonemapConstantsCB constants{};
		constants.exposure = manualExposure;
		constants.tonemapOperator = ResolveTonemapOperator(look);
		constants.acesParamsIndex = _device.GetSrvIndex(_acesParams);
		constants.screenFade = screenFade;
		constants.hdrPeak = 1.0f;
		CopyUcsParams(constants, sdrUcs);
		FillLocalExposure(constants, localExposure);
		FillLook(constants, look, width, height);
		// 出力のディザ(HdrOutput.md §12)。1 段 = 描く先の形式の段。模様のずらしはフレーム番号だけから(同じフレームは同じ画)。
		constants.dither.noiseIndex = dither.enabled ? _device.GetSrvIndex(_blueNoise) : rhi::InvalidBindlessIndex;
		constants.dither.levels = dither.enabled ? LdrOutputLevels(ldrDesc.format) : 0.0f;
		const outputdither::Offset ditherOffset{ outputdither::FrameOffset(dither.frameIndex, dither.animate) };
		constants.dither.offsetX = ditherOffset.x;
		constants.dither.offsetY = ditherOffset.y;
		constants.lut.srv = rhi::InvalidBindlessIndex;
		constants.lut.uav = rhi::InvalidBindlessIndex;
		const uint32_t lutSize{ ResolveTonemapLutSize() };
		const RGTextureHandle lut{ RecordTonemapLutBake(graph, _device, _lutBakePipeline, lutSize, /*hdrOutput*/ false, constants, _lutSdr) };
		return RecordTonemapPass(graph, _device, _pipeline.For(ldrDesc.format), u8"Tonemap", sceneColorHdr, tonemappedColor, autoExposureState,
			localExposure != nullptr ? localExposure->grid : RGBufferHandle{}, bloom, constants, lut, lutSize);
	}

	RGTextureHandle TonemapPass::AddPassHdr(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RGBufferHandle autoExposureState, const float manualExposure, const float screenFade,
		const float peakNits, const FrameLocalExposure* const localExposure, const TonemapLook& look, const FrameBloom& bloom)
	{
		// ピークは UCS の受け付け範囲に揃える(全演算子で同じ到達点)。1 nit 単位に丸めて ACES 表の作り直しを抑える。
		const float peak{ std::round(std::clamp(peakNits, ucstonemap::kMinHdrPeakNits, ucstonemap::kMaxHdrPeakNits)) };
		if (!_acesHdrParams.IsValid() || _acesHdrPeakNits != peak)
		{
			if (_acesHdrParams.IsValid())
			{
				_device.DestroyBuffer(_acesHdrParams); // 破棄は RHI が GPU 完了まで遅らせる
			}
			_acesHdrParams = CreateAcesParamsBuffer(_device, *AcquireHdrAcesParams(peak), u8"Aces2OutputTransformParamsHdr");
			_acesHdrPeakNits = peak;
		}

		rhi::TextureDesc hdrDesc{};
		hdrDesc.width = width;
		hdrDesc.height = height;
		hdrDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		hdrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle hdrColor{ graph.CreateTexture(u8"HdrOutputColor", hdrDesc) };

		shadergen::gTonemapConstantsCB constants{};
		constants.exposure = manualExposure;
		constants.tonemapOperator = ResolveTonemapOperator(look);
		constants.acesParamsIndex = _device.GetSrvIndex(_acesHdrParams);
		constants.screenFade = screenFade;
		constants.hdrPeak = peak / 100.0f;
		CopyUcsParams(constants, ucstonemap::MakeHdrParams(peak));
		FillLocalExposure(constants, localExposure);
		FillLook(constants, look, width, height);
		constants.lut.srv = rhi::InvalidBindlessIndex;
		constants.lut.uav = rhi::InvalidBindlessIndex;
		const uint32_t lutSize{ ResolveTonemapLutSize() };
		const RGTextureHandle lut{ RecordTonemapLutBake(graph, _device, _lutBakePipeline, lutSize, /*hdrOutput*/ true, constants, _lutHdr) };
		return RecordTonemapPass(graph, _device, _hdrPipeline, u8"TonemapHdr", sceneColorHdr, hdrColor, autoExposureState,
			localExposure != nullptr ? localExposure->grid : RGBufferHandle{}, bloom, constants, lut, lutSize);
	}

	RGTextureHandle TonemapPass::AddTransparentOverlayLayer(RenderGraph& graph, const uint32_t width, const uint32_t height)
	{
		rhi::TextureDesc layerDesc{};
		layerDesc.width = width;
		layerDesc.height = height;
		layerDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		layerDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle layer{ graph.CreateTexture(u8"HdrOverlayLayer", layerDesc) };

		struct ClearData
		{
			RGTextureHandle output{};
		};
		const ClearData& cleared{ graph.AddRasterPass<ClearData>(
			u8"ClearHdrOverlayLayer",
			[&](RasterPassBuilder& builder, ClearData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(layer), rhi::RenderTargetAction::Clear_Store,
					LinearColor{ 0.0f, 0.0f, 0.0f, 0.0f });
			},
			[](const RenderGraphRegistry& /*registry*/, const ClearData& /*passData*/, rhi::CommandContext& /*commandContext*/)
			{
			}) };
		return cleared.output;
	}
}
