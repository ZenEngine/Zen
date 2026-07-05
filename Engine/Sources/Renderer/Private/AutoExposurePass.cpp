#include "AutoExposurePass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>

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
		void FillConstants(shadergen::gAutoExposureConstantsCB& constants,
			const AutoExposureSettings& settings, uint32_t width, uint32_t height, float deltaTime)
		{
			constants.width = width;
			constants.height = height;
			constants.minLogLuminance = settings.minLogLuminance;
			constants.inverseLogLuminanceRange = 1.0f / settings.logLuminanceRange;
			constants.logLuminanceRange = settings.logLuminanceRange;
			constants.deltaTime = deltaTime;
			constants.speedUp = settings.speedUp;
			constants.speedDown = settings.speedDown;
			constants.exposureCompensation = settings.exposureCompensation;
			constants.lowPercentile = settings.lowPercentile;
			constants.highPercentile = settings.highPercentile;
			constants.minEv100 = settings.minEv100;
			constants.maxEv100 = settings.maxEv100;
		}
	}

	AutoExposurePass::AutoExposurePass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.AutoExposure", entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_histogramPipeline = makeComputePipeline("CsAutoExposureHistogram", u8"AutoExposureHistogramPipeline");
		_reducePipeline = makeComputePipeline("CsAutoExposureReduce", u8"AutoExposureReducePipeline");

		// ヒストグラム(uint × 64)。縮約 CS が読み取り後にゼロクリアする(初回フレームだけは
		// 未初期化の可能性があるが、露出側のマーカー未設定 = スナップ動作なので実害はない)。
		rhi::BufferDesc histogramDesc{};
		histogramDesc.sizeInBytes = kHistogramBins * sizeof(uint32_t);
		histogramDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		histogramDesc.memory = rhi::MemoryAccess::GpuOnly;
		histogramDesc.debugName = u8"AutoExposureHistogram";
		_histogram = device.CreateBuffer(histogramDesc);

		// 露出状態({ exposure, ev100, magic })。magic が一致するまで消費側はマニュアル露出へフォールバック。
		rhi::BufferDesc exposureDesc{};
		exposureDesc.sizeInBytes = 12;
		exposureDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		exposureDesc.memory = rhi::MemoryAccess::GpuOnly;
		exposureDesc.debugName = u8"AutoExposureState";
		_exposureState = device.CreateBuffer(exposureDesc);

		_lastTime = std::chrono::steady_clock::now();
	}

	AutoExposurePass::~AutoExposurePass()
	{
		if (_exposureState.IsValid()) { _device.DestroyBuffer(_exposureState); }
		if (_histogram.IsValid()) { _device.DestroyBuffer(_histogram); }
		if (_reducePipeline.IsValid()) { _device.DestroyPipeline(_reducePipeline); }
		if (_histogramPipeline.IsValid()) { _device.DestroyPipeline(_histogramPipeline); }
	}

	RGBufferHandle AutoExposurePass::AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height)
	{
		// フレーム間隔(適応速度用)。パイプラインは dt を受け取らないためここで計測する。
		// ブレークポイント等の長い停止で適応が一気に飛ばないよう上限を入れる。
		const auto now{ std::chrono::steady_clock::now() };
		float deltaTime{ std::chrono::duration<float>(now - _lastTime).count() };
		_lastTime = now;
		if (deltaTime <= 0.0f || deltaTime > 0.25f)
		{
			deltaTime = 1.0f / 60.0f;
		}

		// 永続バッファを import。ヒストグラムは UAV のまま(集計 → 縮約でゼロクリアの往復のみ)。
		// 露出状態は最終 SrvPixel(Tonemap が読む)。
		const RGBufferHandle histogram{ graph.ImportBuffer(u8"AutoExposureHistogram", _histogram,
			_device.GetBufferDesc(_histogram), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
		const RGBufferHandle exposureState{ graph.ImportBuffer(u8"AutoExposureState", _exposureState,
			_device.GetBufferDesc(_exposureState), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// ---- パス 1: log2 輝度ヒストグラム集計(16x16 タイル、groupshared 経由)。 ----
		struct HistogramPassData
		{
			RGTextureHandle sceneColor{};
			RGBufferHandle histogram{};
		};
		const HistogramPassData& histogramPass{ graph.AddComputePass<HistogramPassData>(
			u8"AutoExposureHistogram",
			[&](RenderGraphBuilder& builder, HistogramPassData& passData)
			{
				passData.sceneColor = builder.Read(sceneColorHdr, rhi::PipelineAccess::SrvCompute);
				passData.histogram = builder.Write(histogram, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _histogramPipeline, settings = _settings, width, height, deltaTime](
				const RenderGraphRegistry& registry, const HistogramPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime);
				constants.sceneColorIndex = device->GetSrvIndex(registry.GetTexture(passData.sceneColor));
				constants.histogramUavIndex = device->GetUavIndex(registry.GetBuffer(passData.histogram));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			}) };

		// ---- パス 2: 縮約 + EV100 化 + 時間適応(単一グループ)。 ----
		struct ReducePassData
		{
			RGBufferHandle histogram{};
			RGBufferHandle exposureState{};
		};
		const ReducePassData& reducePass{ graph.AddComputePass<ReducePassData>(
			u8"AutoExposureReduce",
			[&](RenderGraphBuilder& builder, ReducePassData& passData)
			{
				passData.histogram = builder.Write(histogramPass.histogram, rhi::PipelineAccess::UavCompute);
				passData.exposureState = builder.Write(exposureState, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _reducePipeline, settings = _settings, width, height, deltaTime](
				const RenderGraphRegistry& registry, const ReducePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gAutoExposureConstantsCB constants{};
				FillConstants(constants, settings, width, height, deltaTime);
				constants.histogramUavIndex = device->GetUavIndex(registry.GetBuffer(passData.histogram));
				constants.exposureUavIndex = device->GetUavIndex(registry.GetBuffer(passData.exposureState));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		return reducePass.exposureState;
	}
}
