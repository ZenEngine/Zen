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
		// SSR の費用の大半はトレースの**本数**(1080p の Sponza で全画素 0.93ms。歩数を 64→16 にしてもほぼ変わらない)。
		// 粗い面は 2×2 で 1 本を共有し(ローブが広く resolve が近傍を再利用するので見た目は変わらない)、鏡に近い面だけ全画素で飛ばす。
		static CVarFloat GCVarSsrQuadShareRoughness(u8"r.SSR.QuadShareRoughness", 0.25f,
			u8"この粗さ以上で 2×2 画素が同じ平面ならレイ 1 本を共有する(> 1 = 共有しない = 全画素トレース)");


		// 共有するときの発射元(2×2 内)の巡回。4 フレームで全画素を 1 回ずつ発射元にする(対角を先に)。
		constexpr uint32_t kQuadOffsets[4][2]{ { 0, 0 }, { 1, 1 }, { 1, 0 }, { 0, 1 } };

		/** SSR の定数のうち、トレース以外(resolve / temporal)も使う共通部。 */
		[[nodiscard]] ssrgen::gSsrCB MakeBaseConstants(const RenderView& view, const uint32_t width, const uint32_t height,
			const float maxRoughness)
		{
			ssrgen::gSsrCB base{};
			base.viewProj = view.ViewProj();
			base.invViewProj = view.ViewProj().InverseFast();
			base.invViewProjUnjittered = view.UnjitteredViewProj().InverseFast(); // prevViewProj との再投影組
			base.prevViewProj = view.PrevViewProj();
			base.cameraPos = CameraPositionFromWorldToView(view.WorldToView());
			base.nearPlane = view.NearPlane();
			base.width = width;
			base.height = height;
			base.frameIndex = static_cast<uint32_t>(view.FrameIndex() % 64);
			base.stochastic = GCVarSsrStochastic.Get() != 0 ? 1u : 0u;
			base.maxRoughness = maxRoughness;
			base.velocitySrv = rhi::InvalidBindlessIndex; // 読むパス(trace / temporal)だけが有効 index を入れる(ゼロ初期化は有効 index 0)
			return base;
		}

		[[nodiscard]] rhi::BufferDesc RawBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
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
		_clearRaysPipeline = makeComputePipeline("CsSsrClearRays", u8"SsrClearRaysPipeline");
		_classifyPipeline = makeComputePipeline("CsSsrClassify", u8"SsrClassifyPipeline");
		_buildRayArgsPipeline = makeComputePipeline("CsSsrBuildRayArgs", u8"SsrBuildRayArgsPipeline");
		_tracePipeline = makeComputePipeline("CsSsrTrace", u8"SsrTracePipeline");
		_resolvePipeline = makeComputePipeline("CsSsrResolve", u8"SsrResolvePipeline");
		_temporalPipeline = makeComputePipeline("CsSsrTemporal", u8"SsrTemporalPipeline");
		_copyColorPipeline = makeComputePipeline("CsSsrCopyColor", u8"SsrCopyColorPipeline");
	}

	RGTextureHandle SsrPass::AddPasses(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const uint32_t width, const uint32_t height,
		HistoryTexture& colorHistory, HistoryTexture& ssrHistory)
	{
		_lastRayArgs = {};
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
		ssrgen::gSsrCB base{ MakeBaseConstants(view, width, height, GCVarSsrMaxRoughness.Get()) };
		base.hzbWidth = HzbPass::HalfDimension(width);
		base.hzbHeight = HzbPass::HalfDimension(height);
		base.hzbMipCount = HzbPass::ComputeLevelCount(width, height);
		base.thickness = (std::max)(GCVarSsrThickness.Get(), 0.01f);
		base.maxSteps = static_cast<uint32_t>(std::clamp(GCVarSsrMaxSteps.Get(), 8, 256));
		base.quadShareRoughness = GCVarSsrQuadShareRoughness.Get();
		const uint32_t* quadOffset{ kQuadOffsets[view.FrameIndex() % 4] };
		base.quadOffsetX = quadOffset[0];
		base.quadOffsetY = quadOffset[1];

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
		// ヒットレコード 2 枚: {交点の色, 信頼度}(fp16)と {交点の world, pdf}。交点の world は **fp32** で持つ
		// (fp16 の位置は遠景で数 cm〜数十 cm 丸まり、resolve の重み = 交点への方向が画素ごとにぶれて火花状のノイズになる)。
		const RGTextureHandle intersect{ graph.CreateTexture(u8"SsrHitColor", makeTermDesc()) };
		rhi::TextureDesc hitWorldDesc{ makeTermDesc() };
		hitWorldDesc.format = rhi::TextureFormat::R32G32B32A32_Float;
		const RGTextureHandle hitWorld{ graph.CreateTexture(u8"SsrHitWorld", hitWorldDesc) };
		// ---- 0. 分類: 2×2 ごとにトレースするレイを一覧へ積む(要らない画素のレコードは空にする)。 ----
		// 一覧は最悪 1 画素 1 本。{レイ数, グループ数 X, Y, 1} の後ろ 3 語がそのまま DispatchIndirect の引数。
		const RGBufferHandle rayList{ graph.CreateBuffer(u8"SsrRayList",
			RawBufferDesc(static_cast<uint64_t>(width) * height * 4, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource)) };
		const RGBufferHandle rayArgs{ graph.CreateBuffer(u8"SsrRayArgs",
			RawBufferDesc(16, rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::Indirect
				| rhi::BufferUsage::CopySrc)) };
		_lastRayArgs = rayArgs;
		struct RayArgsPassData
		{
			RGBufferWriteAccess rayArgs{};
		};
		(void)graph.AddComputePass<RayArgsPassData>(u8"SsrClearRays",
			[&](ComputePassBuilder& builder, RayArgsPassData& data)
			{
				data.rayArgs = builder.Write(rayArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _clearRaysPipeline, base](
				const RenderGraphRegistry& registry, const RayArgsPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		struct ClassifyPassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureUAV intersect{};
			RGBufferWriteAccess rayList{};
			RGBufferWriteAccess rayArgs{};
		};
		const uint32_t quadGroupsX{ ((width + 1) / 2 + 7) / 8 };
		const uint32_t quadGroupsY{ ((height + 1) / 2 + 7) / 8 };
		(void)graph.AddComputePass<ClassifyPassData>(u8"SsrClassify",
			[&](ComputePassBuilder& builder, ClassifyPassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.intersect = builder.Write(graph.CreateUAV(intersect));
				data.rayList = builder.Write(rayList, rhi::PipelineAccess::UavCompute);
				data.rayArgs = builder.ReadWrite(rayArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _classifyPipeline, base, quadGroupsX, quadGroupsY](
				const RenderGraphRegistry& registry, const ClassifyPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				constants.rayListUav = registry.GetUavIndex(data.rayList);
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(quadGroupsX, quadGroupsY, 1);
			});

		(void)graph.AddComputePass<RayArgsPassData>(u8"SsrBuildRayArgs",
			[&](ComputePassBuilder& builder, RayArgsPassData& data)
			{
				data.rayArgs = builder.ReadWrite(rayArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _buildRayArgsPipeline, base](
				const RenderGraphRegistry& registry, const RayArgsPassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.rayArgsUav = registry.GetUavIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		// ---- 1. トレース(一覧のレイだけ・間接ディスパッチ。VNDF レイ + Hi-Z 走査)。 ----
		struct TracePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV hzb{};
			RGTextureUAV intersect{};
			RGTextureUAV hitWorld{};
			RGTextureSRV prevColor{};
			RGTextureSRV velocity{}; // 交点の前フレーム色の再投影(無効 = カメラ再投影のみ)
			RGBufferReadAccess rayList{};
			RGBufferReadAccess rayArgs{};
		};
		(void)graph.AddComputePass<TracePassData>(u8"SsrTrace",
			[&](ComputePassBuilder& builder, TracePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.hzb = builder.Read(graph.CreateSRV(hzb));
				data.intersect = builder.ReadWrite(graph.CreateUAV(intersect)); // 部分更新(分類が空にした画素はそのまま)
				data.hitWorld = builder.ReadWrite(graph.CreateUAV(hitWorld));  // 部分更新(信頼度 0 の画素は読まれない)
				data.prevColor = builder.Read(graph.CreateSRV(_frameColorHistory.prev));
				if (inputs.velocity.IsValid())
				{
					data.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
				}
				data.rayList = builder.Read(rayList, rhi::PipelineAccess::SrvCompute);
				data.rayArgs = builder.Read(rayArgs, rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::IndirectArgs);
			},
			[device = &_device, pipeline = _tracePipeline, base](
				const RenderGraphRegistry& registry, const TracePassData& data, rhi::CommandContext& ctx)
			{
				ssrgen::gSsrCB constants{ base };
				constants.depthSrv = registry.GetSrvIndex(data.depth);
				constants.normalSrv = registry.GetSrvIndex(data.normal);
				constants.rmSrv = registry.GetSrvIndex(data.rm);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				constants.intersectUav = registry.GetUavIndex(data.intersect);
				constants.hitWorldUav = registry.GetUavIndex(data.hitWorld);
				constants.prevColorSrv = registry.GetSrvIndex(data.prevColor);
				constants.velocitySrv = data.velocity.IsValid() ? registry.GetSrvIndex(data.velocity) : rhi::InvalidBindlessIndex;
				constants.rayListSrv = registry.GetSrvIndex(data.rayList);
				constants.rayArgsSrv = registry.GetSrvIndex(data.rayArgs);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.rayArgs), 4); // 先頭語はレイ数・後ろ 3 語が引数
			});

		return AddResolveAndTemporal(graph, view, inputs, intersect, hitWorld, width, height, ssrHistory, base.maxRoughness);
	}

	RGTextureHandle SsrPass::AddResolveAndTemporal(RenderGraph& graph, const RenderView& view,
		const SsrInputs& inputs, const RGTextureHandle intersect, const RGTextureHandle hitWorld,
		const uint32_t width, const uint32_t height, HistoryTexture& history, const float maxRoughness)
	{
		ssrgen::gSsrCB base{ MakeBaseConstants(view, width, height, maxRoughness) };
		rhi::TextureDesc termDesc{};
		termDesc.width = width;
		termDesc.height = height;
		termDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		termDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle resolved{ graph.CreateTexture(u8"SsrResolved", termDesc) };
		const HistoryTextureHandles ssrHistoryHandles{ history.Import(graph, termDesc, view.HistoryKey()) };
		base.historyValid = ssrHistoryHandles.valid ? 1u : 0u;

		const uint32_t groupsX{ (width + 7) / 8 };
		const uint32_t groupsY{ (height + 7) / 8 };

		// ---- 2. 近傍レイ再利用(交点の色はトレースが取得済み)。 ----
		struct ResolvePassData
		{
			RGTextureSRV depth{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV intersect{};
			RGTextureSRV hitWorld{};
			RGTextureUAV resolved{};
		};
		(void)graph.AddComputePass<ResolvePassData>(u8"SsrResolve",
			[&](ComputePassBuilder& builder, ResolvePassData& data)
			{
				data.depth = builder.Read(graph.CreateSRV(inputs.depth));
				data.normal = builder.Read(graph.CreateSRV(inputs.normal));
				data.rm = builder.Read(graph.CreateSRV(inputs.roughnessMetallic));
				data.intersect = builder.Read(graph.CreateSRV(intersect));
				data.hitWorld = builder.Read(graph.CreateSRV(hitWorld));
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
				constants.hitWorldSrv = registry.GetSrvIndex(data.hitWorld);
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
			RGTextureSRV velocity{}; // 反射面の履歴の再投影(無効 = カメラ再投影のみ)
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
					if (inputs.velocity.IsValid())
					{
						data.velocity = builder.Read(graph.CreateSRV(inputs.velocity));
					}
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
				constants.velocitySrv = data.velocity.IsValid() ? registry.GetSrvIndex(data.velocity) : rhi::InvalidBindlessIndex;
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
