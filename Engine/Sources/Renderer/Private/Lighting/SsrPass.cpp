#include "SsrPass.h"
#include "../VisBuffer/MeshletCullPass.h" // CameraPositionFromWorldToView
#include "../Common/SpdPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>

// パス定数(b2)の生成ミラー。
#include <Passes/Ssr.CsSsrTrace.g.h>

namespace zen
{
	namespace ssrgen = generated::targets::windows_dx12;

	namespace
	{
		// チューニング CVar(有効/無効の r.SSR は RenderPipeline 側 = パス群を積むか自体のゲート)。
		static CVarInt GCVarSsrStochastic(u8"r.SSR.Stochastic", 1,
			u8"SSR のレイ生成: 0=ミラー(決定的・デバッグ用) 1=GGX VNDF(ラフネス対応)");
		static CVarFloat GCVarSsrThickness(u8"r.SSR.Thickness", 0.5f,
			u8"SSR ヒット許容厚み(view 空間 m)。薄いと隙間から素通り、厚いと縁が伸びる");
		static CVarFloat GCVarSsrMaxRoughness(u8"r.SSR.MaxRoughness", 0.6f,
			u8"SSR を試みる最大ラフネス(以遠はローカルプローブ/スカイ層に任せる)");
		static CVarInt GCVarSsrMaxSteps(u8"r.SSR.MaxSteps", 64,
			u8"Hi-Z 走査の反復上限(大=遠くまで追うが重い)");
	}

