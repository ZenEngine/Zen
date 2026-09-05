#include "AutoExposurePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/LightUnits.h> // kLightPreExposure(物理 EV100 → 計測空間シフト)
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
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

		// 共有パス定数を設定値から充填する(パスごとにリソースインデックスだけ上書きする)。
		// 設定は物理単位(cd/m²・EV100)、シェーダが見るシーンカラーはプリ露出済みなので、
		// 輝度基準の値は log2(kLightPreExposure) ≈ -16 EV のシフトで計測空間へ変換する。
		// これを忘れると、クランプ/計測レンジが実際より 16 EV 明るい側に張り付き
		// 屋内〜夜間が常時アンダー(黒潰れ)になる(2026-08-10 修正)。幅(range)はシフト不変。
		void FillConstants(shadergen::gAutoExposureConstantsCB& constants,
			const AutoExposureSettings& settings, uint32_t width, uint32_t height, float deltaTime)
		{
			const float preExposureEv{ std::log2(kLightPreExposure) };
			constants.width = width;
			constants.height = height;
			constants.minLogLuminance = settings.minLogLuminance + preExposureEv;
			constants.inverseLogLuminanceRange = 1.0f / settings.logLuminanceRange;
			constants.logLuminanceRange = settings.logLuminanceRange;
			constants.deltaTime = deltaTime;
			constants.speedUp = settings.speedUp;
			constants.speedDown = settings.speedDown;
			constants.exposureCompensation = settings.exposureCompensation;
			constants.lowPercentile = settings.lowPercentile;
			constants.highPercentile = settings.highPercentile;
			constants.minEv100 = settings.minEv100 + preExposureEv;
			constants.maxEv100 = settings.maxEv100 + preExposureEv;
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
		{
			const rhi::BufferHandle staging{ device.CreateBuffer({ .sizeInBytes = histogramDesc.sizeInBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
				.debugName = u8"AutoExposureHistogramInit" }) };
			std::memset(device.GetMappedAddress(staging), 0, histogramDesc.sizeInBytes);
			rhi::CommandContext* context{ device.AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(_histogram, 0, staging, 0, histogramDesc.sizeInBytes);
			rhi::CommandContext* contexts[]{ context };
			device.WaitCpu(device.GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			device.DestroyBuffer(staging);
		}
	}

	AutoExposurePass::~AutoExposurePass()
	{
		if (_histogram.IsValid()) { _device.DestroyBuffer(_histogram); }
	}

	RGBufferHandle AutoExposurePass::AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RenderViewState::AutoExposureState& viewState)
	{
		return AddPasses(graph, sceneColorHdr, width, height, viewState, _settings);
	}

	RGBufferHandle AutoExposurePass::AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RenderViewState::AutoExposureState& viewState, const AutoExposureSettings& settings)
	{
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
			viewState.lastTime = std::chrono::steady_clock::now();
		}

		// フレーム間隔(適応速度用)。パイプラインは dt を受け取らないためここで計測する。
		// ブレークポイント等の長い停止で適応が一気に飛ばないよう上限を入れる。
		const auto now{ std::chrono::steady_clock::now() };
		float deltaTime{ std::chrono::duration<float>(now - viewState.lastTime).count() };
		viewState.lastTime = now;
		if (deltaTime <= 0.0f || deltaTime > 0.25f)
		{
			deltaTime = 1.0f / 60.0f;
		}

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
			[device = &_device, pipeline = _histogramPipeline, settings, width, height, deltaTime](
				const RenderGraphRegistry& registry, const HistogramPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime);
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
			[device = &_device, pipeline = _reducePipeline, settings, width, height, deltaTime](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime);
				constants.histogramUavIndex = registry.GetUavIndex(passData.histogram);
				constants.exposureUavIndex = registry.GetUavIndex(passData.exposureState);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		return exposureState;
	}
}
