#include "PickingPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
// 抽出 CS のパス定数(b2)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/MeshPicking.CsPickingExtract.g.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	PickingPass::PickingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// ID 描画 PSO。G-Buffer と同一の頂点変換なので depth EQUAL が成立する(VelocityPass と同じ規約)。
		// カリング無し=マテリアル PSO の cull 設定に依らず同じ三角形群をラスタライズする。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.MeshPicking", "VsMeshPicking");
		desc.pixelShader = shaders.GetBytecode("Passes.MeshPicking", "PsMeshPicking");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = false;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Equal;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R32_Uint;
		desc.depthFormat = rhi::TextureFormat::D32_Float;
		desc.debugName = u8"MeshPickingPipeline";
		_idPipeline = psoCache.GetOrCreate(desc);

		// ワイヤ表示用のラインラスタ版(ViewMode::Wireframe)。ID を線として描き、自前深度に
		// Greater/書き込み(reverse-Z)= ピクセル単位で最前面の線が勝つ。面は ID を書かない=
		// 線そのものに当てる(DCC のワイヤ表示のクリック選択)。
		desc.raster.wireframe = true;
		desc.depthStencil.depthWriteEnable = true;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::Greater;
		desc.debugName = u8"MeshPickingWirePipeline";
		_idWirePipeline = psoCache.GetOrCreate(desc);

		rhi::ComputePipelineDesc csDesc{};
		csDesc.computeShader = shaders.GetBytecode("Passes.MeshPicking", "CsPickingExtract");
		csDesc.debugName = u8"PickingExtractPipeline";
		_extractPipeline = psoCache.GetOrCreate(csDesc);

	}

	PickingPass::~PickingPass() = default;

	void PickingPass::AddPasses(RenderGraph& graph, ViewState::PickingState& state, const uint32_t outputWidth,
		const uint32_t outputHeight, Span<const DrawPacket> packets, RGTextureHandle sceneDepth, RenderView& view,
		const RGTextureHandle visBuffer, const RGBufferHandle meshletVisibleList, const uint32_t meshletInstancesSrv,
		const bool wireframeLines, const uint32_t meshletMeshesSrv) const
	{
		if (!state.hasRequest)
		{
			return; // 要求なし = パスを積まない(オンデマンド)
		}
		state.hasRequest = false;
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		const uint64_t frameIndex{ view.GetFrameIndex() };
		// 出力解像度のピクセル → 内部解像度のピクセル(ID バッファは内部解像度で描く)。
		const uint32_t requestX{ outputWidth > 0
			? static_cast<uint32_t>((static_cast<uint64_t>(state.requestX) * width) / outputWidth) : state.requestX };
		const uint32_t requestY{ outputHeight > 0
			? static_cast<uint32_t>((static_cast<uint64_t>(state.requestY) * height) / outputHeight) : state.requestY };
		const uint32_t pickX{ (std::min)(requestX, width > 0 ? width - 1 : 0u) };
		const uint32_t pickY{ (std::min)(requestY, height > 0 ? height - 1 : 0u) };
		if (!state.readback.IsValid())
		{
			// readback リング(4B × MaxFramesInFlight。スロット = frameIndex % N。SDSM と同じ規約)。持ち主は view の状態。
			rhi::BufferDesc readbackDesc{};
			readbackDesc.sizeInBytes = 4ull * rhi::MaxFramesInFlight;
			readbackDesc.usage = rhi::BufferUsage::CopyDst;
			readbackDesc.memory = rhi::MemoryAccess::Readback;
			readbackDesc.debugName = u8"PickingReadback";
			state.readback = _device.CreateBuffer(readbackDesc);
		}

		// ---- ID ターゲット(R32_Uint、クリア 0 = 何もない)。 ----
		rhi::TextureDesc idDesc{};
		idDesc.width = width;
		idDesc.height = height;
		idDesc.format = rhi::TextureFormat::R32_Uint;
		idDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle idTarget{ graph.CreateTexture(u8"PickingId", idDesc) };

		// packet は MeshFeature が Picking リストへ提出済み(graph フレームメモリ上の span を受け取る)。

		// ---- パス 1: ID 描画。 ----
		// 通常: シーン深度に EQUAL(可視フラグメントだけ ID が残る)。
		// ワイヤ表示: ラインラスタ+自前深度(Clear→Greater/書き込み=最前面の線が勝つ)。
		struct IdPassData
		{
			RGTextureHandle id{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		RGTextureHandle idDepth{ sceneDepth };
		if (wireframeLines)
		{
			rhi::TextureDesc depthDesc{};
			depthDesc.width = width;
			depthDesc.height = height;
			depthDesc.format = rhi::TextureFormat::D32_Float;
			depthDesc.usage = rhi::TextureUsage::DepthStencil;
			depthDesc.clearDepth = 0.0f; // reverse-Z: far=0 クリア
			idDepth = graph.CreateTexture(u8"PickingWireDepth", depthDesc);
		}
		const IdPassData& idPass{ graph.AddRasterPass<IdPassData>(
			u8"PickingId",
			[&](RasterPassBuilder& builder, IdPassData& passData)
			{
				passData.id = builder.UseColorTarget(graph.CreateRTV(idTarget), rhi::RenderTargetAction::Clear_Store);
				// 通常時の depth は EQUAL テスト用(PSO 側 depthWrite=false)。readOnly 宣言は未完成機能のため
				// VelocityPass と同じく write 宣言で使う(version-less ハンドルなので下流に影響しない)。
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(idDepth),
					wireframeLines ? rhi::DepthStencilTargetAction::Clear_Store
						: rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = wireframeLines ? _idWirePipeline : _idPipeline, viewConstantsVa = view.GetViewConstants()](
				const RenderGraphRegistry& /*registry*/, const IdPassData& passData, rhi::CommandContext& commandContext)
			{
				if (passData.packets.empty())
				{
					return; // クリアだけで十分(結果 0 = 何もない)
				}
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: メインビューの viewProj
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// ---- パス 2: 1 texel 抽出(フル解像度 readback を避けるための 4B 橋渡し)。 ----
		rhi::BufferDesc extractDesc{};
		extractDesc.sizeInBytes = 4;
		extractDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
		extractDesc.memory = rhi::MemoryAccess::GpuOnly;
		extractDesc.debugName = u8"PickingExtract";
		const RGBufferHandle extractBuffer{ graph.CreateBuffer(u8"PickingExtract", extractDesc) };

		struct ExtractPassData
		{
			RGTextureSRV id{};
			RGTextureSRV visBuffer{};
			RGBufferReadAccess visibleList{};
			RGBufferWriteAccess output{};
		};
		const bool meshletFallback{ visBuffer.IsValid() && meshletVisibleList.IsValid() };
		[[maybe_unused]] const ExtractPassData& extractPass{ graph.AddComputePass<ExtractPassData>(
			u8"PickingExtract",
			[&](ComputePassBuilder& builder, ExtractPassData& passData)
			{
				passData.id = builder.Read(graph.CreateSRV(idPass.id));
				if (meshletFallback)
				{
					// メッシュレット経路: payload → 可視リスト → インスタンス pickingId の直引き入力。
					passData.visBuffer = builder.Read(graph.CreateSRV(visBuffer));
					passData.visibleList = builder.Read(meshletVisibleList, rhi::PipelineAccess::SrvCompute);
				}
				passData.output = builder.Write(extractBuffer, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _extractPipeline, pickX, pickY, meshletInstancesSrv, meshletMeshesSrv, wireframeLines](
				const RenderGraphRegistry& registry, const ExtractPassData& passData, rhi::CommandContext& commandContext)
			{
				constexpr uint32_t kWirePickRadiusPx{ 3 }; // 線ピックの許容(±3px の近傍窓から最近傍 ID)
				shadergen::gPickingExtractCB constants{};
				constants.idTextureIndex = registry.GetSrvIndex(passData.id);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.pickX = pickX;
				constants.pickY = pickY;
				constants.pickRadiusPx = wireframeLines ? kWirePickRadiusPx : 0;
				constants.visBufferSrv = passData.visBuffer.IsValid()
					? registry.GetSrvIndex(passData.visBuffer) : 0xFFFFFFFFu;
				constants.visibleListSrv = passData.visibleList.IsValid()
					? registry.GetSrvIndex(passData.visibleList) : 0u;
				constants.meshletInstancesSrv = meshletInstancesSrv;
				constants.meshletMeshesSrv = meshletMeshesSrv;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		// ---- パス 3: readback リングの今フレームスロットへコピー(読み出しは N フレーム後)。 ----
		struct ReadbackPassData
		{
			RGBufferReadAccess buffer{};
		};
		(void)graph.AddComputePass<ReadbackPassData>(
			u8"PickingReadback",
			[&](ComputePassBuilder& builder, ReadbackPassData& passData)
			{
				passData.buffer = builder.Read(extractBuffer, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[readback = state.readback, slotOffset = (frameIndex % rhi::MaxFramesInFlight) * 4ull](
				const RenderGraphRegistry& registry, const ReadbackPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.CopyBuffer(readback, slotOffset, registry.GetBuffer(passData.buffer), 0, 4);
			});

		ViewState::PickingState::InFlightSlot& slot{ state.inFlight[frameIndex % rhi::MaxFramesInFlight] };
		slot.frameIndex = frameIndex;
		slot.armed = true;
	}

	bool PickingPass::TryConsumeResult(rhi::Device& device, ViewState::PickingState& state,
		const uint64_t currentFrameIndex, uint32_t& outPickingId)
	{
		if (!state.readback.IsValid())
		{
			return false; // まだ 1 回も要求されていない
		}
		const void* mapped{ device.GetMappedAddress(state.readback) };
		if (mapped == nullptr)
		{
			return false;
		}
		for (uint32_t slotIndex = 0; slotIndex < rhi::MaxFramesInFlight; ++slotIndex)
		{
			ViewState::PickingState::InFlightSlot& slot{ state.inFlight[slotIndex] };
			// 提出から MaxFramesInFlight 経過 = BeginFrame がそのフレームの GPU 完了を待機済み(SDSM と同じ根拠)。
			if (slot.armed && currentFrameIndex >= slot.frameIndex + rhi::MaxFramesInFlight)
			{
				std::memcpy(&outPickingId, static_cast<const uint8_t*>(mapped) + slotIndex * 4ull, sizeof(outPickingId));
				slot.armed = false;
				return true;
			}
		}
		return false;
	}
}
