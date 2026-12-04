#include "PathTracerPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/PathTracer.CsPathTracer.g.h>

namespace zen
{
	namespace ptgen = generated::targets::windows_dx12;

	PathTracerPass::PathTracerPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _viewState{ device }
	{
		// RayQuery を含む CS は DXR 非対応デバイスで PSO 生成に失敗するため、対応時のみ構築する
		// (DebugViewPass の RT PSO と同じ方針)。
		if (!device.SupportsRayTracing())
		{
			return;
		}
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.PathTracer", "CsPathTracer");
		desc.debugName = u8"PathTracerPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	PathTracerPass::~PathTracerPass()
	{
	}

	RGTextureHandle PathTracerPass::AddPass(RenderGraph& graph, const PathTracerInputs& inputs, RenderView& view,
		const PathTracerSettings& settings)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };

		AccumulationState& state{ _viewState }; // パイプライン = 1 viewport 専属なので単一

		// カメラが動いたら蓄積をリセットする(unjittered viewProj のビット比較。パストレーサ有効時は
		// TAA ジッタが注入されない=静止カメラで完全一致する)。リサイズは HistoryTexture が自動検出。
		// RT シーンの面が暫定のフレーム(未焼き・焼き直し待ち)と、暫定の結果が入った蓄積もやり直す(暫定が明けた最初のフレームから
		// 0 で数え直す = 面が焼けた後の結果だけを平均する)。待ちの上限を超えて蓄積を始めた後に焼き上がったときも、表が変わった
		// フレーム(surfaceSettleSerial が進んだ)でやり直す(Docs/Design/RayTracing.md §1.1)。
		const Matrix44f& viewProj{ view.GetViewProj() };
		if (!state.hasLast || std::memcmp(&viewProj, &state.lastViewProj, sizeof(Matrix44f)) != 0
			|| inputs.provisionalScene || state.provisional || inputs.surfaceSettleSerial != state.surfaceSettleSerial)
		{
			state.accumulation.Invalidate();
			state.sampleCount = 0;
			state.lastViewProj = viewProj;
			state.hasLast = true;
		}
		state.provisional = inputs.provisionalScene;
		state.surfaceSettleSerial = inputs.surfaceSettleSerial;

		rhi::TextureDesc accumDesc{};
		accumDesc.width = width;
		accumDesc.height = height;
		accumDesc.format = rhi::TextureFormat::R32G32B32A32_Float; // 蓄積は 32F(数千サンプルの平均でも劣化しない)
		accumDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const HistoryTextureHandles handles{ state.accumulation.Import(graph, accumDesc, view.GetHistoryKey()) };
		if (!handles.valid)
		{
			state.sampleCount = 0; // リサイズ等で履歴が落ちた(Invalidate 済みでも冪等)
		}

		struct PathTracerPassData
		{
			RGTextureSRV prev{};
			RGTextureUAV cur{};
		};
		(void)graph.AddComputePass<PathTracerPassData>(
			u8"Passes.PathTracer",
			[&](ComputePassBuilder& builder, PathTracerPassData& passData)
			{
				if (handles.valid)
				{
					passData.prev = builder.Read(graph.CreateSRV(handles.prev));
				}
				passData.cur = builder.Write(graph.CreateUAV(handles.cur));
				// マテリアルバッファは bindless 直読み: MaterialSystem::Flush の copy との順序を宣言する。
				if (inputs.materials != nullptr)
				{
					(void)DeclareMaterialBufferRead(builder, inputs.materials->GraphRef(graph));
				}
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.GetViewConstants(),
				inputs, historyValid = handles.valid, sampleIndex = state.sampleCount,
				settings, width, height](
				const RenderGraphRegistry& registry, const PathTracerPassData& passData, rhi::CommandContext& commandContext)
			{
				ptgen::gPathTracerCB constants{};
				constants.tlasIndex = inputs.tlasSrv;
				constants.shadeTableIndex = inputs.shadeTableSrv;
				constants.shadeTableOffset = inputs.shadeTableOffset;
				// マテリアルバッファ/ライトバッファの SRV は record 時に pull(再生成で index が変わっても最新)。
				constants.materialBufferIndex = (inputs.materials != nullptr)
					? inputs.materials->BufferSrvIndex() : 0xFFFFFFFFu;
				constants.skyCubeIndex = inputs.skyCubeSrv;
				constants.directionalLightBufferIndex = (inputs.directionalLights != nullptr)
					? inputs.directionalLights->BufferSrv() : 0xFFFFFFFFu;
				constants.directionalLightCount = (inputs.directionalLights != nullptr)
					? inputs.directionalLights->LightCount() : 0u;
				constants.pointLightBufferIndex = (inputs.pointLights != nullptr)
					? inputs.pointLights->BufferSrv() : 0xFFFFFFFFu;
				constants.pointLightCount = (inputs.pointLights != nullptr) ? inputs.pointLights->LightCount() : 0u;
				constants.spotLightBufferIndex = (inputs.spotLights != nullptr)
					? inputs.spotLights->BufferSrv() : 0xFFFFFFFFu;
				constants.spotLightCount = (inputs.spotLights != nullptr) ? inputs.spotLights->LightCount() : 0u;
				constants.prevIndex = historyValid
					? registry.GetSrvIndex(passData.prev) : 0u;
				constants.outputUavIndex = registry.GetUavIndex(passData.cur);
				constants.historyValid = historyValid ? 1u : 0u;
				constants.sampleIndex = sampleIndex;
				constants.maxBounces = settings.maxBounces;
				constants.width = width;
				constants.height = height;
				constants.radianceClamp = settings.radianceClamp;
				constants.sssProfileBufferIndex = inputs.subsurfaceProfileSrv; // ゼロ初期化は有効 index 0 なので必ず明示する
				constants.sssMaxSteps = settings.subsurfaceMaxSteps;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: invViewProj/cameraWorldPos
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});

		++state.sampleCount;
		return handles.cur;
	}
}
