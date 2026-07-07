#include "PickingPass.h"
#include <ZnRenderer/MeshFeature.h>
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

	PickingPass::PickingPass(rhi::Device& device, ShaderLibrary& shaders)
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
		_idPipeline = device.CreateGraphicsPipeline(desc);

		rhi::ComputePipelineDesc csDesc{};
		csDesc.computeShader = shaders.GetBytecode("Passes.MeshPicking", "CsPickingExtract");
		csDesc.debugName = u8"PickingExtractPipeline";
		_extractPipeline = device.CreateComputePipeline(csDesc);

		// readback リング(4B × MaxFramesInFlight。スロット = frameIndex % N。SDSM と同じ規約)。
		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = 4ull * rhi::MaxFramesInFlight;
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"PickingReadback";
		_readback = device.CreateBuffer(readbackDesc);
	}

	PickingPass::~PickingPass()
	{
		if (_readback.IsValid()) { _device.DestroyBuffer(_readback); }
		if (_extractPipeline.IsValid()) { _device.DestroyPipeline(_extractPipeline); }
		if (_idPipeline.IsValid()) { _device.DestroyPipeline(_idPipeline); }
	}

	void PickingPass::RequestPick(uint32_t x, uint32_t y)
	{
		_pending = PendingPick{ x, y };
	}

	void PickingPass::AddPasses(RenderGraph& graph, const MeshFeature* meshes, RGTextureHandle sceneDepth, RenderView& view)
	{
		if (!_pending.has_value())
		{
			return; // 要求なし = パスを積まない(オンデマンド)
		}
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		const uint64_t frameIndex{ view.FrameIndex() };
		const uint32_t pickX{ (std::min)(_pending->x, width > 0 ? width - 1 : 0u) };
		const uint32_t pickY{ (std::min)(_pending->y, height > 0 ? height - 1 : 0u) };
		_pending.reset();

		// ---- ID ターゲット(R32_Uint、クリア 0 = 何もない)。 ----
		rhi::TextureDesc idDesc{};
		idDesc.width = width;
		idDesc.height = height;
		idDesc.format = rhi::TextureFormat::R32_Uint;
		idDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle idTarget{ graph.CreateTexture(u8"PickingId", idDesc) };

		// ピッキング packet をローカル view へ収集(メインの draw list を汚さない)→ graph メモリへ。
		RenderView pickingView{};
		if (meshes != nullptr)
		{
			meshes->CollectPickingPackets(pickingView);
		}
		const Span<const DrawPacket> collected{ pickingView.GetDrawPackets() };
		const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
		if (!collected.empty())
		{
			std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
		}

		// ---- パス 1: ID 描画(シーン深度に EQUAL。可視フラグメントだけ ID が残る)。 ----
		struct IdPassData
		{
			RGTextureHandle id{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const IdPassData& idPass{ graph.AddRasterPass<IdPassData>(
			u8"PickingId",
			[&](RenderGraphBuilder& builder, IdPassData& passData)
			{
				passData.id = builder.UseColorTarget(idTarget, rhi::RenderTargetAction::Clear_Store);
				// depth は EQUAL テスト用(PSO 側 depthWrite=false)。readOnly 宣言は未完成機能のため
				// VelocityPass と同じく write 宣言で使う(version-less ハンドルなので下流に影響しない)。
				passData.depth = builder.UseDepthTarget(sceneDepth, rhi::DepthStencilTargetAction::Load_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[pipeline = _idPipeline, viewConstantsVa = view.ViewConstants()](
				const RenderGraphRegistry& /*registry*/, const IdPassData& passData, rhi::CommandContext& commandContext)
			{
				if (passData.packets.empty())
				{
					return; // クリアだけで十分(結果 0 = 何もない)
				}
				commandContext.SetPipeline(pipeline);             // 全 packet 共通(set-once)
				commandContext.SetViewConstants(viewConstantsVa); // b1: メインビューの viewProj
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
			RGTextureHandle id{};
			RGBufferHandle output{};
		};
		const ExtractPassData& extractPass{ graph.AddComputePass<ExtractPassData>(
			u8"PickingExtract",
			[&](RenderGraphBuilder& builder, ExtractPassData& passData)
			{
				passData.id = builder.Read(idPass.id, rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(extractBuffer, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _extractPipeline, pickX, pickY](
				const RenderGraphRegistry& registry, const ExtractPassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gPickingExtractCB constants{};
				constants.idTextureIndex = device->GetSrvIndex(registry.GetTexture(passData.id));
				constants.outputUavIndex = device->GetUavIndex(registry.GetBuffer(passData.output));
				constants.pickX = pickX;
				constants.pickY = pickY;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			}) };

		// ---- パス 3: readback リングの今フレームスロットへコピー(読み出しは N フレーム後)。 ----
		struct ReadbackPassData
		{
			RGBufferHandle buffer{};
		};
		(void)graph.AddComputePass<ReadbackPassData>(
			u8"PickingReadback",
			[&](RenderGraphBuilder& builder, ReadbackPassData& passData)
			{
				passData.buffer = builder.Read(extractPass.output, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[readback = _readback, slotOffset = (frameIndex % rhi::MaxFramesInFlight) * 4ull](
				const RenderGraphRegistry& registry, const ReadbackPassData& passData, rhi::CommandContext& commandContext)
			{
				commandContext.CopyBuffer(readback, slotOffset, registry.GetBuffer(passData.buffer), 0, 4);
			});

		InFlightSlot& slot{ _inFlight[frameIndex % rhi::MaxFramesInFlight] };
		slot.frameIndex = frameIndex;
		slot.armed = true;
	}

	bool PickingPass::TryConsumeResult(uint64_t currentFrameIndex, uint32_t& outPickingId)
	{
		const void* mapped{ _device.GetMappedAddress(_readback) };
		if (mapped == nullptr)
		{
			return false;
		}
		for (uint32_t slotIndex = 0; slotIndex < rhi::MaxFramesInFlight; ++slotIndex)
		{
			InFlightSlot& slot{ _inFlight[slotIndex] };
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
