#include "DebugDrawPass.h"
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Containers/Array.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/DebugPrimitives.PsDebugPrimitives.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		// GPU 頂点(32B)。DebugPrimitives.slang の Load3(base)/Load4(base+16) と一致させること。
		struct DebugGpuVertex final
		{
			float position[3];
			float pad;
			float color[4];
		};
		static_assert(sizeof(DebugGpuVertex) == 32, "DebugGpuVertex は DebugPrimitives.slang の 32B レイアウトと一致");

		void WriteVertex(DebugGpuVertex& v, const Vector3f& p, const LinearColor& c) noexcept
		{
			v.position[0] = p.GetX();
			v.position[1] = p.GetY();
			v.position[2] = p.GetZ();
			v.pad = 0.0f;
			v.color[0] = c.GetR();
			v.color[1] = c.GetG();
			v.color[2] = c.GetB();
			v.color[3] = c.GetA();
		}
	}

	DebugDrawPass::DebugDrawPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// LineList の PSO。深度ターゲットは持たず(深度は PS で SRV 手動テスト)、tonemap 後の LDR
		// シーンカラー(B8G8R8A8)へストレートアルファで合成する(半透明デバッグ線を許容)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DebugPrimitives", "VsDebugPrimitives");
		desc.pixelShader = shaders.GetBytecode("Passes.DebugPrimitives", "PsDebugPrimitives");
		desc.topology = rhi::PrimitiveTopology::LineList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::SrcAlpha;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"DebugPrimitivesPipeline";
		_pipeline = CreateLdrPipelines(psoCache, desc); // FinalColor の 8 / 10 bit の 2 版(LdrOutput.h)
	}

	DebugDrawPass::~DebugDrawPass()
	{
	}

	RGTextureHandle DebugDrawPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		RGTextureHandle sceneDepth, RenderView& view, const uint64_t viewChannel)
	{
		// 同期点で公開済みの配列(描画中は不変)。生産者が積みかけの配列は読まない。
		const TArray<DebugLineSegment>& segments{ DebugDrawQueue::Get().PublishedSegments() };
		// このビューに属する線分だけ数える(channel 0 = 全ビュー共通。シーン固有はチャネル一致のみ)。
		// さらに用途分類 → ショーフラグで絞る(Default = 分類なしは常に描く)= 4 分割で
		// 「左はコリジョン表示・右は無し」が成立する。PIE は applyShowFlags=false で素通り。
		const RenderViewSettings& settings{ view.Settings() };
		const auto visible = [viewChannel, &settings](const DebugLineSegment& s) noexcept
		{
			if (s.channel != 0 && s.channel != viewChannel)
			{
				return false;
			}
			const ShowFlags flag{ ShowFlagForDebugCategory(s.category) };
			return flag == ShowFlags::None || settings.IsShown(flag);
		};
		uint32_t depthTestedSegs{ 0 };
		uint32_t totalSegs{ 0 };
		for (const DebugLineSegment& s : segments)
		{
			if (!visible(s)) { continue; }
			++totalSegs;
			if (s.depthTest) { ++depthTestedSegs; }
		}
		if (totalSegs == 0)
		{
			return ldrColor; // 積むものが無ければパス自体を積まない
		}

		// 深度テスト有り(前半)/無し(後半)で分けて連続配置し、2 draw で出す。
		const uint32_t totalVerts{ totalSegs * 2 };

		// フレームリングの transient 頂点バッファへ詰める(build 時=execute と同一フレームスロットなので有効)。
		const rhi::TransientAllocation alloc{
			_device.AllocateTransient(static_cast<uint64_t>(totalVerts) * sizeof(DebugGpuVertex), 16) };
		DebugGpuVertex* verts{ static_cast<DebugGpuVertex*>(alloc.cpuAddress) };
		uint32_t writeDepth{ 0 };                 // [0 .. depthTestedSegs*2)
		uint32_t writeAlways{ depthTestedSegs * 2 }; // [.. totalVerts)
		for (const DebugLineSegment& s : segments)
		{
			if (!visible(s)) { continue; }
			uint32_t& w{ s.depthTest ? writeDepth : writeAlways };
			WriteVertex(verts[w++], s.a, s.color);
			WriteVertex(verts[w++], s.b, s.color);
		}

		const uint32_t vertexSrv{ alloc.srvIndex };
		const uint32_t baseOffset{ alloc.offsetInBytes };
		const uint32_t depthVerts{ depthTestedSegs * 2 };
		const uint32_t alwaysVerts{ totalVerts - depthVerts };

		struct DebugDrawPassData
		{
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const DebugDrawPassData& pass{ graph.AddRasterPass<DebugDrawPassData>(
			u8"DebugPrimitives",
			[&](RasterPassBuilder& builder, DebugDrawPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _pipeline.For(graph.GetTextureDesc(ldrColor).format), viewConstantsVa = view.ViewConstantsUnjittered(),
				vertexSrv, baseOffset, depthVerts, alwaysVerts](
				const RenderGraphRegistry& registry, const DebugDrawPassData& passData, rhi::CommandContext& commandContext)
			{
				const uint32_t depthSrv{ registry.GetSrvIndex(passData.depth) };
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj)

				if (depthVerts > 0)
				{
					shadergen::gDebugPrimitivesCB constants{};
					constants.vertexBufferSrv = vertexSrv;
					constants.vertexBufferOffset = baseOffset;
					constants.depthTextureIndex = depthSrv;
					constants.enableDepthTest = 1;
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(depthVerts, 1, 0, 0);
				}
				if (alwaysVerts > 0)
				{
					shadergen::gDebugPrimitivesCB constants{};
					constants.vertexBufferSrv = vertexSrv;
					constants.vertexBufferOffset = baseOffset + depthVerts * static_cast<uint32_t>(sizeof(DebugGpuVertex));
					constants.depthTextureIndex = depthSrv;
					constants.enableDepthTest = 0;
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(alwaysVerts, 1, 0, 0);
				}
			}) };
		return pass.output;
	}
}
