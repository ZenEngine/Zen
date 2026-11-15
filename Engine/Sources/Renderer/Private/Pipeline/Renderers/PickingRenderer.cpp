#include "PickingRenderer.h"
#include "../PipelineCommon.h"
#include "../FrameBlackboardTypes.h"
#include "GBufferRenderer.h"
#include "PickingRenderer.h"

#include "../../Editor/PickingPass.h"
#include "../../VisBuffer/MeshletScene.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	void PickingRenderer::RequestPick(const uint32_t x, const uint32_t y)
	{
		_hasPending = true; // 最後の要求が勝つ
		_pendingX = x;
		_pendingY = y;
	}

	bool PickingRenderer::HasPendingPick() const noexcept
	{
		return _hasPending || _pickingPass->HasPendingPick();
	}

	void PickingRenderer::ForwardPendingPick(const RenderFrame& ctx)
	{
		if (!_hasPending)
		{
			return;
		}
		_hasPending = false;
		// 出力解像度のピクセル → 内部解像度のピクセル(ID バッファは内部解像度で描く)。
		const uint32_t x{ ctx.outputWidth > 0 ? static_cast<uint32_t>((static_cast<uint64_t>(_pendingX) * ctx.width) / ctx.outputWidth) : _pendingX };
		const uint32_t y{ ctx.outputHeight > 0 ? static_cast<uint32_t>((static_cast<uint64_t>(_pendingY) * ctx.height) / ctx.outputHeight) : _pendingY };
		_pickingPass->RequestPick(x, y);
	}

	bool PickingRenderer::TryConsumePick(const uint64_t currentFrameIndex, uint32_t& outPickingId)
	{
		return _pickingPass->TryConsumeResult(currentFrameIndex, outPickingId);
	}

	void PickingRenderer::AddWireframePickPasses(RenderFrame& ctx, const Span<const DrawPacket> picking)
	{
		ForwardPendingPick(ctx);
		// ワイヤ表示は面ではなく**線そのもの**に当てる(wireframeLines = ID ラインラスタ+自前深度+近傍探索。DCC のワイヤ選択と同じ)。
		// メッシュレット直引きは不要(ワイヤ収集は全インスタンス legacy 提出)。
		_pickingPass->AddPasses(ctx.graph, picking, RGTextureHandle{}, ctx.view, RGTextureHandle{}, RGBufferHandle{}, 0, /*wireframeLines=*/true);
	}

	PickingRenderer::PickingRenderer(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_pickingPass = std::make_unique<PickingPass>(context.device, context.shaders, context.psoCache);
	}

	PickingRenderer::~PickingRenderer()
	{

	}

	void PickingRenderer::AddPasses(RenderFrame& ctx)
	{
		const FrameDrawLists& drawLists{ ctx.blackboard.Get<FrameDrawLists>() };
		const FrameGBuffer& gbufferProduct{ ctx.blackboard.Get<FrameGBuffer>() };
		const FrameMeshletCull& meshletCullProduct{ ctx.blackboard.Get<FrameMeshletCull>() };

		ForwardPendingPick(ctx);
		PickingPass* const pickingPass{ _pickingPass.get() };
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const GBufferOutput& gbuffer{ gbufferProduct.textures };
		const Span<const DrawPacket> pickingPackets{ drawLists.picking };
		const bool gbufferFromVisBuffer{ gbufferProduct.fromVisBuffer };
		const RGTextureHandle visBufferTexture{ gbufferProduct.visBufferTexture };
		const MeshletCullOutputs& meshletCull{ meshletCullProduct.cull };

		// ---- GPU ピッキング(オンデマンド): 要求があれば ID パス + 抽出 + readback を積む。 ----
		// シーン深度に depth EQUAL で描くため G-Buffer の後(可視フラグメントだけ ID が残る)。
		// VisBuffer 経路ではメッシュレット経路のインスタンスを ID ラスタに提出しない(深度 EQUAL が
		// DAG 簡約/MS 変換式差で成立しない)ため、payload → pickingId 直引きの入力を渡す。
		pickingPass->AddPasses(graph, pickingPackets, gbuffer.depth, view,
			gbufferFromVisBuffer ? visBufferTexture : RGTextureHandle{},
			gbufferFromVisBuffer ? meshletCull.visibleList : RGBufferHandle{},
			gbufferFromVisBuffer && meshletScene != nullptr ? meshletScene->InstancesSrv() : 0u,
			/*wireframeLines=*/false,
			gbufferFromVisBuffer && meshletScene != nullptr ? meshletScene->MeshesSrv() : 0u);
	}

}
