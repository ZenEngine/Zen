#include "AutoExposurePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理 EV100 → 計測空間シフト)
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(両エントリで共有。レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/AutoExposure.CsAutoExposureHistogram.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// AutoExposure.slang の kHistogramBins と一致させること。
		constexpr uint32_t kHistogramBins{ 64 };

		/**
		* GPU 常駐バッファをゼロで埋める。既定プールは CREATE_NOT_ZEROED(DeviceD3D12: 中身は
		* 使う前に埋める契約)なので、「中身を読んで初期化済みか判定する」バッファは必ずここを通す。
		*/
		void ZeroFillBuffer(rhi::Device& device, const rhi::BufferHandle buffer, const uint64_t sizeInBytes)
		{
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = sizeInBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
				.debugName = u8"AutoExposureZeroInit" }) };
			std::memset(device.GetMappedAddress(staging), 0, static_cast<size_t>(sizeInBytes));
			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(buffer, 0, staging, 0, sizeInBytes);
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			device.DestroyBuffer(staging);
		}

		// 共有パス定数を設定値から充填する(パスごとにリソースインデックスだけ上書きする)。
		// 設定は物理単位(cd/m²・EV100)、シェーダが見るシーンカラーはプリ露出済みなので、
		// 輝度基準の値は log2(kLightPreExposure) ≈ -16 EV のシフトで計測空間へ変換する。
		// これを忘れると、クランプ/計測レンジが実際より 16 EV 明るい側に張り付き
		// 屋内〜夜間が常時アンダー(黒潰れ)になる(2026-08-10 修正)。幅(range)はシフト不変。
		void FillConstants(shadergen::gAutoExposureConstantsCB& constants,
			const AutoExposureSettings& settings, uint32_t width, uint32_t height, float deltaTime,
			uint32_t resetAdaptation)
		{
			constants.resetAdaptation = resetAdaptation;
			const float preExposureEv{ std::log2(kLightPreExposure) };
			constants.width = width;
			constants.height = height;
			constants.middleGray = settings.middleGray;
			constants.minLogLuminance = settings.minLogLuminance + preExposureEv;
			constants.inverseLogLuminanceRange = 1.0f / settings.logLuminanceRange;
			constants.logLuminanceRange = settings.logLuminanceRange;
			constants.deltaTime = deltaTime;
			constants.speedUp = settings.speedUp;
			constants.speedDown = settings.speedDown;
			constants.exposureCompensation = settings.exposureCompensation;
			constants.lowPercentile = settings.lowPercentile;
			constants.highPercentile = settings.highPercentile;
			constants.minEv100 = PhysicalEv100ToMeasurement(settings.minEv100);
			constants.maxEv100 = PhysicalEv100ToMeasurement(settings.maxEv100);
		}
	}

	AutoExposurePass::AutoExposurePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.AutoExposure", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_histogramPipeline = makeComputePipeline("CsAutoExposureHistogram", u8"AutoExposureHistogramPipeline");
		_reducePipeline = makeComputePipeline("CsAutoExposureReduce", u8"AutoExposureReducePipeline");

		// ヒストグラム(uint × 64)。縮約 CS が読み取り後にゼロクリアする。初回フレームは縮約が
		// 未初期化ヒープを消費してマーカーごと不正 EV を確定させ得る(placed/NOT_ZEROED だとゴミ)
		// ので、生成時に一度ゼロクリアしておく。
		rhi::BufferDesc histogramDesc{};
		histogramDesc.sizeInBytes = kHistogramBins * sizeof(uint32_t);
		histogramDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource
			| rhi::BufferUsage::CopyDst;
		histogramDesc.memory = rhi::MemoryAccess::GpuOnly;
		histogramDesc.debugName = u8"AutoExposureHistogram";
		_histogram = device.CreateBuffer(histogramDesc);
		ZeroFillBuffer(device, _histogram, histogramDesc.sizeInBytes);
	}

	AutoExposurePass::~AutoExposurePass()
	{
		if (_histogram.IsValid()) { _device.DestroyBuffer(_histogram); }
	}

	RGBufferHandle AutoExposurePass::AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		RenderViewState::AutoExposureState& viewState)
	{
		return AddPasses(graph, sceneColorHdr, viewState, _settings);
	}

	RGBufferHandle AutoExposurePass::AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		RenderViewState::AutoExposureState& viewState, const AutoExposureSettings& settings)
	{
		// 測光範囲 = 入力テクスチャそのもの。呼び手の持つ寸法は使わない(アップスケール時に
		// 出力解像度のテクスチャへ内部解像度の寸法が渡り、左上の一部しか測らない事故を防ぐ)。
		const rhi::TextureDesc& sceneColorDesc{ graph.GetTextureDesc(sceneColorHdr) };
		const uint32_t width{ sceneColorDesc.width };
		const uint32_t height{ sceneColorDesc.height };
		// 露出状態({ exposure, ev100, magic })は view 状態が所有(遅延生成。desc の知識はこのパス)。
		// magic が一致するまで消費側はマニュアル露出へフォールバック。
		if (!viewState.exposure.IsValid())
		{
			rhi::BufferDesc exposureDesc{};
			exposureDesc.sizeInBytes = 12;
			exposureDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			exposureDesc.memory = rhi::MemoryAccess::GpuOnly;
			exposureDesc.debugName = u8"AutoExposureState";
			viewState.exposure = _device.CreateBuffer(exposureDesc);
			// magic を「初期化済みか」の判定に使うので、中身は既知の 0 から始める(NOT_ZEROED 対策)。
			ZeroFillBuffer(_device, viewState.exposure, exposureDesc.sizeInBytes);
			viewState.resetAdaptation = true;
			viewState.lastTime = std::chrono::steady_clock::now();
		}
		// リセット要求(初回 / カメラカット)の消費は 1 フレームだけ。
		const uint32_t resetAdaptation{ viewState.resetAdaptation ? 1u : 0u };
		viewState.resetAdaptation = false;

		// フレーム間隔(適応速度用)。パイプラインは dt を受け取らないためここで計測する。
		// **置換ではなくクランプ**にする: 旧実装は 0.25 秒超を 1/60 に化かしていたため、
		// 250ms で 52.8% / 251ms で 4.9%(speedUp 3)と 1ms の差で追従率が飛んでいた。
		// クランプなら長い停止でも 1 フレームの進み幅が有界(0.1 秒 = 最大 25.9%)で不連続がない。
		constexpr float kMaxAdaptationStepSeconds{ 0.1f };
		const auto now{ std::chrono::steady_clock::now() };
		float deltaTime{ std::chrono::duration<float>(now - viewState.lastTime).count() };
		viewState.lastTime = now;
		deltaTime = std::clamp(deltaTime, 0.0f, kMaxAdaptationStepSeconds);

		// 永続バッファを import。ヒストグラムは UAV のまま(集計 → 縮約でゼロクリアの往復のみ)。
		// 露出状態は最終 SrvPixel(Tonemap が読む)。
		const RGBufferHandle histogram{ graph.ImportBuffer(u8"AutoExposureHistogram", _histogram,
			_device.GetBufferDesc(_histogram), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
		const RGBufferHandle exposureState{ graph.ImportBuffer(u8"AutoExposureState", viewState.exposure,
			_device.GetBufferDesc(viewState.exposure), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- パス 1: log2 輝度ヒストグラム集計(16x16 タイル、groupshared 経由)。 ----
		struct HistogramPassData
		{
			RGTextureSRV sceneColor{};
			RGBufferWriteAccess histogram{};
		};
		[[maybe_unused]] const HistogramPassData& histogramPass{ graph.AddComputePass<HistogramPassData>(
			u8"AutoExposureHistogram",
			[&](ComputePassBuilder& builder, HistogramPassData& passData)
			{
				passData.sceneColor = builder.Read(graph.CreateSRV(sceneColorHdr));
				passData.histogram = builder.ReadWrite(histogram, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _histogramPipeline, settings, width, height, deltaTime, resetAdaptation](
				const RenderGraphRegistry& registry, const HistogramPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime, resetAdaptation);
				constants.sceneColorIndex = registry.GetSrvIndex(passData.sceneColor);
				constants.histogramUavIndex = registry.GetUavIndex(passData.histogram);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			}) };

		// ---- パス 2: 縮約 + EV100 化 + 時間適応(単一グループ)。 ----
		struct ReducePassData
		{
			RGBufferWriteAccess histogram{};
			RGBufferWriteAccess exposureState{};
		};
		[[maybe_unused]] const ReducePassData& reducePass{ graph.AddComputePass<ReducePassData>(
			u8"AutoExposureReduce",
			[&](ComputePassBuilder& builder, ReducePassData& passData)
			{
				passData.histogram = builder.ReadWrite(histogram, rhi::PipelineAccess::UavCompute);
				passData.exposureState = builder.Write(exposureState, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reducePipeline, settings, width, height, deltaTime, resetAdaptation](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime, resetAdaptation);
				constants.histogramUavIndex = registry.GetUavIndex(passData.histogram);
				constants.exposureUavIndex = registry.GetUavIndex(passData.exposureState);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		return exposureState;
	}
}