	SsrPass::SsrPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _hzb{ device, shaders, psoCache }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.Ssr", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_tracePipeline = makeComputePipeline("CsSsrTrace", u8"SsrTracePipeline");
		_resolvePipeline = makeComputePipeline("CsSsrResolve", u8"SsrResolvePipeline");
		_temporalPipeline = makeComputePipeline("CsSsrTemporal", u8"SsrTemporalPipeline");
		_copyColorPipeline = makeComputePipeline("CsSsrCopyColor", u8"SsrCopyColorPipeline");
	}

	RGTextureHandle SsrPass::AddPasses(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const uint32_t width, const uint32_t height,
		HistoryTexture& colorHistory, HistoryTexture& ssrHistory)
	{
		// 色履歴(前フレーム最終 HDR)。cur はフレーム末の AddSceneColorCapture が必ず書く契約。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		colorDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		_frameColorHistory = colorHistory.Import(graph, colorDesc, view.HistoryKey());
		_colorHistoryImported = true;

		if (!_frameColorHistory.valid)
		{
			return RGTextureHandle{}; // 前フレーム色が無い(初回/リサイズ)= 今フレームは SSR なし
		}

		// ---- 定数の共通部(SRV/UAV index は execute で確定)。 ----
		ssrgen::gSsrCB base{};
		base.viewProj = view.ViewProj();
		base.invViewProj = view.ViewProj().InverseFast();
		base.invViewProjUnjittered = view.UnjitteredViewProj().InverseFast(); // prevViewProj との再投影組
		base.prevViewProj = view.PrevViewProj();
		base.cameraPos = CameraPositionFromWorldToView(view.WorldToView());
		base.nearPlane = view.NearPlane();
		base.width = width;
		base.height = height;
		base.hzbWidth = HzbPass::HalfDimension(width);
		base.hzbHeight = HzbPass::HalfDimension(height);
		base.hzbMipCount = HzbPass::ComputeLevelCount(width, height);
		base.frameIndex = static_cast<uint32_t>(view.FrameIndex() % 64);
		base.stochastic = GCVarSsrStochastic.Get() != 0 ? 1u : 0u;
		base.thickness = (std::max)(GCVarSsrThickness.Get(), 0.01f);
		base.maxRoughness = GCVarSsrMaxRoughness.Get();
		base.maxSteps = static_cast<uint32_t>(std::clamp(GCVarSsrMaxSteps.Get(), 8, 256));

		// ---- Hi-Z(Max 縮小 = reverse-Z のタイル最近面。SSR 専用のトランジェント)。 ----
		rhi::TextureDesc hzbDesc{};
		hzbDesc.width = base.hzbWidth;
		hzbDesc.height = base.hzbHeight;
		hzbDesc.format = rhi::TextureFormat::R32_Float;
		hzbDesc.numMipLevels = static_cast<uint8_t>(base.hzbMipCount);
		hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle hzb{ graph.CreateTexture(u8"SsrHzb", hzbDesc) };
		_hzb.AddPassInto(graph, inputs.depth, width, height, hzb,
			static_cast<uint16_t>(base.hzbMipCount), SpdReduction::Max);

		const auto makeTermDesc = [&]() -> rhi::TextureDesc
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		};
		// ヒットレコード(uv, pdf, 信頼度)は **fp32** で持つ。fp16 だと [0.5,1) の ulp が 4.9e-4 uv
		// (1080p で約 1px)になり、resolve が隣画素の深度を引いてシルエット(隣=空・深度 0)で
		// ワールド座標が発散し火花状のノイズになる。
		rhi::TextureDesc intersectDesc{ makeTermDesc() };
		intersectDesc.format = rhi::TextureFormat::R32G32B32A32_Float;
		const RGTextureHandle intersect{ graph.CreateTexture(u8"SsrIntersect", intersectDesc) };
		const RGTextureHandle resolved{ graph.CreateTexture(u8"SsrResolved", makeTermDesc()) };
		const HistoryTextureHandles ssrHistoryHandles{ ssrHistory.Import(graph, makeTermDesc(), view.HistoryKey()) };
		base.historyValid = ssrHistoryHandles.valid ? 1u : 0u;

		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };

		// ---- 1. トレース(VNDF レイ + Hi-Z 走査)。 ----
		struct TracePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV hzb{};
			RGTextureUAV intersect{};
		};
		(void)graph.AddComputePass<TracePassData>(u8"SsrTrace",
			[&](ComputePassBuilder& builder, TracePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.hzb = builder.Read(graph.CreateSRV(hzb));
				data.intersect = builder.Write(graph.CreateUAV(intersect));
			},
			[device = &_device, pipeline = _tracePipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const TracePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		// ---- 2. 近傍レイ再利用 + 前フレーム色の取得。 ----
		struct ResolvePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV intersect{};
			RGTextureSRV prevColor{};
			RGTextureUAV resolved{};
		};
		(void)graph.AddComputePass<ResolvePassData>(u8"SsrResolve",
			[&](ComputePassBuilder& builder, ResolvePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.intersect = builder.Read(graph.CreateSRV(intersect));
				data.prevColor = builder.Read(graph.CreateSRV(_frameColorHistory.prev));
				data.resolved = builder.Write(graph.CreateUAV(resolved));
			},
			[device = &_device, pipeline = _resolvePipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const ResolvePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.intersectSrv = registry.GetSrvIndex(data.intersect);
				constants.prevColorSrv = registry.GetSrvIndex(data.prevColor);
				constants.resolvedUav = registry.GetUavIndex(data.resolved);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		// ---- 3. テンポラル蓄積(出力 = 履歴 cur = ライティングが読む term)。 ----
		struct TemporalPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV resolved{};
			RGTextureSRV history{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<TemporalPassData>(u8"SsrTemporal",
			[&](ComputePassBuilder& builder, TemporalPassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.resolved = builder.Read(graph.CreateSRV(resolved));
				if (ssrHistoryHandles.valid)
				{
					data.history = builder.Read(graph.CreateSRV(ssrHistoryHandles.prev));
				}
				data.output = builder.Write(graph.CreateUAV(ssrHistoryHandles.cur));
			},
			[device = &_device, pipeline = _temporalPipeline, base, groupsX, groupsY](
				const RenderGraphRegistry& registry, const TemporalPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.resolvedSrv = registry.GetSrvIndex(data.resolved);
				constants.historySrv = data.history.IsValid() ? registry.GetSrvIndex(data.history) : 0u;
				constants.outputUav = registry.GetUavIndex(data.output);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});

		return ssrHistoryHandles.cur;
	}

	void SsrPass::AddSceneColorCapture(RenderGraph& graph, const RGTextureHandle sceneColor,
		const uint32_t width, const uint32_t height, HistoryTexture&)
	{
		ZEN_EXPECTS(_colorHistoryImported); // AddPasses と同一グラフで対になっている前提
		_colorHistoryImported = false;

		struct CapturePassData
		{
			RGTextureSRV source{};
			RGTextureUAV output{};
		};
		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };
		(void)graph.AddComputePass<CapturePassData>(u8"SsrColorCapture",
			[&](ComputePassBuilder& builder, CapturePassData& data)
			{
				data.source = builder.Read(graph.CreateSRV(sceneColor));
				data.output = builder.Write(graph.CreateUAV(_frameColorHistory.cur));
			},
			[device = &_device, pipeline = _copyColorPipeline, width, height, groupsX, groupsY](
				const RenderGraphRegistry& registry, const CapturePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{};
				constants.width = width;
				constants.height = height;
				constants.sourceColorSrv = registry.GetSrvIndex(data.source);
				constants.outputUav = registry.GetUavIndex(data.output);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groupsX, groupsY, 1);
			});
	}
}
