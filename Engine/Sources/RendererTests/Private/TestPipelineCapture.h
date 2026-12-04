#pragma once

#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/Rhi.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)

#include <cstdint>
#include <cstring>
#include <vector>

// RendererTests 共有: 実パイプライン(RenderPipeline::Render)を N フレーム回し、最後のフレームの最終色(トーンマップ後の
// BGRA8。10 bit の SDR 出力 = sdrBits 10 は ConvertRgb10A2ToBgra8 で 8 bit へ落とした値。生の値は raw)を読み戻す。露出は view のポストプロセス(このハーネスには解決役が無い)= 色を見るテストは postProcess に
// 手動露出のスナップショットを渡すこと(無いと露出が掛からず白飛びし、色相が白へ寄る)。
namespace zen::test
{
	struct PipelineCaptureDesc final
	{
		uint32_t width{ 64 };
		uint32_t height{ 64 };
		Matrix44f worldToView{ Matrix44f::Identity };
		Matrix44f viewToClip{ Matrix44f::Identity };
		Vector3f cameraWs{ 0.0f, 0.0f, 0.0f };
		uint32_t viewId{ 1 };
		const PostProcessSnapshot* postProcess{ nullptr };
		double timeSeconds{ -1.0 }; // 負 = フレーム番号 / 60(時間で動く)。0 以上 = 固定(比較する撮影同士で波を揃える)
		ViewMode viewMode{ ViewMode::Lit }; // view の表示モード(DebugView の分岐を撮るとき)
		uint8_t sdrBits{ 8 };              // SDR 表示の bit 数(DisplayOutput::sdrBits。10 = FinalColor が R10G10B10A2)
		bool showGrid{ false };            // 床グリッド(SceneOverlay のオーバーレイの PSO を通す)
		bool showViewAxes{ true };         // 軸ナビ(EditorHud。RenderViewSettings の既定と同じ)
		bool pathTracing{ false };         // パストレーサで描く(RenderViewSettings::pathTracing)
		bool showGiProbes{ false };        // GI プローブのデバッグ球(RenderViewSettings::showGiProbes)
	};

	/** 撮影結果(行詰め BGRA8)と平均。 */
	struct PipelineCapture final
	{
		std::vector<uint8_t> bgra{};
		std::vector<uint8_t> raw{};      // 読み戻したままの画素(行詰め・4 B/画素。format の並び)
		rhi::TextureFormat format{ rhi::TextureFormat::Undefined }; // 最終色の形式(B8G8R8A8 / R10G10B10A2)
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		bool localExposure{ false };     // 最後のフレームでローカル露出のグリッドが作られた(RenderPipelineDebugOutputs)

		[[nodiscard]] double MeanChannel(const uint32_t channel) const
		{
			double sum{ 0.0 };
			for (size_t i = channel; i < bgra.size(); i += 4) { sum += bgra[i]; }
			return bgra.empty() ? 0.0 : sum / static_cast<double>(bgra.size() / 4);
		}
		[[nodiscard]] double MeanR() const { return MeanChannel(2); }
		[[nodiscard]] double MeanG() const { return MeanChannel(1); }
		[[nodiscard]] double MeanB() const { return MeanChannel(0); }
		[[nodiscard]] double MeanRgb() const { return (MeanR() + MeanG() + MeanB()) / 3.0; }
	};

	/**
	* frames フレーム描いて最後を返す。frameCounter はフレーム番号の通し(履歴・ジッタの決定性のため呼び手が持つ)。
	* lastSnapshot(任意)= 最後のフレームのグラフのコンパイル結果(積まれたパスの名前を調べる用)。
	*/
	[[nodiscard]] inline PipelineCapture CapturePipelineFrames(RenderSystem& system, RenderScene& scene, RenderGraphResourcePool& pool,
		const PipelineCaptureDesc& desc, const uint32_t frames, uint64_t& frameCounter, RenderGraphDebugSnapshot* const lastSnapshot = nullptr)
	{
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
		rhi::Device& device{ system.GetDevice() };
		const uint32_t rowPitch{ (desc.width * 4 + 255) & ~255u };
		const uint32_t bytes{ rowPitch * desc.height };
		rhi::TextureFormat format{ rhi::TextureFormat::Undefined };
		RenderPipelineDebugOutputs debugOutputs{};
		const rhi::BufferHandle readback{ device.CreateBuffer({ .sizeInBytes = bytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"PipelineCaptureReadback" }) };
		for (uint32_t i = 0; i < frames; ++i)
		{
			const uint64_t frame{ frameCounter++ };
			device.BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();
			RenderView view{};
			view.SetDimensions(desc.width, desc.height);
			view.SetViewTransforms(desc.worldToView, desc.viewToClip);
			view.SetViewId(desc.viewId);
			view.SetNearPlane(0.1f);
			view.SetTimeSeconds(desc.timeSeconds >= 0.0 ? desc.timeSeconds : static_cast<double>(frame) / 60.0);
			RenderViewSettings viewSettings{};
			viewSettings.showGrid = desc.showGrid;
			viewSettings.showViewAxes = desc.showViewAxes;
			viewSettings.viewMode = desc.viewMode;
			viewSettings.pathTracing = desc.pathTracing;
			viewSettings.showGiProbes = desc.showGiProbes;
			view.SetSettings(viewSettings);
			DisplayOutput display{};
			display.sdrBits = desc.sdrBits;
			view.SetDisplayOutput(display);
			view.SetFrameIndex(frame);
			view.SetPostProcess(desc.postProcess);
			PerViewConstants perView{};
			perView.viewProj = view.GetViewProj();
			perView.invViewProj = view.GetViewProj().InverseFast();
			perView.cameraWorldPos = desc.cameraWs;
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.invViewProjUnjittered = perView.invViewProj;
			perView.frameIndex = static_cast<uint32_t>(frame);
			const rhi::TransientAllocation viewConstants{ device.AllocateTransient(sizeof(PerViewConstants), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
			view.SetViewConstants(viewConstants.gpuAddress);

			RenderGraph graph{ device, pool };
			const RGTextureHandle color{ system.GetOrCreateViewportPipeline(desc.viewId).Render(
				graph, &scene, view, system.GetOrCreateViewState(desc.viewId), nullptr, &debugOutputs) };
			format = graph.GetTextureDesc(color).format;
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PipelineCaptureReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData { RGTextureSRV color{}; };
			graph.AddComputePass<CopyData>(u8"PipelineCaptureCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
				});
			graph.Compile();
			if (lastSnapshot != nullptr && i + 1 == frames)
			{
				graph.BuildDebugSnapshot(*lastSnapshot);
			}
			device.WaitCpu(graph.Execute());
			device.EndFrame();
		}
		PipelineCapture capture{};
		capture.width = desc.width;
		capture.height = desc.height;
		capture.format = format;
		capture.localExposure = debugOutputs.localExposure;
		capture.bgra.resize(static_cast<size_t>(desc.width) * desc.height * 4);
		const auto* mapped{ static_cast<const uint8_t*>(device.GetMappedAddress(readback)) };
		for (uint32_t y = 0; y < desc.height; ++y)
		{
			std::memcpy(capture.bgra.data() + static_cast<size_t>(y) * desc.width * 4, mapped + y * rowPitch, desc.width * 4);
		}
		capture.raw = capture.bgra;
		if (format == rhi::TextureFormat::R10G10B10A2_Unorm)
		{
			ConvertRgb10A2ToBgra8(capture.raw.data(), capture.bgra.data(), desc.width * desc.height); // 撮影と同じ変換
		}
		device.DestroyBuffer(readback);
		return capture;
	}
}
