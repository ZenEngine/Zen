#include "MeshletCullPass.h"
#include <ZnRenderer/PsoCache.h>
#include "MeshletScene.h"
#include <ZnCore/Math/Vector4.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <Passes/MeshletCull.CsMeshletCull.g.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstring>

namespace zen
{
	namespace
	{
		using MeshletCullConstants = generated::targets::windows_dx12::gMeshletCullCB;

		// counters = uint × 8(MeshletCullOutputs::counters のコメント。byte16 = HW 担当の数)。
		constexpr uint64_t kCountersBytes{ 32 };
		// ブロック(64 スロット)ごとの {HW 担当の数, SW 担当の数}(走査の後は各区画の排他プレフィックス)。
		constexpr uint64_t kBlockSumsStride{ 8 };

		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshletCull, Info, All);

		// シェーダの kDispatchTileWidth(ZnShaders.Scene.MeshletGpuScene)と一致(2D タイル化 dispatch)。
		constexpr uint32_t kDispatchTileWidth{ 4096 };

		// カリングの中間バッファは全部 raw(RWByteAddressBuffer)+GPU 専用。
		constexpr rhi::BufferUsage kUavSrv{ rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess };

		[[nodiscard]] rhi::BufferDesc MakeRawBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = sizeInBytes;
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}
	}

	void DispatchTiled2D(rhi::CommandContext& ctx, const uint32_t groupCount)
	{
		const uint32_t x{ (std::min)(groupCount, kDispatchTileWidth) };
		const uint32_t y{ (groupCount + kDispatchTileWidth - 1) / kDispatchTileWidth };
		ctx.Dispatch(x, (std::max)(y, 1u), 1);
	}

	namespace
	{
		// 階層カリング(Docs/Design/MeshletHierarchyCull.md)のパイプライン。
		struct HierarchyPipelines final
		{
			rhi::PipelineHandle countersClear{};
			rhi::PipelineHandle traverse{};
			rhi::PipelineHandle args{};
			rhi::PipelineHandle candidateClear{};
			rhi::PipelineHandle expand{};
		};

		// ビュー 1 つ分の入出力。入力はカリングの既存のバッファ、出力(workList / hierCounters)は AddHierarchyPasses が作る。
		struct HierarchyViewIo final
		{
			RGBufferHandle counters{};
			RGBufferHandle visibleInstances{};
			RGBufferHandle candidateList{};
			RGBufferHandle deferredList{};  // 二相のときだけ
			RGBufferHandle blockSums{};
			RGBufferHandle meshDispatchArgs{};
			RGBufferHandle cullDispatchArgs{};
			RGBufferHandle cascadeFit{};    // GPU フィットのときだけ(ortho の lodScale をフィットバッファから読む)
			RGBufferHandle workList{};
			RGBufferHandle hierCounters{};
		};

		constexpr uint32_t kMaxHierarchyViews{ 8 }; // MeshletCullPass::kMaxMultiViews と同じ

		/**
		* 木の経路のパスを積む(ビューごとに 1 回ずつ、ステージごとに 1 パス): カウンタの初期化 → 走査 → 引数(展開・クリア)→
		* クリア → 展開 → 引数(判定)。判定のパス(CsMeshletCullWork)は呼び出し側が積む。bases[v].hierarchyListCapacity を使う。
		*/
		void AddHierarchyPasses(rhi::Device& device, const HierarchyPipelines& pipelines, RenderGraph& graph, const MeshletScene& scene,
			const Span<const MeshletCullConstants> bases, HierarchyViewIo* io, const uint32_t viewCount, const bool multi)
		{
			RGBufferHandle leafList[kMaxHierarchyViews]{};
			RGBufferHandle expandArgs[kMaxHierarchyViews]{};
			RGBufferHandle clearArgs[kMaxHierarchyViews]{};
			for (uint32_t v{ 0 }; v < viewCount; ++v)
			{
				const uint64_t listBytes{ (std::max)(uint64_t{ bases[v].hierarchyListCapacity }, uint64_t{ 1 }) * 8 };
				io[v].hierCounters = graph.CreateBuffer(u8"MeshletHierarchyCounters", MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::CopySrc));
				io[v].workList = graph.CreateBuffer(u8"MeshletHierarchyWork", MakeRawBufferDesc(listBytes, kUavSrv));
				leafList[v] = graph.CreateBuffer(u8"MeshletHierarchyLeaves", MakeRawBufferDesc(listBytes, kUavSrv));
				expandArgs[v] = graph.CreateBuffer(u8"MeshletHierarchyExpandArgs", MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect));
				clearArgs[v] = graph.CreateBuffer(u8"MeshletHierarchyClearArgs", MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect));
			}

			struct ClearCountersData final
			{
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ClearCountersData>(multi ? u8"MeshletHierarchyCountersClearMulti" : u8"MeshletHierarchyCountersClear",
				[&](ComputePassBuilder& builder, ClearCountersData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.counters[v] = builder.Write(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = pipelines.countersClear, bases, viewCount](
					const RenderGraphRegistry& registry, const ClearCountersData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.hierCountersUav = registry.GetUavIndex(data.counters[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});

			struct TraverseData final
			{
				RGBufferReadAccess visibleInstances[kMaxHierarchyViews]{};
				RGBufferReadAccess cullCounters[kMaxHierarchyViews]{}; // 予約総数(判定する範囲の外のインスタンスを走査しない)
				RGBufferReadAccess cascadeFit[kMaxHierarchyViews]{};
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess leaves[kMaxHierarchyViews]{};
				RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload → 読み edge)
				RGBufferReadAccess sceneMeshes{};
			};
			graph.AddComputePass<TraverseData>(multi ? u8"MeshletHierarchyTraverseMulti" : u8"MeshletHierarchyTraverse",
				[&](ComputePassBuilder& builder, TraverseData& data)
				{
					data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.visibleInstances[v] = builder.Read(io[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
						data.cullCounters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						if (io[v].cascadeFit.IsValid())
						{
							data.cascadeFit[v] = builder.Read(io[v].cascadeFit, rhi::PipelineAccess::SrvCompute);
						}
						data.counters[v] = builder.ReadWrite(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.leaves[v] = builder.Write(leafList[v], rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = pipelines.traverse, bases, viewCount](
					const RenderGraphRegistry& registry, const TraverseData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
						constants.countersSrv = registry.GetSrvIndex(data.cullCounters[v]);
						if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
						constants.hierCountersUav = registry.GetUavIndex(data.counters[v]);
						constants.leafListUav = registry.GetUavIndex(data.leaves[v]);
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, constants.instanceCount); // 1 グループ = 1 インスタンス(段の根 → 残った段の葉を手分け)
					}
				});

			struct ArgsData final
			{
				RGBufferReadAccess counters[kMaxHierarchyViews]{};
				RGBufferReadAccess hierCounters[kMaxHierarchyViews]{};
				RGBufferWriteAccess expandArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess clearArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess meshArgs[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ArgsData>(multi ? u8"MeshletHierarchyArgsMulti" : u8"MeshletHierarchyArgs",
				[&](ComputePassBuilder& builder, ArgsData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.counters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.hierCounters[v] = builder.Read(io[v].hierCounters, rhi::PipelineAccess::SrvCompute);
						data.expandArgs[v] = builder.Write(expandArgs[v], rhi::PipelineAccess::UavCompute);
						data.clearArgs[v] = builder.Write(clearArgs[v], rhi::PipelineAccess::UavCompute);
						// 詰めが生存数で上書きする(ReadWrite で順序を保つ)。
						data.meshArgs[v] = builder.ReadWrite(io[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = pipelines.args, bases, viewCount](
					const RenderGraphRegistry& registry, const ArgsData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.argsMode = 0u;
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.hierCountersSrv = registry.GetSrvIndex(data.hierCounters[v]);
						constants.expandArgsUav = registry.GetUavIndex(data.expandArgs[v]);
						constants.clearArgsUav = registry.GetUavIndex(data.clearArgs[v]);
						constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshArgs[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});

			struct ClearData final
			{
				RGBufferReadAccess args[kMaxHierarchyViews]{};
				RGBufferReadAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess candidates[kMaxHierarchyViews]{};
				RGBufferWriteAccess deferred[kMaxHierarchyViews]{};
				RGBufferWriteAccess blockSums[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ClearData>(multi ? u8"MeshletCandidateClearMulti" : u8"MeshletCandidateClear",
				[&](ComputePassBuilder& builder, ClearData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.args[v] = builder.Read(clearArgs[v], rhi::PipelineAccess::IndirectArgs);
						data.counters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.candidates[v] = builder.Write(io[v].candidateList, rhi::PipelineAccess::UavCompute);
						if (io[v].deferredList.IsValid())
						{
							data.deferred[v] = builder.Write(io[v].deferredList, rhi::PipelineAccess::UavCompute);
						}
						if (io[v].blockSums.IsValid())
						{
							data.blockSums[v] = builder.Write(io[v].blockSums, rhi::PipelineAccess::UavCompute);
						}
					}
				},
				[device = &device, pipeline = pipelines.candidateClear, bases, viewCount](
					const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.visibleListUav = registry.GetUavIndex(data.candidates[v]);
						constants.deferredEnabled = data.deferred[v].IsValid() ? 1u : 0u;
						constants.deferredListUav = data.deferred[v].IsValid() ? registry.GetUavIndex(data.deferred[v]) : 0u;
						constants.countLiveInCull = data.blockSums[v].IsValid() ? 1u : 0u;
						constants.blockSumsUav = data.blockSums[v].IsValid() ? registry.GetUavIndex(data.blockSums[v]) : 0u;
						UploadPassConstants(*device, ctx, constants);
						ctx.DispatchIndirect(registry.GetBuffer(data.args[v]), 0);
					}
				});

			struct ExpandData final
			{
				RGBufferReadAccess args[kMaxHierarchyViews]{};
				RGBufferReadAccess leaves[kMaxHierarchyViews]{};
				RGBufferReadAccess visibleInstances[kMaxHierarchyViews]{};
				RGBufferReadAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess hierCounters[kMaxHierarchyViews]{};
				RGBufferWriteAccess work[kMaxHierarchyViews]{};
				RGBufferReadAccess sceneInstances{};
				RGBufferReadAccess sceneMeshes{};
			};
			graph.AddComputePass<ExpandData>(multi ? u8"MeshletHierarchyExpandMulti" : u8"MeshletHierarchyExpand",
				[&](ComputePassBuilder& builder, ExpandData& data)
				{
					data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.args[v] = builder.Read(expandArgs[v], rhi::PipelineAccess::IndirectArgs);
						data.leaves[v] = builder.Read(leafList[v], rhi::PipelineAccess::SrvCompute);
						data.visibleInstances[v] = builder.Read(io[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
						data.counters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.hierCounters[v] = builder.ReadWrite(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.work[v] = builder.Write(io[v].workList, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = pipelines.expand, bases, viewCount](
					const RenderGraphRegistry& registry, const ExpandData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.leafListSrv = registry.GetSrvIndex(data.leaves[v]);
						constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.hierCountersUav = registry.GetUavIndex(data.hierCounters[v]); // 葉の数を読み、仕事の数を足す
						constants.workListUav = registry.GetUavIndex(data.work[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.DispatchIndirect(registry.GetBuffer(data.args[v]), 0);
					}
				});

			struct CullArgsData final
			{
				RGBufferReadAccess hierCounters[kMaxHierarchyViews]{};
				RGBufferWriteAccess cullArgs[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<CullArgsData>(multi ? u8"MeshletHierarchyCullArgsMulti" : u8"MeshletHierarchyCullArgs",
				[&](ComputePassBuilder& builder, CullArgsData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.hierCounters[v] = builder.Read(io[v].hierCounters, rhi::PipelineAccess::SrvCompute);
						data.cullArgs[v] = builder.Write(io[v].cullDispatchArgs, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = pipelines.args, bases, viewCount](
					const RenderGraphRegistry& registry, const CullArgsData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.argsMode = 1u;
						constants.hierCountersSrv = registry.GetSrvIndex(data.hierCounters[v]);
						constants.cullDispatchArgsUav = registry.GetUavIndex(data.cullArgs[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});
		}
	}


	void BuildMeshletFrustumPlanes(const Matrix44f& viewProj, float outPlanes[6][4])
	{
		// 抽出そのものは数学(ZnCore/Math/Frustum.h)。ここは **GPU 定数レイアウトへの書き出し**だけ
		// (シェーダは 6 枚をループするので並び順に依存しない)。
		// メイン描画は **reverse-Z**(影の標準 Z 用に別の規約があるので、コンパイル時に明示する)。
		const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Reversed>(viewProj) };
		for (int32_t i = 0; i < Frustum::Count; ++i)
		{
			frustum.GetPlane(static_cast<Frustum::PlaneIndex>(i)).Store(outPlanes[i]);
		}
	}

	void BuildMeshletFrustumPlanesStandardZ(const Matrix44f& viewProj, float outPlanes[6][4])
	{
		// シャドウのライト空間は**標準 Z**(near→0。CSM ortho / スポット・ポイント透視とも)。
		const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Standard>(viewProj) };
		for (int32_t i = 0; i < Frustum::Count; ++i)
		{
			frustum.GetPlane(static_cast<Frustum::PlaneIndex>(i)).Store(outPlanes[i]);
		}
	}

	void BuildMeshletShadowFrustumPlanes(const Matrix44f& viewProj, float outPlanes[6][4])
	{
		BuildMeshletFrustumPlanesStandardZ(viewProj, outPlanes);
		// near 平面(index 4)を常時通過へ(法線 0・w 大 = どの球も dot+w >= -r を満たす)。
		// パンケーキング(ラスタの depth clamp)が near 手前のキャスターを描く契約とカリングを一致させる。
		outPlanes[4][0] = 0.0f;
		outPlanes[4][1] = 0.0f;
		outPlanes[4][2] = 0.0f;
		outPlanes[4][3] = 1.0e30f;
	}

	MeshletCullPass::MeshletCullPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.MeshletCull", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_visibleListClearPipeline = makeComputePipeline("CsMeshletVisibleListClear", u8"MeshletVisibleListClear");
		_instanceCullPipeline = makeComputePipeline("CsInstanceCull", u8"MeshletInstanceCull");
		_scanPipeline = makeComputePipeline("CsMeshletCullScan", u8"MeshletCullScan");
		_countersClearPipeline = makeComputePipeline("CsMeshletCountersClear", u8"MeshletCountersClear");
		_slotFillPipeline = makeComputePipeline("CsMeshletSlotFill", u8"MeshletSlotFill");
		_hierarchyCountersClearPipeline = makeComputePipeline("CsMeshletHierarchyCountersClear", u8"MeshletHierarchyCountersClear");
		_hierarchyTraversePipeline = makeComputePipeline("CsMeshletHierarchyTraverse", u8"MeshletHierarchyTraverse");
		_hierarchyArgsPipeline = makeComputePipeline("CsMeshletHierarchyArgs", u8"MeshletHierarchyArgs");
		_candidateClearPipeline = makeComputePipeline("CsMeshletCandidateClear", u8"MeshletCandidateClear");
		_hierarchyExpandPipeline = makeComputePipeline("CsMeshletHierarchyExpand", u8"MeshletHierarchyExpand");
		_meshletCullWorkPipeline = makeComputePipeline("CsMeshletCullWork", u8"MeshletCullWork");
		_meshletCullPipeline = makeComputePipeline("CsMeshletCull", u8"MeshletCull");
		_deferredCullPipeline = makeComputePipeline("CsDeferredCull", u8"MeshletDeferredCull");
		_compactScanPipeline = makeComputePipeline("CsMeshletCompactScan", u8"MeshletCompactScan");
		_compactScatterPipeline = makeComputePipeline("CsMeshletCompactScatter", u8"MeshletCompactScatter");
	}

	MeshletCullPass::~MeshletCullPass()
	{
	}

	namespace
	{
		// メッシュのページストリーミングの定数(Docs/Design/MeshStreaming.md §5)。ストリーマが無ければ常駐表は無効
		// (ページ化メッシュは根だけで描く)。使用 / 要求リストはビューごとにパスの中で決める(既定 = 出さない)。
		// 生成構造体はゼロ初期化 = index 0 が有効値なので、無効は明示する。
		void ApplyStreamingConstants(MeshletCullConstants& base, const MeshletScene& scene)
		{
			const MeshStreamer* const streamer{ scene.Streamer() };
			const bool available{ streamer != nullptr && streamer->IsAvailable() };
			base.pageResidencySrv = available ? streamer->ResidencySrv() : 0xFFFFFFFFu;
			base.pageStampUav = available ? streamer->StampUav() : 0xFFFFFFFFu;
			base.streamingFrame = available ? streamer->FeedbackFrame() : 1u;
			base.useListUav = 0xFFFFFFFFu;
			base.requestListUav = 0xFFFFFFFFu;
			base.useListCapacity = 0;
			base.requestListCapacity = 0;
			// 植生の風の振幅の上界(境界の膨張・法錐の無効化)。ビューによらずシーンの値(全判定で同じ膨張を使う)。
			base.foliageWindBound = scene.FoliageWindAmplitudeBound();
		}

		// プールと常駐表の読み(順序フック。async compute のカリングでもストリーミングのコピー → 読みの待ちを張る)。
		struct StreamingReads final
		{
			RGBufferReadAccess pool{};
			RGBufferReadAccess residency{};
		};
		void DeclareStreamingReads(ComputePassBuilder& builder, RenderGraph& graph, const MeshletScene& scene, StreamingReads& out)
		{
			const MeshStreamer* const streamer{ scene.Streamer() };
			if (streamer == nullptr || !streamer->IsAvailable())
			{
				return;
			}
			out.pool = builder.Read(streamer->PoolHandle(graph), rhi::PipelineAccess::SrvCompute);
			out.residency = builder.Read(streamer->ResidencyHandle(graph), rhi::PipelineAccess::SrvCompute);
		}

		void AddStreamingUploads(RenderGraph& graph, const MeshletScene& scene)
		{
			if (MeshStreamer* const streamer{ scene.Streamer() })
			{
				streamer->AddUploadPasses(graph); // グラフごとに 1 回(カリングより前)
			}
		}
	}

	MeshletCullOutputs MeshletCullPass::AddPasses(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullViewParams& view)
	{
		MeshletCullOutputs outputs{};
		if (scene.InstanceCount() == 0 || scene.VisibleMeshletCapacity() == 0)
		{
			return outputs; // 空シーン: 消費側は capacity 0 でスキップする
		}
		// 永続 GPU シーンの差分コピーを**必ずカリングより前に**流す(呼び忘れの構造的防止。
		// RenderPipeline も明示的に呼ぶが、差分ゼロの二重呼びは no-op)。GPU 反映は論理的に
		// 非破壊(CPU ミラーが正本)なので const 契約の例外として const_cast する。
		const_cast<MeshletScene&>(scene).FlushUploads(graph);
		AddStreamingUploads(graph, scene);
		outputs.capacity = scene.VisibleMeshletCapacity();


		// counters は末尾で count buffer(IndirectArgs)としても読まれるため Indirect も付ける。
		outputs.counters = graph.CreateBuffer(u8"MeshletCounters",
			MakeRawBufferDesc(kCountersBytes, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
		outputs.visibleInstances = graph.CreateBuffer(u8"MeshletVisibleInstances",
			MakeRawBufferDesc(static_cast<uint64_t>(scene.InstanceCount()) * 16, kUavSrv | rhi::BufferUsage::CopySrc));
		// 疎の候補リスト(カリングが予約スロットへ直接書く)。compaction 有効時はこの後の 3 パスで
		// 密リストへ詰め、outputs.visibleList はそちらを指す(消費側は形式不変で透過)。
		const RGBufferHandle candidateList{ graph.CreateBuffer(u8"MeshletCandidateList",
			MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc)) };
		outputs.visibleList = candidateList; // 既定=疎(compaction 時に下で密リストへ差し替え)
		// dispatch args は **1 コマンド**(D3D12_DISPATCH_MESH_ARGUMENTS = グループ数 xyz)。スキャンが書く。
		outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgs",
			MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
		// CsMeshletCull(スロット中心=1スレッド1スロット)用の dispatch 引数。スキャンが書く。
		const RGBufferHandle cullDispatchArgs{ graph.CreateBuffer(u8"MeshletCullDispatchArgs",
			MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect)) };
		// debug: per-slot occluded フラグ(occlusionDebug 時のみ書き込む。可視化用)。
		outputs.occludedFlags = graph.CreateBuffer(u8"MeshletOccludedFlags",
			MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kUavSrv | rhi::BufferUsage::CopySrc));
		// debug: occlusion 判定の集計(固定 256B。occlusionDebug 時のみ。CPU が readback してログ)。
		outputs.occlusionProbe = graph.CreateBuffer(u8"MeshletOcclusionProbe",
			MakeRawBufferDesc(256, kUavSrv | rhi::BufferUsage::CopySrc));
		// 二相 render-once: 相1 で occluded だったクラスタの退避先(相2 が hzb1 再判定する)。
		const bool twoPhaseDeferred{ view.twoPhaseDeferred && view.occlusionEnabled && view.hzb.IsValid() };
		if (twoPhaseDeferred)
		{
			outputs.deferredList = graph.CreateBuffer(u8"MeshletDeferredList",
				MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc));
		}
		// ハイブリッド SW/HW 分類(uint/slot)。カリングが1回だけ判定し、両ラスタは読むだけ。
		const bool hybridClassify{ view.swPixelThreshold > 0.0f };
		RGBufferHandle sparseSlotClass{};
		if (hybridClassify)
		{
			sparseSlotClass = graph.CreateBuffer(u8"MeshletSlotClass",
				MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kUavSrv));
			outputs.slotClass = sparseSlotClass; // compaction 時に下で密版へ差し替え
		}

		// **スロット詰め(compaction)**: occlusionDebug 以外は常に有効(occludedFlags が疎 index 前提のため
		// debug のみ疎リスト直ラスタ)。二相も対応済み: 相1は通常の詰め、相2の復活分は AddDeferredCullPass の
		// 追記詰め(compactAppendMode)が同じ密リストの末尾([n1, n1+n2))へ載せる = payload スロット空間が
		// 一本化され、リゾルブは密リストだけを読む。
		// DAG は可視インスタンスの全クラスタを予約する(cut は一部)ため、詰めないと空グループ起動が
		// 実描画の数倍になる。
		const bool compact{ !(view.occlusionEnabled && view.hzb.IsValid() && view.occlusionDebug) };
		RGBufferHandle blockSums{};
		RGBufferHandle compactedList{};
		RGBufferHandle compactedClass{};
		if (compact)
		{
			const uint32_t numBlocks{ (outputs.capacity + 63) / 64 };
			blockSums = graph.CreateBuffer(u8"MeshletCompactBlockSums",
				MakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kUavSrv));
			compactedList = graph.CreateBuffer(u8"MeshletVisibleList",
				MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc));
			if (hybridClassify)
			{
				compactedClass = graph.CreateBuffer(u8"MeshletSlotClassCompacted",
					MakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kUavSrv | rhi::BufferUsage::CopySrc));
				// 2 区画(HW 担当 → SW 担当)に詰めて、区画ごとの起動引数を出す。
				outputs.hwDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsHw",
					MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				outputs.swDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsSw",
					MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
			}
		}
		// DispatchMesh のグループ総数上限(2^22)。起動数はシェーダが TiledDispatchMeshArgs で頭打ちにする(超えた引数は未定義の動作)。
		// 詰める経路(既定)が起動するのは**カリング後の生存クラスタ数**で、予約数(capacity)ではない = 予約が上限を超えても
		// 生存数が上限以下なら何も欠けない(UeSceneComparison_Findings.md F-017)。詰めない経路(occlusionDebug)だけは
		// 予約スロット全部を起動するので、予約が上限を超えた分が実際に描かれない。
		if (outputs.capacity > (1u << 22))
		{
			static bool loggedOnce{ false };
			if (!loggedOnce)
			{
				loggedOnce = true;
				if (compact)
				{
					ZEN_LOG(LogMeshletCull, Info,
						u8"[MeshletCull] 予約 capacity={Capacity} が DispatchMesh の総数上限 2^22 を超える。起動するのは生存クラスタ数"
						u8"(それが上限を超えた分だけ描かれない)",
						outputs.capacity);
				}
				else
				{
					ZEN_LOG(LogMeshletCull, Warning,
						u8"[MeshletCull] 詰めない経路(occlusionDebug)で予約 capacity={Capacity} が DispatchMesh の総数上限 2^22 を超過"
						u8"(超過分は描かれない)",
						outputs.capacity);
				}
			}
		}

		// 全エントリ共有の定数(SRV/UAV index は execute 時に確定するので、共通部だけ先に充填)。
		MeshletCullConstants base{};
		std::memcpy(base.frustumPlanes, view.frustumPlanes, sizeof(base.frustumPlanes));
		base.cameraPos = view.cameraPos;
		base.instanceCount = scene.InstanceCount();
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.prevInstancesSrv = scene.PrevTransformsSrv(); // occlusion の前フレーム空間判定(動体対応)
		base.visibleMeshletCapacity = outputs.capacity;
		base.lodScale = view.lodScale;
		base.lodPixelThreshold = view.lodPixelThreshold;
		base.swPixelThreshold = hybridClassify ? view.swPixelThreshold : 0.0f;
		base.partitionByRasterClass = outputs.hwDispatchArgs.IsValid() ? 1u : 0u; // hybrid かつ詰める経路
		// Masked 統合: 除外フラグ(シャドウビュー = hasMasked 除外)と、SW/hybrid 分類の HW 強制用の
		// スロットテーブル。masked が無ければ hasMaskedBuckets=0 でスロットを読まない。
		base.excludeFlagsMask = view.excludeFlagsMask;
		base.minContributionPx = view.minContributionPx;
		base.swClustersPerGroup = view.swClustersPerGroup;
		base.slotsSrv = scene.SlotsSrv();
		base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
		base.hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u; // TwoSided スロットはコーンで落とさない
		base.orthoLod = view.orthoLod ? 1u : 0u;             // シャドウカスケード/正射影ビュー = 距離不変 LOD
		base.viewForward = view.viewForward;                  // 平行投影のコーンカリング視線
		base.coneCullEnabled = view.coneCullEnabled ? 1u : 0u; // シャドウ = コーン無効(片面キャスター)
		base.occlusionOrtho = view.occlusionOrtho ? 1u : 0u;  // シャドウ = ortho 標準 Z の HZB 判定
		base.occlusionCurrentFrame = view.occlusionCurrentFrame ? 1u : 0u; // 受光面の再投影 = 今フレームの HZB
		// 真 SDSM(GPU フィット): 平面/lodScale はフィットバッファから読む。SRV index はパス内で確定
		// (下で Read)。0xFFFFFFFF = 無効(生成構造体はゼロ初期化なので明示必須。0 は有効な index)。
		const bool cascadeFit{ view.cascadeFit.IsValid() };
		base.cascadeFitSrv = 0xFFFFFFFFu;
		base.cascadeFitOffsetBytes = view.cascadeFitOffsetBytes;
		// GPU オクルージョン(前フレーム Hi-Z)。hzb SRV index はパス内で確定する(下で Read)。
		const bool occlusion{ view.occlusionEnabled && view.hzb.IsValid() };
		std::memcpy(&base.prevViewProj, &view.prevViewProj, sizeof(base.prevViewProj));
		base.hzbWidth = view.hzbWidth;
		base.hzbHeight = view.hzbHeight;
		base.hzbMipCount = view.hzbMipCount;
		base.occlusionMinHzbTexels = view.occlusionMinHzbTexels;
		base.clusterLodEnabled = view.clusterLodEnabled ? 1u : 0u;
		base.deferredEnabled = twoPhaseDeferred ? 1u : 0u; // 二相: インスタンス単位 occlusion を止め meshlet で退避
		base.occlusionEnabled = occlusion ? 1u : 0u;
		// debug 可視化: occlusion が有効かつ debug 指定のときだけ「カリングせず判定を記録」する。
		const bool occlusionDebug{ occlusion && view.occlusionDebug };
		base.occlusionDebug = occlusionDebug ? 1u : 0u;
		ApplyStreamingConstants(base, scene);
		const MeshStreamingFeedback streamingFeedback{ view.streamingFeedback };
		MeshStreamer* const streamer{ scene.Streamer() };

		// 順序なしのスロット確保(深度だけのビュー。Docs/Design/MeshletUnorderedSlotAlloc.md): counters を 0 にしてから
		// CsInstanceCull が wave ごとのアトミックで確保し、スキャンの代わりに CsMeshletSlotFill が slotInstance と起動引数を書く。
		// 詰めない経路(occlusionDebug)は対象外。
		const bool unordered{ view.unorderedSlots && !occlusionDebug };
		base.unorderedSlots = unordered ? 1u : 0u;
		// 階層カリング(Docs/Design/MeshletHierarchyCull.md): 予約は今のまま、判定する仕事を木で絞る。詰める経路だけ。
		const bool hierarchy{ view.hierarchyCull != 0 && compact && !occlusionDebug };
		base.hierarchyMode = hierarchy ? 1u : 0u;
		base.hierarchyPrune = view.hierarchyCull == 1 ? 1u : 0u;
		base.hierarchyListCapacity = outputs.capacity + scene.InstanceCount();
		RGBufferHandle slotInstance{};
		if (unordered)
		{
			// スロット → インスタンスの表は順序なしの従来の判定だけ(木の経路は仕事の一覧がインスタンスを持つ)。
			// counters の初期化は木の経路でも要る(CsInstanceCull がアトミックで足す)。
			if (!hierarchy)
			{
				slotInstance = graph.CreateBuffer(u8"MeshletSlotInstance",
					MakeRawBufferDesc(static_cast<uint64_t>((std::max)(outputs.capacity, 1u)) * 4, kUavSrv));
			}
			struct CountersClearData
			{
				RGBufferWriteAccess counters{};
			};
			graph.AddComputePass<CountersClearData>(u8"MeshletCountersClear",
				[&](ComputePassBuilder& builder, CountersClearData& data)
				{
					data.counters = builder.Write(outputs.counters, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _countersClearPipeline, base](
					const RenderGraphRegistry& registry, const CountersClearData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.countersUav = registry.GetUavIndex(data.counters);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(1, 1, 1);
				});
		}

		struct InstanceCullPassData
		{
			RGBufferWriteAccess visibleInstances{};
			RGBufferWriteAccess counters{}; // 順序なしだけ(アトミックで予約総数を足す)
			RGTextureSRV hzb{};
			RGBufferReadAccess cascadeFit{};
			RGBufferReadAccess sceneInstances{};  // 順序フック(シェーダは bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			StreamingReads streaming{};
		};
		graph.AddComputePass<InstanceCullPassData>(u8"MeshletInstanceCull",
			[&](ComputePassBuilder& builder, InstanceCullPassData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.visibleInstances = builder.Write(outputs.visibleInstances, rhi::PipelineAccess::UavCompute);
				if (unordered) { data.counters = builder.ReadWrite(outputs.counters, rhi::PipelineAccess::UavCompute); }
				if (occlusion) { data.hzb = builder.Read(graph.CreateSRV(view.hzb)); }
				if (cascadeFit) { data.cascadeFit = builder.Read(view.cascadeFit, rhi::PipelineAccess::SrvCompute); }
			},
			[device = &_device, pipeline = _instanceCullPipeline, base](
				const RenderGraphRegistry& registry, const InstanceCullPassData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.visibleInstancesUav = registry.GetUavIndex(data.visibleInstances);
				if (data.counters.IsValid()) { constants.countersUav = registry.GetUavIndex(data.counters); }
				constants.hzbSrv = data.hzb.IsValid() ? registry.GetSrvIndex(data.hzb) : 0xFFFFFFFFu;
				if (data.cascadeFit.IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit); }
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (base.instanceCount + 63) / 64);
			});

		// インスタンス順のプレフィックス和(1 グループ並列): 可視インスタンスの base スロットと合計スロット数(counters)を
		// 決定的に確定する。スロットの決定性 = 深度タイの勝者の決定性 = 絵のフレーム安定性。
		// スキャンは counters と **単一の DispatchMesh 引数**(グループ数 = 合計スロット数)を確定する。
		struct ScanPassData
		{
			RGBufferWriteAccess visibleInstances{};
			RGBufferWriteAccess counters{};
			RGBufferWriteAccess meshDispatchArgs{};
			RGBufferWriteAccess cullDispatchArgs{};
		};
		struct SlotFillPassData
		{
			RGBufferReadAccess visibleInstances{};
			RGBufferReadAccess counters{};
			RGBufferWriteAccess slotInstance{};
			RGBufferWriteAccess meshDispatchArgs{};
			RGBufferWriteAccess cullDispatchArgs{};
		};
		if (unordered && hierarchy)
		{
			// 順序なし + 木: 先頭スロットは CsInstanceCull が書いた。起動引数は下の木の経路が書く(slotInstance は要らない)。
		}
		else if (unordered)
		{
			graph.AddComputePass<SlotFillPassData>(u8"MeshletSlotFill",
				[&](ComputePassBuilder& builder, SlotFillPassData& data)
				{
					data.visibleInstances = builder.Read(outputs.visibleInstances, rhi::PipelineAccess::SrvCompute);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::SrvCompute);
					data.slotInstance = builder.Write(slotInstance, rhi::PipelineAccess::UavCompute);
					data.meshDispatchArgs = builder.Write(outputs.meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					data.cullDispatchArgs = builder.Write(cullDispatchArgs, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _slotFillPipeline, base](
					const RenderGraphRegistry& registry, const SlotFillPassData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
					constants.countersSrv = registry.GetSrvIndex(data.counters);
					constants.slotInstanceUav = registry.GetUavIndex(data.slotInstance);
					constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs);
					constants.cullDispatchArgsUav = registry.GetUavIndex(data.cullDispatchArgs);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, (std::max)(base.instanceCount, 1u)); // 1 グループ = 1 インスタンス(0 件でもグループ 0 が引数を書く)
				});
		}
		else
		{
			graph.AddComputePass<ScanPassData>(u8"MeshletCullScan",
				[&](ComputePassBuilder& builder, ScanPassData& data)
				{
					data.visibleInstances = builder.ReadWrite(outputs.visibleInstances, rhi::PipelineAccess::UavCompute);
					data.counters = builder.Write(outputs.counters, rhi::PipelineAccess::UavCompute);
					data.meshDispatchArgs = builder.Write(outputs.meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					data.cullDispatchArgs = builder.Write(cullDispatchArgs, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = _scanPipeline, base](
					const RenderGraphRegistry& registry, const ScanPassData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.visibleInstancesUav = registry.GetUavIndex(data.visibleInstances);
					constants.countersUav = registry.GetUavIndex(data.counters);
					constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs);
					constants.cullDispatchArgsUav = registry.GetUavIndex(data.cullDispatchArgs);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(1, 1, 1);
				});
		}

		HierarchyViewIo hierarchyIo{};
		if (hierarchy)
		{
			hierarchyIo.counters = outputs.counters;
			hierarchyIo.visibleInstances = outputs.visibleInstances;
			hierarchyIo.candidateList = candidateList;
			hierarchyIo.deferredList = twoPhaseDeferred ? outputs.deferredList : RGBufferHandle{};
			hierarchyIo.blockSums = blockSums;
			hierarchyIo.meshDispatchArgs = outputs.meshDispatchArgs;
			hierarchyIo.cullDispatchArgs = cullDispatchArgs;
			hierarchyIo.cascadeFit = cascadeFit ? view.cascadeFit : RGBufferHandle{};
			const Span<MeshletCullConstants> hierarchyBases{ graph.AllocateFrameArray<MeshletCullConstants>(1) };
			hierarchyBases[0] = base;
			AddHierarchyPasses(_device, HierarchyPipelines{ _hierarchyCountersClearPipeline, _hierarchyTraversePipeline,
				_hierarchyArgsPipeline, _candidateClearPipeline, _hierarchyExpandPipeline }, graph, scene,
				Span<const MeshletCullConstants>{ hierarchyBases.data(), 1 }, &hierarchyIo, 1, false);
			outputs.hierarchyCounters = hierarchyIo.hierCounters;
		}

		// 全域クリアは occlusionDebug のときだけ(詰めずに疎リストを直にラスタするので全域が要る。遮蔽フラグと集計の初期化もここ)。
		// 通常の経路は積まない: 判定パスが予約スロットの全部へ必ず書き、詰めの走査が密リストの起動端数だけ空きマーカーで埋める
		// (Docs/Design/MeshletRevision.md B1-a)。
		struct VisibleListClearPassData
		{
			RGBufferWriteAccess visibleList{};
			RGBufferWriteAccess compactedList{};
			RGBufferWriteAccess deferredList{};
			RGBufferWriteAccess occludedFlags{};
			RGBufferWriteAccess occlusionProbe{};
		};
		if (occlusionDebug)
		{
			graph.AddComputePass<VisibleListClearPassData>(u8"MeshletVisibleListClear",
				[&](ComputePassBuilder& builder, VisibleListClearPassData& data)
				{
					data.visibleList = builder.Write(candidateList, rhi::PipelineAccess::UavCompute);
					// 密リストも空きでクリアする(生存数を超えるスロット/タイル端数グループの読みが
					// 空きマーカーで安全に no-op になるように)。
					if (compact) { data.compactedList = builder.Write(compactedList, rhi::PipelineAccess::UavCompute); }
					if (twoPhaseDeferred) { data.deferredList = builder.Write(outputs.deferredList, rhi::PipelineAccess::UavCompute); }
					if (occlusionDebug)
					{
						data.occludedFlags = builder.Write(outputs.occludedFlags, rhi::PipelineAccess::UavCompute);
						data.occlusionProbe = builder.Write(outputs.occlusionProbe, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _visibleListClearPipeline, base](
					const RenderGraphRegistry& registry, const VisibleListClearPassData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.visibleListUav = registry.GetUavIndex(data.visibleList);
					constants.deferredEnabled = data.deferredList.IsValid() ? 1u : 0u;
					constants.deferredListUav = data.deferredList.IsValid() ? registry.GetUavIndex(data.deferredList) : 0u;
					constants.occludedFlagsUav = data.occludedFlags.IsValid() ? registry.GetUavIndex(data.occludedFlags) : 0u;
					constants.occlusionProbeUav = data.occlusionProbe.IsValid() ? registry.GetUavIndex(data.occlusionProbe) : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, (base.visibleMeshletCapacity + 63) / 64);
					if (data.compactedList.IsValid())
					{
						// 同じクリアカーネルを密リストへもう一度(visibleListUav を差し替えて再ディスパッチ)。
						constants.visibleListUav = registry.GetUavIndex(data.compactedList);
						constants.deferredEnabled = 0u;
						constants.occludedFlagsUav = 0u;
						constants.occlusionDebug = 0u;
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, (base.visibleMeshletCapacity + 63) / 64);
					}
				});
		}

		struct MeshletCullPassData
		{
			RGBufferReadAccess visibleInstances{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess cullDispatchArgs{};
			RGBufferReadAccess slotInstance{}; // 順序なしだけ
			RGBufferReadAccess workList{};     // 木の経路だけ(判定する仕事の一覧)
			RGBufferReadAccess hierCounters{};
			RGBufferWriteAccess visibleList{};
			RGBufferWriteAccess deferredList{};
			RGBufferWriteAccess slotClass{};
			RGBufferWriteAccess blockSums{};     // ブロックの生存数(詰めの計数を兼ねる。詰める経路だけ)
			RGBufferWriteAccess occludedFlags{};
			RGBufferWriteAccess occlusionProbe{};
			RGTextureSRV hzb{};
			RGBufferReadAccess cascadeFit{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			RGBufferReadAccess sceneSlots{};
			StreamingReads streaming{};
			RGBufferWriteAccess stamps{};      // 要求の印(使用 / 要求を出すビューだけ)
			RGBufferWriteAccess useList{};
			RGBufferWriteAccess requestList{};
		};
		graph.AddComputePass<MeshletCullPassData>(u8"MeshletCull",
			[&](ComputePassBuilder& builder, MeshletCullPassData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				if (streamingFeedback.IsValid() && streamer != nullptr && streamer->IsAvailable())
				{
					data.stamps = builder.ReadWrite(streamer->StampHandle(graph), rhi::PipelineAccess::UavCompute);
					// 件数をクリア済みのリストへの追記 = ReadWrite(Write だとクリアのパスがカリングされる)。
					data.useList = builder.ReadWrite(streamingFeedback.useList, rhi::PipelineAccess::UavCompute);
					data.requestList = builder.ReadWrite(streamingFeedback.requestList, rhi::PipelineAccess::UavCompute);
				}
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneSlots = builder.Read(scene.SlotsHandle(graph), rhi::PipelineAccess::SrvCompute);
				if (cascadeFit) { data.cascadeFit = builder.Read(view.cascadeFit, rhi::PipelineAccess::SrvCompute); }
				data.visibleInstances = builder.Read(outputs.visibleInstances, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::SrvCompute);
				data.cullDispatchArgs = builder.Read(cullDispatchArgs, rhi::PipelineAccess::IndirectArgs);
				if (slotInstance.IsValid()) { data.slotInstance = builder.Read(slotInstance, rhi::PipelineAccess::SrvCompute); }
				if (hierarchy)
				{
					data.workList = builder.Read(hierarchyIo.workList, rhi::PipelineAccess::SrvCompute);
					data.hierCounters = builder.Read(hierarchyIo.hierCounters, rhi::PipelineAccess::SrvCompute);
				}
				// 予約スロットの全部へ必ず書く(落ちたら空きマーカー)= 最初の書き手。occlusionDebug と木の経路(判定する範囲を
				// 先にクリアし、仕事の一覧の分だけ書く)は重ねて書く = ReadWrite(Write 宣言だとクリアのパスが自動カリングされる)。
				if (occlusionDebug || hierarchy)
				{
					data.visibleList = builder.ReadWrite(candidateList, rhi::PipelineAccess::UavCompute);
					if (twoPhaseDeferred) { data.deferredList = builder.ReadWrite(outputs.deferredList, rhi::PipelineAccess::UavCompute); }
				}
				else
				{
					data.visibleList = builder.Write(candidateList, rhi::PipelineAccess::UavCompute);
					if (twoPhaseDeferred) { data.deferredList = builder.Write(outputs.deferredList, rhi::PipelineAccess::UavCompute); }
				}
				if (compact)
				{
					data.blockSums = hierarchy ? builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute)
						: builder.Write(blockSums, rhi::PipelineAccess::UavCompute);
				}
				if (hybridClassify) { data.slotClass = builder.Write(sparseSlotClass, rhi::PipelineAccess::UavCompute); }
				if (occlusion) { data.hzb = builder.Read(graph.CreateSRV(view.hzb)); }
				if (occlusionDebug)
				{
					data.occludedFlags = builder.ReadWrite(outputs.occludedFlags, rhi::PipelineAccess::UavCompute);
					data.occlusionProbe = builder.ReadWrite(outputs.occlusionProbe, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = hierarchy ? _meshletCullWorkPipeline : _meshletCullPipeline, base,
				useCapacity = streamingFeedback.useCapacity, requestCapacity = streamingFeedback.requestCapacity](
				const RenderGraphRegistry& registry, const MeshletCullPassData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				if (data.workList.IsValid())
				{
					constants.workListSrv = registry.GetSrvIndex(data.workList);
					constants.hierCountersSrv = registry.GetSrvIndex(data.hierCounters);
				}
				if (data.useList.IsValid())
				{
					constants.useListUav = registry.GetUavIndex(data.useList);
					constants.requestListUav = registry.GetUavIndex(data.requestList);
					constants.useListCapacity = useCapacity;
					constants.requestListCapacity = requestCapacity;
				}
				constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				if (data.slotInstance.IsValid()) { constants.slotInstanceSrv = registry.GetSrvIndex(data.slotInstance); }
				constants.visibleListUav = registry.GetUavIndex(data.visibleList);
				constants.deferredEnabled = data.deferredList.IsValid() ? 1u : 0u;
				constants.deferredListUav = data.deferredList.IsValid() ? registry.GetUavIndex(data.deferredList) : 0u;
				constants.slotClassUav = data.slotClass.IsValid() ? registry.GetUavIndex(data.slotClass) : 0u;
				constants.swPixelThreshold = data.slotClass.IsValid() ? base.swPixelThreshold : 0.0f;
				constants.countLiveInCull = data.blockSums.IsValid() ? 1u : 0u;
				constants.blockSumsUav = data.blockSums.IsValid() ? registry.GetUavIndex(data.blockSums) : 0u;
				constants.hzbSrv = data.hzb.IsValid() ? registry.GetSrvIndex(data.hzb) : 0xFFFFFFFFu;
				constants.occludedFlagsUav = data.occludedFlags.IsValid() ? registry.GetUavIndex(data.occludedFlags) : 0u;
				constants.occlusionProbeUav = data.occlusionProbe.IsValid() ? registry.GetUavIndex(data.occlusionProbe) : 0u;
				if (data.cascadeFit.IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit); }
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// **1 スレッド = 1 スロット**(グループ数 = ceil(合計スロット数/64)。scan が書く=GPU 決定)。
				// インスタンス毎のメッシュレット数格差によるワークバランス崩れを排除する。
				ctx.DispatchIndirect(registry.GetBuffer(data.cullDispatchArgs), 0);
			});

		// ---- スロット詰め(compaction)2 パス: scan(ブロック生存数の排他プレフィックス + ラスタ args を生存数で上書き +
		// 密リストの起動端数を空きマーカーで埋める)→ scatter(密リストへ順序保存で詰め)。ブロックの生存数は判定パスが書いた。
		// 詰め後の相対順序は予約スロット順のまま = 深度タイの勝者が安定(決定的スロット設計を維持)。 ----
		if (compact)
		{
			const uint32_t numBlocks{ (outputs.capacity + 63) / 64 };

			struct CompactScanData
			{
				RGBufferWriteAccess blockSums{};
				RGBufferWriteAccess meshDispatchArgs{};
				RGBufferWriteAccess counters{};
				RGBufferWriteAccess compactedList{}; // 起動端数の空きマーカー
				RGBufferWriteAccess hwDispatchArgs{}; // 2 区画に詰めるときだけ
				RGBufferWriteAccess swDispatchArgs{};
			};
			graph.AddComputePass<CompactScanData>(u8"MeshletCompactScan",
				[&](ComputePassBuilder& builder, CompactScanData& data)
				{
					data.blockSums = builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute);
					// CsMeshletCullScan が書いた「予約スロット総数」の args を生存数で上書き(ReadWrite で順序保証)。
					data.meshDispatchArgs = builder.ReadWrite(outputs.meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					data.counters = builder.ReadWrite(outputs.counters, rhi::PipelineAccess::UavCompute); // byte8=生存数
					data.compactedList = builder.Write(compactedList, rhi::PipelineAccess::UavCompute); // 密リストの最初の書き手
					if (outputs.hwDispatchArgs.IsValid())
					{
						data.hwDispatchArgs = builder.Write(outputs.hwDispatchArgs, rhi::PipelineAccess::UavCompute);
						data.swDispatchArgs = builder.Write(outputs.swDispatchArgs, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _compactScanPipeline, base](
					const RenderGraphRegistry& registry, const CompactScanData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums);
					constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs);
					constants.countersUav = registry.GetUavIndex(data.counters);
					constants.compactedListUav = registry.GetUavIndex(data.compactedList);
					constants.hwDispatchArgsUav = data.hwDispatchArgs.IsValid() ? registry.GetUavIndex(data.hwDispatchArgs) : 0u;
					constants.swDispatchArgsUav = data.swDispatchArgs.IsValid() ? registry.GetUavIndex(data.swDispatchArgs) : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(1, 1, 1);
				});

			struct CompactScatterData
			{
				RGBufferWriteAccess candidates{}; // 読みだけだが UAV bind
				RGBufferWriteAccess blockSums{};  // 読みだけだが UAV bind
				RGBufferReadAccess counters{};    // 予約スロット数(読む範囲の上限)
				RGBufferWriteAccess compactedList{};
				RGBufferWriteAccess slotClass{};  // 読みだけだが UAV bind
				RGBufferWriteAccess compactedClass{};
			};
			graph.AddComputePass<CompactScatterData>(u8"MeshletCompactScatter",
				[&](ComputePassBuilder& builder, CompactScatterData& data)
				{
					data.candidates = builder.ReadWrite(candidateList, rhi::PipelineAccess::UavCompute);
					data.blockSums = builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::SrvCompute);
					// 走査が起動端数を埋めた密リストへの部分書き込み = ReadWrite。
					data.compactedList = builder.ReadWrite(compactedList, rhi::PipelineAccess::UavCompute);
					if (hybridClassify)
					{
						data.slotClass = builder.ReadWrite(sparseSlotClass, rhi::PipelineAccess::UavCompute);
						data.compactedClass = builder.Write(compactedClass, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _compactScatterPipeline, base, numBlocks](
					const RenderGraphRegistry& registry, const CompactScatterData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					constants.visibleListUav = registry.GetUavIndex(data.candidates);
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums);
					constants.countersSrv = registry.GetSrvIndex(data.counters);
					constants.compactedListUav = registry.GetUavIndex(data.compactedList);
					constants.slotClassUav = data.slotClass.IsValid() ? registry.GetUavIndex(data.slotClass) : 0u;
					constants.compactedClassUav = data.compactedClass.IsValid() ? registry.GetUavIndex(data.compactedClass) : 0u;
					constants.swPixelThreshold = data.compactedClass.IsValid() ? base.swPixelThreshold : 0.0f;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, numBlocks);
				});

			// 消費側(ラスタ/リゾルブ)には密リスト+密 slotClass を渡す(形式は不変=凍結契約セーフ)。
			outputs.visibleList = compactedList;
			if (hybridClassify)
			{
				outputs.slotClass = compactedClass;
			}
		}

		return outputs;
	}

	void MeshletCullPass::AddMultiViewPasses(
		RenderGraph& graph, const MeshletScene& scene,
		const Span<const MeshletCullViewParams> views, MeshletCullOutputs* outResults)
	{
		// マルチコンテキスト一括カリング(ヘッダのコメント参照)。**AddPasses の制約サブセット版**:
		// 二相/デバッグ/ハイブリッドの分岐を持たない(シャドウビュー前提)ことで、ステージ融合を単純に保つ。
		// カーネル・定数・スロット決定性・compaction は AddPasses と完全同一(シェーダ無改修)。
		const uint32_t viewCount{ static_cast<uint32_t>((std::min<size_t>)(views.size(), kMaxMultiViews)) };
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			outResults[v] = MeshletCullOutputs{};
		}
		if (viewCount == 0 || scene.InstanceCount() == 0 || scene.VisibleMeshletCapacity() == 0)
		{
			return;
		}
		const_cast<MeshletScene&>(scene).FlushUploads(graph); // AddPasses と同じ呼び忘れ防止
		AddStreamingUploads(graph, scene);
		const uint32_t capacity{ scene.VisibleMeshletCapacity() };
		const uint32_t numBlocks{ (capacity + 63) / 64 };

		// ビュー毎のバッファ(AddPasses と同一契約 = ラスタ側は無改修で outputs[v] を消費できる)。
		RGBufferHandle candidateList[kMaxMultiViews]{};
		RGBufferHandle cullDispatchArgs[kMaxMultiViews]{};
		RGBufferHandle blockSums[kMaxMultiViews]{};
		RGBufferHandle compactedList[kMaxMultiViews]{};
		// ハイブリッド SW/HW 分類(swPixelThreshold > 0 のビューだけ。AddPasses と同じ: カリングが疎の slotClass へ 1 回だけ判定し、
		// 詰めで [HW 担当][SW 担当] の 2 区画に並べて区画ごとの起動引数を出す)。
		RGBufferHandle sparseSlotClass[kMaxMultiViews]{};
		RGBufferHandle compactedClass[kMaxMultiViews]{};
		// 順序なしのスロット確保(深度だけのビュー。Docs/Design/MeshletUnorderedSlotAlloc.md)のビューだけ: スロット → インスタンスの表。
		RGBufferHandle slotInstance[kMaxMultiViews]{};
		bool anyUnordered{ false };
		bool anyOrdered{ false };
		// 階層カリング(Docs/Design/MeshletHierarchyCull.md)のビュー。順序なし + 木は slotInstance・埋めが要らない。
		bool hierarchyView[kMaxMultiViews]{};
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			hierarchyView[v] = views[v].hierarchyCull != 0;
		}
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			MeshletCullOutputs& outputs{ outResults[v] };
			if (views[v].unorderedSlots && hierarchyView[v])
			{
				anyUnordered = true; // counters の初期化は要る(CsInstanceCull がアトミックで足す)
			}
			else if (views[v].unorderedSlots)
			{
				slotInstance[v] = graph.CreateBuffer(u8"MeshletSlotInstanceMv",
					MakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kUavSrv));
				anyUnordered = true;
			}
			else
			{
				anyOrdered = true;
			}
			outputs.capacity = capacity;
			outputs.counters = graph.CreateBuffer(u8"MeshletCountersMv",
				MakeRawBufferDesc(kCountersBytes, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
			outputs.visibleInstances = graph.CreateBuffer(u8"MeshletVisibleInstancesMv",
				MakeRawBufferDesc(static_cast<uint64_t>(scene.InstanceCount()) * 16, kUavSrv | rhi::BufferUsage::CopySrc));
			candidateList[v] = graph.CreateBuffer(u8"MeshletCandidateListMv",
				MakeRawBufferDesc(static_cast<uint64_t>(capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc));
			outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsMv",
				MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
			cullDispatchArgs[v] = graph.CreateBuffer(u8"MeshletCullDispatchArgsMv",
				MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect));
			blockSums[v] = graph.CreateBuffer(u8"MeshletCompactBlockSumsMv",
				MakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kUavSrv));
			compactedList[v] = graph.CreateBuffer(u8"MeshletVisibleListMv",
				MakeRawBufferDesc(static_cast<uint64_t>(capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc));
			outputs.visibleList = compactedList[v]; // 密リスト(消費側は形式不変で透過)
			if (views[v].swPixelThreshold > 0.0f)
			{
				sparseSlotClass[v] = graph.CreateBuffer(u8"MeshletSlotClassMv",
					MakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kUavSrv));
				compactedClass[v] = graph.CreateBuffer(u8"MeshletSlotClassCompactedMv",
					MakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kUavSrv | rhi::BufferUsage::CopySrc));
				outputs.hwDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsHwMv",
					MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				outputs.swDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsSwMv",
					MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				outputs.slotClass = compactedClass[v];
			}
		}

		// ビュー毎の共通定数(SRV/UAV index は execute 時に確定)。execute ラムダのキャプチャ 2KB 制限が
		// あるため、graph のフレームメモリへ置いて Span で運ぶ(bucketCopy と同じ定石)。
		const Span<MeshletCullConstants> bases{ graph.AllocateFrameArray<MeshletCullConstants>(viewCount) };
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			const MeshletCullViewParams& view{ views[v] };
			// 二相/デバッグは非対応(AddPasses を使うこと)。ハイブリッド分類は対応(影の SW ラスタ)。
			ZEN_ASSERT(!view.twoPhaseDeferred && !view.occlusionDebug);
			MeshletCullConstants base{};
			std::memcpy(base.frustumPlanes, view.frustumPlanes, sizeof(base.frustumPlanes));
			base.cameraPos = view.cameraPos;
			base.instanceCount = scene.InstanceCount();
			base.instancesSrv = scene.InstancesSrv();
			base.meshesSrv = scene.MeshesSrv();
			base.prevInstancesSrv = scene.PrevTransformsSrv();
			base.visibleMeshletCapacity = capacity;
			base.lodScale = view.lodScale;
			base.lodPixelThreshold = view.lodPixelThreshold;
			base.excludeFlagsMask = view.excludeFlagsMask;
			base.minContributionPx = view.minContributionPx;
			base.swClustersPerGroup = view.swClustersPerGroup;
			base.unorderedSlots = view.unorderedSlots ? 1u : 0u;
			base.hierarchyMode = hierarchyView[v] ? 1u : 0u;
			base.hierarchyPrune = view.hierarchyCull == 1 ? 1u : 0u;
			base.hierarchyListCapacity = capacity + scene.InstanceCount();
			base.slotsSrv = scene.SlotsSrv();
			base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
			base.hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u;
			base.orthoLod = view.orthoLod ? 1u : 0u;
			base.viewForward = view.viewForward;
			base.coneCullEnabled = view.coneCullEnabled ? 1u : 0u;
			base.occlusionOrtho = view.occlusionOrtho ? 1u : 0u;
			base.occlusionCurrentFrame = view.occlusionCurrentFrame ? 1u : 0u;
			base.cascadeFitSrv = 0xFFFFFFFFu;
			base.cascadeFitOffsetBytes = view.cascadeFitOffsetBytes;
			std::memcpy(&base.prevViewProj, &view.prevViewProj, sizeof(base.prevViewProj));
			base.hzbWidth = view.hzbWidth;
			base.hzbHeight = view.hzbHeight;
			base.hzbMipCount = view.hzbMipCount;
			base.occlusionMinHzbTexels = view.occlusionMinHzbTexels;
			base.clusterLodEnabled = view.clusterLodEnabled ? 1u : 0u;
			base.occlusionEnabled = (view.occlusionEnabled && view.hzb.IsValid()) ? 1u : 0u;
			base.swPixelThreshold = view.swPixelThreshold > 0.0f ? view.swPixelThreshold : 0.0f;
			base.partitionByRasterClass = outResults[v].hwDispatchArgs.IsValid() ? 1u : 0u; // [HW][SW] の 2 区画に詰める
			ApplyStreamingConstants(base, scene); // 影の一括カリング = 要求は出さない(常駐しているもので描く)
			bases[v] = base;
		}
		const Span<const MeshletCullConstants> baseSpan{ bases.data(), bases.size() };

		// ---- ステージ 0(順序なしのビューだけ): counters を 0 にする(CsInstanceCull がアトミックで足す)。 ----
		if (anyUnordered)
		{
			struct MultiCountersClearData
			{
				RGBufferWriteAccess counters[kMaxMultiViews]{};
			};
			graph.AddComputePass<MultiCountersClearData>(u8"MeshletCountersClearMulti",
				[&](ComputePassBuilder& builder, MultiCountersClearData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (views[v].unorderedSlots)
						{
							data.counters[v] = builder.Write(outResults[v].counters, rhi::PipelineAccess::UavCompute);
						}
					}
				},
				[device = &_device, pipeline = _countersClearPipeline, baseSpan, viewCount](
					const RenderGraphRegistry& registry, const MultiCountersClearData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (!data.counters[v].IsValid())
						{
							continue;
						}
						MeshletCullConstants constants{ baseSpan[v] };
						constants.countersUav = registry.GetUavIndex(data.counters[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});
		}

		// ---- ステージ 1: InstanceCull ×N(1 パス = バリア/パイプライン切替は 1 回)。 ----
		struct MultiInstanceCullData
		{
			RGBufferWriteAccess visibleInstances[kMaxMultiViews]{};
			RGBufferWriteAccess counters[kMaxMultiViews]{}; // 順序なしのビューだけ(アトミックで予約総数を足す)
			RGTextureSRV hzb[kMaxMultiViews]{};
			RGBufferReadAccess cascadeFit[kMaxMultiViews]{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			StreamingReads streaming{};
		};
		graph.AddComputePass<MultiInstanceCullData>(u8"MeshletInstanceCullMulti",
			[&](ComputePassBuilder& builder, MultiInstanceCullData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					data.visibleInstances[v] = builder.Write(outResults[v].visibleInstances, rhi::PipelineAccess::UavCompute);
					if (views[v].unorderedSlots)
					{
						data.counters[v] = builder.ReadWrite(outResults[v].counters, rhi::PipelineAccess::UavCompute);
					}
					if (bases[v].occlusionEnabled != 0) { data.hzb[v] = builder.Read(graph.CreateSRV(views[v].hzb)); }
					if (views[v].cascadeFit.IsValid())
					{
						data.cascadeFit[v] = builder.Read(views[v].cascadeFit, rhi::PipelineAccess::SrvCompute);
					}
				}
			},
			[device = &_device, pipeline = _instanceCullPipeline, baseSpan, viewCount](
				const RenderGraphRegistry& registry, const MultiInstanceCullData& data, rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pipeline);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					MeshletCullConstants constants{ baseSpan[v] };
					constants.visibleInstancesUav = registry.GetUavIndex(data.visibleInstances[v]);
					if (data.counters[v].IsValid()) { constants.countersUav = registry.GetUavIndex(data.counters[v]); }
					constants.hzbSrv = data.hzb[v].IsValid() ? registry.GetSrvIndex(data.hzb[v]) : 0xFFFFFFFFu;
					if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, (constants.instanceCount + 63) / 64);
				}
			});

		// ---- ステージ 2: Scan ×N(1 グループ並列プレフィックス。決定的スロット確定)。 ----
		struct MultiScanData
		{
			RGBufferWriteAccess visibleInstances[kMaxMultiViews]{};
			RGBufferWriteAccess counters[kMaxMultiViews]{};
			RGBufferWriteAccess meshDispatchArgs[kMaxMultiViews]{};
			RGBufferWriteAccess cullDispatchArgs[kMaxMultiViews]{};
		};
		struct MultiSlotFillData
		{
			RGBufferReadAccess visibleInstances[kMaxMultiViews]{};
			RGBufferReadAccess counters[kMaxMultiViews]{};
			RGBufferWriteAccess slotInstance[kMaxMultiViews]{};
			RGBufferWriteAccess meshDispatchArgs[kMaxMultiViews]{};
			RGBufferWriteAccess cullDispatchArgs[kMaxMultiViews]{};
		};
		bool anySlotFill{ false };
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			anySlotFill = anySlotFill || slotInstance[v].IsValid();
		}
		if (anySlotFill)
		{
			// 順序なしのビュー: スキャンの代わりに slotInstance を埋めて起動引数を書く(1 グループ = 1 インスタンス)。
			graph.AddComputePass<MultiSlotFillData>(u8"MeshletSlotFillMulti",
				[&](ComputePassBuilder& builder, MultiSlotFillData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (!slotInstance[v].IsValid())
						{
							continue;
						}
						data.visibleInstances[v] = builder.Read(outResults[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
						data.counters[v] = builder.Read(outResults[v].counters, rhi::PipelineAccess::SrvCompute);
						data.slotInstance[v] = builder.Write(slotInstance[v], rhi::PipelineAccess::UavCompute);
						data.meshDispatchArgs[v] = builder.Write(outResults[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
						data.cullDispatchArgs[v] = builder.Write(cullDispatchArgs[v], rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _slotFillPipeline, baseSpan, viewCount](
					const RenderGraphRegistry& registry, const MultiSlotFillData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (!data.slotInstance[v].IsValid())
						{
							continue;
						}
						MeshletCullConstants constants{ baseSpan[v] };
						constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.slotInstanceUav = registry.GetUavIndex(data.slotInstance[v]);
						constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs[v]);
						constants.cullDispatchArgsUav = registry.GetUavIndex(data.cullDispatchArgs[v]);
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, (std::max)(constants.instanceCount, 1u)); // 0 件でもグループ 0 が引数を書く
					}
				});
		}
		if (anyOrdered)
		{
			graph.AddComputePass<MultiScanData>(u8"MeshletCullScanMulti",
				[&](ComputePassBuilder& builder, MultiScanData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (views[v].unorderedSlots)
						{
							continue; // 順序なしのビューは上の埋め(または木の経路)が書く
						}
						data.visibleInstances[v] = builder.ReadWrite(outResults[v].visibleInstances, rhi::PipelineAccess::UavCompute);
						data.counters[v] = builder.Write(outResults[v].counters, rhi::PipelineAccess::UavCompute);
						data.meshDispatchArgs[v] = builder.Write(outResults[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
						data.cullDispatchArgs[v] = builder.Write(cullDispatchArgs[v], rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _scanPipeline, baseSpan, viewCount](
					const RenderGraphRegistry& registry, const MultiScanData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						if (!data.counters[v].IsValid())
						{
							continue;
						}
						MeshletCullConstants constants{ baseSpan[v] };
						constants.visibleInstancesUav = registry.GetUavIndex(data.visibleInstances[v]);
						constants.countersUav = registry.GetUavIndex(data.counters[v]);
						constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs[v]);
						constants.cullDispatchArgsUav = registry.GetUavIndex(data.cullDispatchArgs[v]);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});
		}

		// ---- 階層カリング(木を使うビューだけ): 走査 → 展開 → 仕事の一覧。判定は下のステージ 3 が CsMeshletCullWork で行う。 ----
		HierarchyViewIo hierarchyIo[kMaxMultiViews]{};
		{
			uint32_t hierarchyCount{ 0 };
			uint32_t hierarchyViewOf[kMaxMultiViews]{};
			const Span<MeshletCullConstants> hierarchyBases{ graph.AllocateFrameArray<MeshletCullConstants>(viewCount) };
			HierarchyViewIo packed[kMaxMultiViews]{};
			for (uint32_t v{ 0 }; v < viewCount; ++v)
			{
				if (!hierarchyView[v])
				{
					continue;
				}
				HierarchyViewIo& io{ packed[hierarchyCount] };
				io.counters = outResults[v].counters;
				io.visibleInstances = outResults[v].visibleInstances;
				io.candidateList = candidateList[v];
				io.blockSums = blockSums[v];
				io.meshDispatchArgs = outResults[v].meshDispatchArgs;
				io.cullDispatchArgs = cullDispatchArgs[v];
				io.cascadeFit = views[v].cascadeFit;
				hierarchyBases[hierarchyCount] = bases[v];
				hierarchyViewOf[hierarchyCount] = v;
				++hierarchyCount;
			}
			if (hierarchyCount > 0)
			{
				AddHierarchyPasses(_device, HierarchyPipelines{ _hierarchyCountersClearPipeline, _hierarchyTraversePipeline,
					_hierarchyArgsPipeline, _candidateClearPipeline, _hierarchyExpandPipeline }, graph, scene,
					Span<const MeshletCullConstants>{ hierarchyBases.data(), hierarchyCount }, packed, hierarchyCount, true);
				for (uint32_t h{ 0 }; h < hierarchyCount; ++h)
				{
					hierarchyIo[hierarchyViewOf[h]] = packed[h];
					outResults[hierarchyViewOf[h]].hierarchyCounters = packed[h].hierCounters;
				}
			}
		}

		// ---- ステージ 3: MeshletCull ×N(1 スレッド = 1 スロット・DispatchIndirect)。予約スロットの全部へ必ず書き、
		// ブロックの生存数も数える(全域クリアと詰めの計数パスは無い。AddPasses と同じ)。 ----
		struct MultiMeshletCullData
		{
			RGBufferReadAccess visibleInstances[kMaxMultiViews]{};
			RGBufferReadAccess counters[kMaxMultiViews]{};
			RGBufferReadAccess cullDispatchArgs[kMaxMultiViews]{};
			RGBufferReadAccess slotInstance[kMaxMultiViews]{}; // 順序なしのビューだけ
			RGBufferReadAccess workList[kMaxMultiViews]{};     // 木を使うビューだけ
			RGBufferReadAccess hierCounters[kMaxMultiViews]{};
			RGBufferWriteAccess visibleList[kMaxMultiViews]{};
			RGBufferWriteAccess blockSums[kMaxMultiViews]{};
			RGBufferWriteAccess slotClass[kMaxMultiViews]{};
			RGTextureSRV hzb[kMaxMultiViews]{};
			RGBufferReadAccess cascadeFit[kMaxMultiViews]{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			RGBufferReadAccess sceneSlots{};
			StreamingReads streaming{};
		};
		graph.AddComputePass<MultiMeshletCullData>(u8"MeshletCullMulti",
			[&](ComputePassBuilder& builder, MultiMeshletCullData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneSlots = builder.Read(scene.SlotsHandle(graph), rhi::PipelineAccess::SrvCompute);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					data.visibleInstances[v] = builder.Read(outResults[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
					data.counters[v] = builder.Read(outResults[v].counters, rhi::PipelineAccess::SrvCompute);
					data.cullDispatchArgs[v] = builder.Read(cullDispatchArgs[v], rhi::PipelineAccess::IndirectArgs);
					if (slotInstance[v].IsValid())
					{
						data.slotInstance[v] = builder.Read(slotInstance[v], rhi::PipelineAccess::SrvCompute);
					}
					if (hierarchyView[v])
					{
						// 判定する範囲は木の経路のクリアが空にした = 仕事の一覧の分だけ重ねて書く(ReadWrite)。
						data.workList[v] = builder.Read(hierarchyIo[v].workList, rhi::PipelineAccess::SrvCompute);
						data.hierCounters[v] = builder.Read(hierarchyIo[v].hierCounters, rhi::PipelineAccess::SrvCompute);
						data.visibleList[v] = builder.ReadWrite(candidateList[v], rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.ReadWrite(blockSums[v], rhi::PipelineAccess::UavCompute);
					}
					else
					{
						data.visibleList[v] = builder.Write(candidateList[v], rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.Write(blockSums[v], rhi::PipelineAccess::UavCompute);
					}
					if (sparseSlotClass[v].IsValid())
					{
						data.slotClass[v] = builder.Write(sparseSlotClass[v], rhi::PipelineAccess::UavCompute);
					}
					if (bases[v].occlusionEnabled != 0) { data.hzb[v] = builder.Read(graph.CreateSRV(views[v].hzb)); }
					if (views[v].cascadeFit.IsValid())
					{
						data.cascadeFit[v] = builder.Read(views[v].cascadeFit, rhi::PipelineAccess::SrvCompute);
					}
				}
			},
			[device = &_device, pipeline = _meshletCullPipeline, workPipeline = _meshletCullWorkPipeline, baseSpan, viewCount](
				const RenderGraphRegistry& registry, const MultiMeshletCullData& data, rhi::CommandContext& ctx)
			{
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					MeshletCullConstants constants{ baseSpan[v] };
					ctx.SetPipeline(data.workList[v].IsValid() ? workPipeline : pipeline);
					if (data.workList[v].IsValid())
					{
						constants.workListSrv = registry.GetSrvIndex(data.workList[v]);
						constants.hierCountersSrv = registry.GetSrvIndex(data.hierCounters[v]);
					}
					constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
					constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
					if (data.slotInstance[v].IsValid()) { constants.slotInstanceSrv = registry.GetSrvIndex(data.slotInstance[v]); }
					constants.visibleListUav = registry.GetUavIndex(data.visibleList[v]);
					constants.countLiveInCull = 1u;
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
					constants.slotClassUav = data.slotClass[v].IsValid() ? registry.GetUavIndex(data.slotClass[v]) : 0u;
					constants.swPixelThreshold = data.slotClass[v].IsValid() ? baseSpan[v].swPixelThreshold : 0.0f;
					constants.hzbSrv = data.hzb[v].IsValid() ? registry.GetSrvIndex(data.hzb[v]) : 0xFFFFFFFFu;
					if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.cullDispatchArgs[v]), 0);
				}
			});

		// ---- ステージ 4〜5: compaction(scan → scatter)×N。 ----
		struct MultiCompactScanData
		{
			RGBufferWriteAccess blockSums[kMaxMultiViews]{};
			RGBufferWriteAccess meshDispatchArgs[kMaxMultiViews]{};
			RGBufferWriteAccess counters[kMaxMultiViews]{};
			RGBufferWriteAccess compacted[kMaxMultiViews]{}; // 起動端数の空きマーカー
			RGBufferWriteAccess hwDispatchArgs[kMaxMultiViews]{}; // 2 区画に詰めるビューだけ
			RGBufferWriteAccess swDispatchArgs[kMaxMultiViews]{};
		};
		graph.AddComputePass<MultiCompactScanData>(u8"MeshletCompactScanMulti",
			[&](ComputePassBuilder& builder, MultiCompactScanData& data)
			{
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					data.blockSums[v] = builder.ReadWrite(blockSums[v], rhi::PipelineAccess::UavCompute);
					data.meshDispatchArgs[v] = builder.ReadWrite(outResults[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					data.counters[v] = builder.ReadWrite(outResults[v].counters, rhi::PipelineAccess::UavCompute);
					data.compacted[v] = builder.Write(compactedList[v], rhi::PipelineAccess::UavCompute);
					if (outResults[v].hwDispatchArgs.IsValid())
					{
						data.hwDispatchArgs[v] = builder.Write(outResults[v].hwDispatchArgs, rhi::PipelineAccess::UavCompute);
						data.swDispatchArgs[v] = builder.Write(outResults[v].swDispatchArgs, rhi::PipelineAccess::UavCompute);
					}
				}
			},
			[device = &_device, pipeline = _compactScanPipeline, baseSpan, viewCount](
				const RenderGraphRegistry& registry, const MultiCompactScanData& data, rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pipeline);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					MeshletCullConstants constants{ baseSpan[v] };
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
					constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs[v]);
					constants.countersUav = registry.GetUavIndex(data.counters[v]);
					constants.compactedListUav = registry.GetUavIndex(data.compacted[v]);
					constants.hwDispatchArgsUav = data.hwDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.hwDispatchArgs[v]) : 0u;
					constants.swDispatchArgsUav = data.swDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.swDispatchArgs[v]) : 0u;
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(1, 1, 1);
				}
			});

		struct MultiCompactScatterData
		{
			RGBufferWriteAccess candidates[kMaxMultiViews]{};
			RGBufferWriteAccess blockSums[kMaxMultiViews]{};
			RGBufferReadAccess counters[kMaxMultiViews]{};
			RGBufferWriteAccess compacted[kMaxMultiViews]{};
			RGBufferWriteAccess slotClass[kMaxMultiViews]{};
			RGBufferWriteAccess compactedClass[kMaxMultiViews]{};
		};
		graph.AddComputePass<MultiCompactScatterData>(u8"MeshletCompactScatterMulti",
			[&](ComputePassBuilder& builder, MultiCompactScatterData& data)
			{
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					data.candidates[v] = builder.ReadWrite(candidateList[v], rhi::PipelineAccess::UavCompute);
					data.blockSums[v] = builder.ReadWrite(blockSums[v], rhi::PipelineAccess::UavCompute);
					data.counters[v] = builder.Read(outResults[v].counters, rhi::PipelineAccess::SrvCompute);
					data.compacted[v] = builder.ReadWrite(compactedList[v], rhi::PipelineAccess::UavCompute);
					if (sparseSlotClass[v].IsValid())
					{
						data.slotClass[v] = builder.ReadWrite(sparseSlotClass[v], rhi::PipelineAccess::UavCompute);
						data.compactedClass[v] = builder.Write(compactedClass[v], rhi::PipelineAccess::UavCompute);
					}
				}
			},
			[device = &_device, pipeline = _compactScatterPipeline, baseSpan, viewCount, numBlocks](
				const RenderGraphRegistry& registry, const MultiCompactScatterData& data, rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pipeline);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					MeshletCullConstants constants{ baseSpan[v] };
					constants.visibleListUav = registry.GetUavIndex(data.candidates[v]);
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
					constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
					constants.compactedListUav = registry.GetUavIndex(data.compacted[v]);
					constants.slotClassUav = data.slotClass[v].IsValid() ? registry.GetUavIndex(data.slotClass[v]) : 0u;
					constants.compactedClassUav = data.compactedClass[v].IsValid() ? registry.GetUavIndex(data.compactedClass[v]) : 0u;
					constants.swPixelThreshold = data.compactedClass[v].IsValid() ? baseSpan[v].swPixelThreshold : 0.0f;
					UploadPassConstants(*device, ctx, constants);
					DispatchTiled2D(ctx, numBlocks);
				}
			});
	}

	MeshletDeferredCullOutputs MeshletCullPass::AddDeferredCullPass(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1,
		const MeshletCullViewParams& hzb1View)
	{
		MeshletDeferredCullOutputs outputs{};
		if (!phase1.deferredList.IsValid() || phase1.capacity == 0 || !hzb1View.hzb.IsValid())
		{
			return outputs;
		}
		outputs.revivedList = graph.CreateBuffer(u8"MeshletVisibleList2",
			MakeRawBufferDesc(static_cast<uint64_t>(phase1.capacity) * 8, kUavSrv | rhi::BufferUsage::CopySrc));
		outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgs2",
			MakeRawBufferDesc(16, kUavSrv | rhi::BufferUsage::Indirect));
		const uint32_t numBlocks{ (phase1.capacity + 63) / 64 };
		const RGBufferHandle blockSums{ graph.CreateBuffer(u8"MeshletCompactBlockSums2",
			MakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kUavSrv)) };
		const RGBufferHandle visibleList2{ outputs.revivedList };

		// 定数: hzb1(= 相1 深度から作った今フレーム Hi-Z)+ 現フレーム unjittered 行列で IsOccludedByHzb を回す。
		MeshletCullConstants base{};
		base.cameraPos = hzb1View.cameraPos;
		base.instanceCount = scene.InstanceCount();
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.visibleMeshletCapacity = phase1.capacity;
		std::memcpy(&base.prevViewProj, &hzb1View.prevViewProj, sizeof(base.prevViewProj));
		base.hzbWidth = hzb1View.hzbWidth;
		base.hzbHeight = hzb1View.hzbHeight;
		base.hzbMipCount = hzb1View.hzbMipCount;
		base.occlusionMinHzbTexels = hzb1View.occlusionMinHzbTexels;
		base.occlusionEnabled = 1u;
		base.occlusionOrtho = hzb1View.occlusionOrtho ? 1u : 0u; // シャドウ二相の相2 も ortho 判定
		base.orthoLod = hzb1View.orthoLod ? 1u : 0u;             // 正射影メインビュー = reverse-Z 平行投影プローブ
		base.cascadeFitSrv = 0xFFFFFFFFu; // 相2 は occlusion 判定のみ(平面/LOD 不使用。0 は有効 index なので明示)
		ApplyStreamingConstants(base, scene); // 相2 は要求を出さない(相1 が遮蔽の前に出している)

		struct DeferredCullData
		{
			RGBufferReadAccess deferred{};
			RGBufferReadAccess counters{};    // 予約スロット数(読む範囲の上限)
			RGBufferWriteAccess visible2{};
			RGBufferWriteAccess blockSums{};  // ブロックの復活数(詰めの計数を兼ねる)
			RGTextureSRV hzb{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			StreamingReads streaming{};
		};
		graph.AddComputePass<DeferredCullData>(u8"MeshletDeferredCull",
			[&](ComputePassBuilder& builder, DeferredCullData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.deferred = builder.Read(phase1.deferredList, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
				data.visible2 = builder.Write(visibleList2, rhi::PipelineAccess::UavCompute);
				data.blockSums = builder.Write(blockSums, rhi::PipelineAccess::UavCompute);
				data.hzb = builder.Read(graph.CreateSRV(hzb1View.hzb));
			},
			[device = &_device, pipeline = _deferredCullPipeline, base](
				const RenderGraphRegistry& registry, const DeferredCullData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.deferredListSrv = registry.GetSrvIndex(data.deferred);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.visibleList2Uav = registry.GetUavIndex(data.visible2);
				constants.blockSumsUav = registry.GetUavIndex(data.blockSums);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (base.visibleMeshletCapacity + 63) / 64);
			});

		// ---- 相2 の**追記詰め**: 復活分(疎)を相1の密リスト末尾([n1, n1+n2))へ順序保存で詰め、
		// 相2 ラスタ用の dispatch 引数(グループ数 = 復活数)を書く。payload スロット空間が一本化され、
		// リゾルブは密リストだけを読む(相1可視 = [0,n1)・復活 = [n1,n1+n2))。 ----
		struct AppendScanData
		{
			RGBufferWriteAccess blockSums{};
			RGBufferWriteAccess meshDispatchArgs{};
			RGBufferWriteAccess counters{};
			RGBufferWriteAccess compactedList{}; // 追記範囲の起動端数の空きマーカー
		};
		graph.AddComputePass<AppendScanData>(u8"MeshletCompactScan2",
			[&](ComputePassBuilder& builder, AppendScanData& data)
			{
				data.blockSums = builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute);
				data.meshDispatchArgs = builder.Write(outputs.meshDispatchArgs, rhi::PipelineAccess::UavCompute);
				// append モードは counters の byte12(復活数)だけ書く(byte8 = 相1生存数 = 追記ベースは保持)。
				data.counters = builder.ReadWrite(phase1.counters, rhi::PipelineAccess::UavCompute);
				// 相1の密リスト([0,n1) 書き込み済み)の、追記範囲の後ろへの部分書き込み = ReadWrite。
				data.compactedList = builder.ReadWrite(phase1.visibleList, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _compactScanPipeline, base](
				const RenderGraphRegistry& registry, const AppendScanData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.blockSumsUav = registry.GetUavIndex(data.blockSums);
				constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs);
				constants.countersUav = registry.GetUavIndex(data.counters);
				constants.compactedListUav = registry.GetUavIndex(data.compactedList);
				constants.compactAppendMode = 1u;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		struct AppendScatterData
		{
			RGBufferWriteAccess revived{};   // 読みだけだが UAV bind
			RGBufferWriteAccess blockSums{}; // 読みだけだが UAV bind
			RGBufferWriteAccess compactedList{};
			RGBufferReadAccess counters{};
		};
		graph.AddComputePass<AppendScatterData>(u8"MeshletCompactScatter2",
			[&](ComputePassBuilder& builder, AppendScatterData& data)
			{
				data.revived = builder.ReadWrite(visibleList2, rhi::PipelineAccess::UavCompute);
				data.blockSums = builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute);
				// 相1の密リスト([0,n1) 書き込み済み)の末尾への部分書き込み = ReadWrite。
				data.compactedList = builder.ReadWrite(phase1.visibleList, rhi::PipelineAccess::UavCompute);
				data.counters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
			},
			[device = &_device, pipeline = _compactScatterPipeline, base, numBlocks](
				const RenderGraphRegistry& registry, const AppendScatterData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.visibleListUav = registry.GetUavIndex(data.revived);
				constants.blockSumsUav = registry.GetUavIndex(data.blockSums);
				constants.compactedListUav = registry.GetUavIndex(data.compactedList);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.compactAppendMode = 1u;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, numBlocks);
			});

		return outputs;
	}
}
