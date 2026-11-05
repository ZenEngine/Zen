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
		constexpr rhi::BufferUsage kMeshletCullPassUavSrv{ rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess };

		[[nodiscard]] rhi::BufferDesc MeshletCullPassMakeRawBufferDesc(const uint64_t sizeInBytes, const rhi::BufferUsage usage)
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
		// 階層カリング = 段ごとの走査と bit の詰め(Docs/Design/MeshletHierarchyCull.md §8)のパイプライン。
		struct HierarchyPipelines final
		{
			rhi::PipelineHandle clear{};
			rhi::PipelineHandle seed{};
			rhi::PipelineHandle level{};
		};

		// MeshletCull.slang の kHierCounter* / kHierarchyMaxLevels と一致。
		constexpr uint64_t kHierCountersBytes{ 256 };
		constexpr uint32_t kHierarchyMaxLevels{ 16 };
		constexpr uint64_t kHierarchyArgsBytes{ 16 };
		// hierarchyNodeOcclusion の bit(MeshletCull.slang の kNodeOcclusion* と一致)。
		constexpr uint32_t kNodeOcclusionDefer{ 1 };
		constexpr uint32_t kNodeOcclusionPaged{ 2 };
		constexpr uint32_t kNodeOcclusionPhase2{ 4 };

		// ビュー 1 つ分の入出力。入力は予約まで済んだカリングのバッファ、出力は AddHierarchyTraversal が作る。
		struct HierarchyViewIo final
		{
			RGBufferHandle counters{};
			RGBufferHandle visibleInstances{};
			RGBufferHandle cascadeFit{};    // GPU フィットのときだけ(ortho の平面 / lodScale をフィットバッファから読む)
			bool hybrid{ false };           // 2 区画(HW / SW)に詰める = SW の bitset を持つ
			bool deferred{ false };         // 二相の相 1 = 退避の一覧を持つ
			bool nodeOcclusion{ false };    // ノードの遮蔽: seed / 段で Hi-Z を束ねてノードを判定する(主ビュー = 前フレーム、影 = 受光面の HZB)
			bool deferNodes{ false };       // 主ビューの二相の相 1 だけ: 隠れたノードを退避のノードの一覧へ(影は単相 = その場で捨てる)
			RGTextureHandle hzb{};          // nodeOcclusion のとき: 判定に使う Hi-Z
			RGBufferHandle audit{};         // 監査(MeshletHierarchyCull.md §13。主ビュー相 1 だけ。クリアはこの走査のクリアが行う)
			// 出力。
			RGBufferHandle hierCounters{};  // 256 B(kHierCounter*)
			RGBufferHandle workList{};      // uint2 × 容量
			RGBufferHandle survivorList{};  // uint2 × 容量
			RGBufferHandle deferredList{};  // uint2 × 容量(二相の相 1 だけ)
			RGBufferHandle hwBits{};        // uint × ceil(capacity / 32)
			RGBufferHandle swBits{};        // hybrid だけ
			RGBufferHandle bitPrefix{};     // uint2 × ceil(capacity / 32)(ブロック = 1024 語の中のプレフィックス)
			RGBufferHandle bitBlockSums{};  // uint2 × ceil(語 / 1024)(ブロックの合計 → 走査 2 でベース)
			RGBufferHandle judgeArgs{};     // 16 B(判定の起動引数。段のカーネルが書く)
			RGBufferHandle scatterArgs{};   // 16 B(BitScan が書く)
			RGBufferHandle deferredArgs{};  // 16 B(二相の相 1 だけ。BitScan が書く)
			RGBufferHandle deferredNodes{};    // uint2 × 容量(nodeOcclusion だけ。件数 = hierCounters[byte20])
			RGBufferHandle deferredNodeArgs{}; // 16 B(nodeOcclusion だけ。相 2 の再判定の起動引数。BitScan が書く)
		};

		constexpr uint32_t kMaxHierarchyViews{ 8 }; // MeshletCullPass::kMaxMultiViews と同じ

		[[nodiscard]] uint64_t HierarchyBitWords(const uint32_t capacity) noexcept
		{
			return (static_cast<uint64_t>(capacity) + 31) / 32;
		}
		constexpr uint64_t kBitBlockWords{ 1024 }; // MeshletCull.slang の kBitBlockWords
		[[nodiscard]] uint64_t HierarchyBitBlocks(const uint32_t capacity) noexcept
		{
			return (HierarchyBitWords(capacity) + kBitBlockWords - 1) / kBitBlockWords;
		}

		/**
		* 段ごとの走査のパスを積む(ビューごとに 1 回ずつ、ステージごとに 1 パス): クリア(カウンタ・bitset)→ seed(段 0)→ 段 1..levelCount。
		* 判定(CsMeshletCullWork)・BitScan・BitScatter は呼び出し側が積む(bases[v].hierarchyListCapacity を使う)。
		* levelCount = シーンの木の最大の深さ + 1(≥ 1。段 k の起動引数は段 k − 1 の最後のグループが書く)。
		*/
		void AddHierarchyTraversal(rhi::Device& device, const HierarchyPipelines& pipelines, RenderGraph& graph, const MeshletScene& scene,
			const Span<const MeshletCullConstants> bases, HierarchyViewIo* io, const uint32_t viewCount, const bool multi, const uint32_t levelCount)
		{
			ZEN_ASSERT(levelCount >= 1 && levelCount < kHierarchyMaxLevels);
			RGBufferHandle nodeList[kMaxHierarchyViews][2]{};
			// 段 k(1..levelCount)の起動引数(段 0 = seed は CPU が起動する)。
			RGBufferHandle levelArgs[kMaxHierarchyViews][kHierarchyMaxLevels]{};
			for (uint32_t v{ 0 }; v < viewCount; ++v)
			{
				const uint32_t capacity{ bases[v].visibleMeshletCapacity };
				const uint64_t listBytes{ (std::max)(uint64_t{ bases[v].hierarchyListCapacity }, uint64_t{ 1 }) * 8 };
				const uint64_t words{ (std::max)(HierarchyBitWords(capacity), uint64_t{ 1 }) };
				io[v].hierCounters = graph.CreateBuffer(u8"MeshletHierarchyCounters", MeshletCullPassMakeRawBufferDesc(kHierCountersBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				io[v].workList = graph.CreateBuffer(u8"MeshletHierarchyWork", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv));
				io[v].survivorList = graph.CreateBuffer(u8"MeshletHierarchySurvivors", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				io[v].hwBits = graph.CreateBuffer(u8"MeshletHierarchyHwBits", MeshletCullPassMakeRawBufferDesc(words * 4, kMeshletCullPassUavSrv));
				if (io[v].hybrid)
				{
					io[v].swBits = graph.CreateBuffer(u8"MeshletHierarchySwBits", MeshletCullPassMakeRawBufferDesc(words * 4, kMeshletCullPassUavSrv));
				}
				io[v].bitPrefix = graph.CreateBuffer(u8"MeshletHierarchyBitPrefix", MeshletCullPassMakeRawBufferDesc(words * 8, kMeshletCullPassUavSrv));
				io[v].bitBlockSums = graph.CreateBuffer(u8"MeshletHierarchyBitBlockSums",
					MeshletCullPassMakeRawBufferDesc((std::max)(HierarchyBitBlocks(capacity), uint64_t{ 1 }) * 8, kMeshletCullPassUavSrv));
				io[v].judgeArgs = graph.CreateBuffer(u8"MeshletHierarchyJudgeArgs", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
				io[v].scatterArgs = graph.CreateBuffer(u8"MeshletHierarchyScatterArgs", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
				if (io[v].deferred)
				{
					io[v].deferredList = graph.CreateBuffer(u8"MeshletHierarchyDeferred", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
					io[v].deferredArgs = graph.CreateBuffer(u8"MeshletHierarchyDeferredArgs", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
				}
				if (io[v].deferNodes)
				{
					io[v].deferredNodes = graph.CreateBuffer(u8"MeshletHierarchyDeferredNodes", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv));
					io[v].deferredNodeArgs = graph.CreateBuffer(u8"MeshletHierarchyDeferredNodeArgs",
						MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
				}
				nodeList[v][0] = graph.CreateBuffer(u8"MeshletHierarchyNodesA", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv));
				nodeList[v][1] = graph.CreateBuffer(u8"MeshletHierarchyNodesB", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv));
				for (uint32_t level{ 1 }; level <= levelCount; ++level)
				{
					levelArgs[v][level] = graph.CreateBuffer(u8"MeshletHierarchyLevelArgs", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
				}
			}

			// ---- クリア: カウンタ(256 B)と HW / SW の bitset(capacity ぶん)。 ----
			struct ClearData final
			{
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
				RGBufferReadAccess cullCounters[kMaxHierarchyViews]{}; // 予約した枠の数(bitset は範囲の中だけ消す)
				RGBufferWriteAccess hwBits[kMaxHierarchyViews]{};
				RGBufferWriteAccess swBits[kMaxHierarchyViews]{};
				RGBufferWriteAccess audit[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ClearData>(multi ? u8"MeshletHierarchyClearMulti" : u8"MeshletHierarchyClear",
				[&](ComputePassBuilder& builder, ClearData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.counters[v] = builder.Write(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.cullCounters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.hwBits[v] = builder.Write(io[v].hwBits, rhi::PipelineAccess::UavCompute);
						if (io[v].audit.IsValid()) { data.audit[v] = builder.Write(io[v].audit, rhi::PipelineAccess::UavCompute); }
						if (io[v].swBits.IsValid())
						{
							data.swBits[v] = builder.Write(io[v].swBits, rhi::PipelineAccess::UavCompute);
						}
					}
				},
				[device = &device, pipeline = pipelines.clear, bases, viewCount](
					const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.hierarchyLevel = 0u; // 相 1 = カウンタも 0 にする
						constants.hierCountersUav = registry.GetUavIndex(data.counters[v]);
						constants.countersSrv = registry.GetSrvIndex(data.cullCounters[v]);
						constants.hwBitsUav = registry.GetUavIndex(data.hwBits[v]);
						constants.swBitsUav = data.swBits[v].IsValid() ? registry.GetUavIndex(data.swBits[v]) : 0xFFFFFFFFu;
						uint64_t auditWords{ 0 };
						if (data.audit[v].IsValid())
						{
							constants.auditUavPlusOne = registry.GetUavIndex(data.audit[v]) + 1u;
							auditWords = 16u * 8u + uint64_t{ constants.instanceCount } * 8u; // MeshletCull.slang の kAuditLevelBytes / 4 + インスタンス × 8
						}
						UploadPassConstants(*device, ctx, constants);
						const uint64_t words{ (std::max)((std::max)(HierarchyBitWords(constants.visibleMeshletCapacity), uint64_t{ 64 }), auditWords) };
						DispatchTiled2D(ctx, static_cast<uint32_t>((words + 63) / 64));
					}
				});

			// ---- seed(段 0): 1 スレッド = 1 インスタンス。段ごとの木の根を判定して段 0 の一覧へ。最後のグループが段 1 と判定の引数を書く。 ----
			struct SeedData final
			{
				RGBufferReadAccess visibleInstances[kMaxHierarchyViews]{};
				RGBufferReadAccess cullCounters[kMaxHierarchyViews]{};
				RGBufferReadAccess cascadeFit[kMaxHierarchyViews]{};
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess nodes[kMaxHierarchyViews]{};
				RGBufferWriteAccess work[kMaxHierarchyViews]{}; // 根が葉のメッシュはここで仕事を積む
				RGBufferWriteAccess nextArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess judgeArgs[kMaxHierarchyViews]{};
				RGTextureSRV hzb[kMaxHierarchyViews]{};                  // ノードの遮蔽(前フレームの Hi-Z)
				RGBufferWriteAccess deferredNodes[kMaxHierarchyViews]{}; // ノードの遮蔽: 退避のノードの一覧
				RGBufferWriteAccess audit[kMaxHierarchyViews]{};         // 監査(主ビュー相 1 だけ)
				RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload → 読み edge)
				RGBufferReadAccess sceneMeshes{};
				RGBufferReadAccess scenePrev{};      // ノードの遮蔽: 前フレームの変換
			};
			bool anyNodeOcclusion{ false };
			for (uint32_t v{ 0 }; v < viewCount; ++v)
			{
				anyNodeOcclusion = anyNodeOcclusion || io[v].nodeOcclusion;
			}
			graph.AddComputePass<SeedData>(multi ? u8"MeshletHierarchySeedMulti" : u8"MeshletHierarchySeed",
				[&](ComputePassBuilder& builder, SeedData& data)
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
						data.nodes[v] = builder.Write(nodeList[v][0], rhi::PipelineAccess::UavCompute);
						data.work[v] = builder.Write(io[v].workList, rhi::PipelineAccess::UavCompute);
						data.nextArgs[v] = builder.Write(levelArgs[v][1], rhi::PipelineAccess::UavCompute);
						data.judgeArgs[v] = builder.Write(io[v].judgeArgs, rhi::PipelineAccess::UavCompute);
						if (io[v].nodeOcclusion)
						{
							data.hzb[v] = builder.Read(graph.CreateSRV(io[v].hzb));
						}
						if (io[v].deferNodes)
						{
							data.deferredNodes[v] = builder.Write(io[v].deferredNodes, rhi::PipelineAccess::UavCompute);
						}
						if (io[v].audit.IsValid()) { data.audit[v] = builder.ReadWrite(io[v].audit, rhi::PipelineAccess::UavCompute); }
					}
					if (anyNodeOcclusion)
					{
						data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
					}
				},
				[device = &device, pipeline = pipelines.seed, bases, viewCount](
					const RenderGraphRegistry& registry, const SeedData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.hierarchyLevel = 0u;
						constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
						constants.countersSrv = registry.GetSrvIndex(data.cullCounters[v]);
						if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
						constants.hierCountersUav = registry.GetUavIndex(data.counters[v]);
						constants.nodeListOutUav = registry.GetUavIndex(data.nodes[v]);
						constants.workListUav = registry.GetUavIndex(data.work[v]);
						constants.nextLevelArgsUav = registry.GetUavIndex(data.nextArgs[v]);
						constants.judgeArgsUav = registry.GetUavIndex(data.judgeArgs[v]);
						if (data.hzb[v].IsValid())
						{
							constants.hzbSrv = registry.GetSrvIndex(data.hzb[v]);
						}
						if (data.deferredNodes[v].IsValid())
						{
							constants.deferredNodeListUav = registry.GetUavIndex(data.deferredNodes[v]);
						}
						if (data.audit[v].IsValid()) { constants.auditUavPlusOne = registry.GetUavIndex(data.audit[v]) + 1u; }
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, (constants.instanceCount + 63) / 64); // 1 スレッド = 1 インスタンス(シェーダは同じ式で起動数を求める)
					}
				});

			// ---- 段 k = 1..levelCount: 1 スレッド = 段 k − 1 の一覧の 1 件(DispatchIndirect)。 ----
			struct LevelData final
			{
				RGBufferReadAccess args[kMaxHierarchyViews]{};
				RGBufferReadAccess nodesIn[kMaxHierarchyViews]{};
				RGBufferReadAccess visibleInstances[kMaxHierarchyViews]{};
				RGBufferReadAccess cullCounters[kMaxHierarchyViews]{};
				RGBufferReadAccess cascadeFit[kMaxHierarchyViews]{};
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess nodesOut[kMaxHierarchyViews]{};
				RGBufferWriteAccess work[kMaxHierarchyViews]{};
				RGBufferWriteAccess nextArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess judgeArgs[kMaxHierarchyViews]{};
				RGTextureSRV hzb[kMaxHierarchyViews]{};
				RGBufferWriteAccess deferredNodes[kMaxHierarchyViews]{};
				RGBufferWriteAccess audit[kMaxHierarchyViews]{};
				RGBufferReadAccess sceneInstances{};
				RGBufferReadAccess sceneMeshes{};
				RGBufferReadAccess scenePrev{};
				uint32_t level{ 0 };
			};
			for (uint32_t level{ 1 }; level <= levelCount; ++level)
			{
				graph.AddComputePass<LevelData>(multi ? u8"MeshletHierarchyLevelMulti" : u8"MeshletHierarchyLevel",
					[&, level](ComputePassBuilder& builder, LevelData& data)
					{
						data.level = level;
						data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
						data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
						for (uint32_t v{ 0 }; v < viewCount; ++v)
						{
							data.args[v] = builder.Read(levelArgs[v][level], rhi::PipelineAccess::IndirectArgs);
							data.nodesIn[v] = builder.Read(nodeList[v][(level - 1) & 1], rhi::PipelineAccess::SrvCompute);
							data.visibleInstances[v] = builder.Read(io[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
							data.cullCounters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
							if (io[v].cascadeFit.IsValid())
							{
								data.cascadeFit[v] = builder.Read(io[v].cascadeFit, rhi::PipelineAccess::SrvCompute);
							}
							data.counters[v] = builder.ReadWrite(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
							// 段の出力の一覧と仕事の一覧は追記(件数はカウンタ)。前の段が書いた中身を壊さない = ReadWrite。
							data.nodesOut[v] = builder.ReadWrite(nodeList[v][level & 1], rhi::PipelineAccess::UavCompute);
							data.work[v] = builder.ReadWrite(io[v].workList, rhi::PipelineAccess::UavCompute);
							if (level < levelCount)
							{
								data.nextArgs[v] = builder.Write(levelArgs[v][level + 1], rhi::PipelineAccess::UavCompute);
							}
							data.judgeArgs[v] = builder.ReadWrite(io[v].judgeArgs, rhi::PipelineAccess::UavCompute);
							if (io[v].nodeOcclusion)
							{
								data.hzb[v] = builder.Read(graph.CreateSRV(io[v].hzb));
							}
							if (io[v].deferNodes)
							{
								data.deferredNodes[v] = builder.ReadWrite(io[v].deferredNodes, rhi::PipelineAccess::UavCompute); // 段をまたいで追記
							}
							if (io[v].audit.IsValid()) { data.audit[v] = builder.ReadWrite(io[v].audit, rhi::PipelineAccess::UavCompute); }
						}
						if (anyNodeOcclusion)
						{
							data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
						}
					},
					[device = &device, pipeline = pipelines.level, bases, viewCount](
						const RenderGraphRegistry& registry, const LevelData& data, rhi::CommandContext& ctx)
					{
						ctx.SetPipeline(pipeline);
						for (uint32_t v{ 0 }; v < viewCount; ++v)
						{
							MeshletCullConstants constants{ bases[v] };
							constants.hierarchyLevel = data.level;
							constants.nodeListInSrv = registry.GetSrvIndex(data.nodesIn[v]);
							constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
							constants.countersSrv = registry.GetSrvIndex(data.cullCounters[v]);
							if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
							constants.hierCountersUav = registry.GetUavIndex(data.counters[v]);
							constants.nodeListOutUav = registry.GetUavIndex(data.nodesOut[v]);
							constants.workListUav = registry.GetUavIndex(data.work[v]);
							constants.nextLevelArgsUav = data.nextArgs[v].IsValid() ? registry.GetUavIndex(data.nextArgs[v]) : 0xFFFFFFFFu;
							constants.judgeArgsUav = registry.GetUavIndex(data.judgeArgs[v]);
							if (data.hzb[v].IsValid())
							{
								constants.hzbSrv = registry.GetSrvIndex(data.hzb[v]);
							}
							if (data.deferredNodes[v].IsValid())
							{
								constants.deferredNodeListUav = registry.GetUavIndex(data.deferredNodes[v]);
							}
							if (data.audit[v].IsValid()) { constants.auditUavPlusOne = registry.GetUavIndex(data.audit[v]) + 1u; }
							UploadPassConstants(*device, ctx, constants);
							ctx.DispatchIndirect(registry.GetBuffer(data.args[v]), 0);
						}
					});
			}
		}

		// 判定(CsMeshletCullWork)の後の bit の詰め: BitScan(1 グループ)→ BitScatter(生存 1 件 = 1 スレッド。DispatchIndirect)。
		// 相 1(append = false): counters[8] / [16] と DispatchMesh / HW / SW の起動引数を書く(CsMeshletCompactScan と同じ契約)。
		// 相 2(append = true): 相 1 の密リストの末尾へ追記し、counters[12] と相 2 の起動引数を書く。
		struct BitCompactionIo final
		{
			RGBufferHandle hierCounters{};
			RGBufferHandle survivorList{};
			RGBufferHandle visibleInstances{};
			RGBufferHandle counters{};
			RGBufferHandle hwBits{};
			RGBufferHandle swBits{};
			RGBufferHandle bitPrefix{};
			RGBufferHandle bitBlockSums{};
			RGBufferHandle scatterArgs{};
			RGBufferHandle deferredArgs{};   // 相 1 の二相だけ
			RGBufferHandle deferredNodeArgs{}; // 相 1 のノードの遮蔽だけ(相 2 の退避ノードの再判定の起動引数)
			RGBufferHandle meshDispatchArgs{};
			RGBufferHandle hwDispatchArgs{}; // 2 区画に詰めるときだけ
			RGBufferHandle swDispatchArgs{};
			RGBufferHandle swTileArgs{};
			RGBufferHandle compactedList{};
			RGBufferHandle compactedClass{}; // hybrid だけ
			bool append{ false };
		};

		void AddBitCompaction(rhi::Device& device, const rhi::PipelineHandle blockScanPipeline, const rhi::PipelineHandle scanPipeline,
			const rhi::PipelineHandle scatterPipeline, RenderGraph& graph, const Span<const MeshletCullConstants> bases, const BitCompactionIo* io,
			const uint32_t viewCount, const bool multi)
		{
			// ---- 走査 1(ブロック並列): 語ごとのブロック内プレフィックスとブロックの合計。起動は容量ぶん(範囲の外は 0)。 ----
			struct BlockScanData final
			{
				RGBufferReadAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess hwBits[kMaxHierarchyViews]{}; // 読みだけだが UAV bind
				RGBufferWriteAccess swBits[kMaxHierarchyViews]{};
				RGBufferWriteAccess bitPrefix[kMaxHierarchyViews]{};
				RGBufferWriteAccess blockSums[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<BlockScanData>(multi ? u8"MeshletBitBlockScanMulti" : (io[0].append ? u8"MeshletBitBlockScan2" : u8"MeshletBitBlockScan"),
				[&](ComputePassBuilder& builder, BlockScanData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.counters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.hwBits[v] = builder.ReadWrite(io[v].hwBits, rhi::PipelineAccess::UavCompute);
						if (io[v].swBits.IsValid()) { data.swBits[v] = builder.ReadWrite(io[v].swBits, rhi::PipelineAccess::UavCompute); }
						data.bitPrefix[v] = builder.Write(io[v].bitPrefix, rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.Write(io[v].bitBlockSums, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &device, pipeline = blockScanPipeline, bases, viewCount](
					const RenderGraphRegistry& registry, const BlockScanData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.hwBitsUav = registry.GetUavIndex(data.hwBits[v]);
						constants.swBitsUav = data.swBits[v].IsValid() ? registry.GetUavIndex(data.swBits[v]) : 0xFFFFFFFFu;
						constants.bitPrefixUav = registry.GetUavIndex(data.bitPrefix[v]);
						constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, static_cast<uint32_t>((std::max)(HierarchyBitBlocks(constants.visibleMeshletCapacity), uint64_t{ 1 })));
					}
				});

			struct ScanData final
			{
				RGBufferWriteAccess hierCounters[kMaxHierarchyViews]{}; // 読みだけ(アトミック)だが UAV bind
				RGBufferWriteAccess blockSums[kMaxHierarchyViews]{};    // in-place で排他プレフィックスへ
				RGBufferWriteAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess meshDispatchArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess hwDispatchArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess swDispatchArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess swTileArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess compactedList[kMaxHierarchyViews]{}; // 起動端数の空きマーカー
				RGBufferWriteAccess scatterArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess deferredArgs[kMaxHierarchyViews]{};
				RGBufferWriteAccess deferredNodeArgs[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ScanData>(multi ? u8"MeshletBitScanMulti" : (io[0].append ? u8"MeshletBitScan2" : u8"MeshletBitScan"),
				[&](ComputePassBuilder& builder, ScanData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.hierCounters[v] = builder.ReadWrite(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.ReadWrite(io[v].bitBlockSums, rhi::PipelineAccess::UavCompute);
						data.counters[v] = builder.ReadWrite(io[v].counters, rhi::PipelineAccess::UavCompute);
						// 相 1: スキャン / 埋めが書いた「予約総数」の引数を生存数で上書き。相 2: 相 2 専用の引数。
						data.meshDispatchArgs[v] = io[v].append ? builder.Write(io[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute)
							: builder.ReadWrite(io[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
						if (io[v].hwDispatchArgs.IsValid())
						{
							data.hwDispatchArgs[v] = builder.Write(io[v].hwDispatchArgs, rhi::PipelineAccess::UavCompute);
							data.swDispatchArgs[v] = builder.Write(io[v].swDispatchArgs, rhi::PipelineAccess::UavCompute);
						}
						if (io[v].swTileArgs.IsValid()) { data.swTileArgs[v] = builder.Write(io[v].swTileArgs, rhi::PipelineAccess::UavCompute); }
						// 相 1 は密リストの最初の書き手、相 2 は相 1 の密リストの末尾への部分書き込み。
						data.compactedList[v] = io[v].append ? builder.ReadWrite(io[v].compactedList, rhi::PipelineAccess::UavCompute)
							: builder.Write(io[v].compactedList, rhi::PipelineAccess::UavCompute);
						data.scatterArgs[v] = builder.Write(io[v].scatterArgs, rhi::PipelineAccess::UavCompute);
						if (io[v].deferredArgs.IsValid())
						{
							data.deferredArgs[v] = builder.Write(io[v].deferredArgs, rhi::PipelineAccess::UavCompute);
						}
						if (io[v].deferredNodeArgs.IsValid())
						{
							data.deferredNodeArgs[v] = builder.Write(io[v].deferredNodeArgs, rhi::PipelineAccess::UavCompute);
						}
					}
				},
				[device = &device, pipeline = scanPipeline, bases, viewCount](
					const RenderGraphRegistry& registry, const ScanData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.hierCountersUav = registry.GetUavIndex(data.hierCounters[v]);
						constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
						constants.countersUav = registry.GetUavIndex(data.counters[v]);
						constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs[v]);
						constants.hwDispatchArgsUav = data.hwDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.hwDispatchArgs[v]) : 0u;
						constants.swDispatchArgsUav = data.swDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.swDispatchArgs[v]) : 0u;
						constants.swTileArgsUav = data.swTileArgs[v].IsValid() ? registry.GetUavIndex(data.swTileArgs[v]) : 0xFFFFFFFFu;
						constants.compactedListUav = registry.GetUavIndex(data.compactedList[v]);
						constants.scatterArgsUav = registry.GetUavIndex(data.scatterArgs[v]);
						constants.deferredArgsUav = data.deferredArgs[v].IsValid() ? registry.GetUavIndex(data.deferredArgs[v]) : 0xFFFFFFFFu;
						// 定数の既定 0 は有効な番号に見える = 束縛しないときは明示で無効にする。
						constants.deferredNodeArgsUav = data.deferredNodeArgs[v].IsValid() ? registry.GetUavIndex(data.deferredNodeArgs[v]) : 0xFFFFFFFFu;
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(1, 1, 1);
					}
				});

			struct ScatterData final
			{
				RGBufferReadAccess args[kMaxHierarchyViews]{};
				RGBufferWriteAccess hierCounters[kMaxHierarchyViews]{}; // 読みだけ(アトミック)だが UAV bind
				RGBufferReadAccess survivors[kMaxHierarchyViews]{};
				RGBufferReadAccess visibleInstances[kMaxHierarchyViews]{};
				RGBufferReadAccess counters[kMaxHierarchyViews]{};
				RGBufferWriteAccess hwBits[kMaxHierarchyViews]{};   // 読みだけだが UAV bind
				RGBufferWriteAccess swBits[kMaxHierarchyViews]{};
				RGBufferWriteAccess bitPrefix[kMaxHierarchyViews]{};
				RGBufferWriteAccess blockSums[kMaxHierarchyViews]{};
				RGBufferWriteAccess compactedList[kMaxHierarchyViews]{};
				RGBufferWriteAccess compactedClass[kMaxHierarchyViews]{};
			};
			graph.AddComputePass<ScatterData>(multi ? u8"MeshletBitScatterMulti" : (io[0].append ? u8"MeshletBitScatter2" : u8"MeshletBitScatter"),
				[&](ComputePassBuilder& builder, ScatterData& data)
				{
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						data.args[v] = builder.Read(io[v].scatterArgs, rhi::PipelineAccess::IndirectArgs);
						data.hierCounters[v] = builder.ReadWrite(io[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.survivors[v] = builder.Read(io[v].survivorList, rhi::PipelineAccess::SrvCompute);
						data.visibleInstances[v] = builder.Read(io[v].visibleInstances, rhi::PipelineAccess::SrvCompute);
						data.counters[v] = builder.Read(io[v].counters, rhi::PipelineAccess::SrvCompute);
						data.hwBits[v] = builder.ReadWrite(io[v].hwBits, rhi::PipelineAccess::UavCompute);
						if (io[v].swBits.IsValid()) { data.swBits[v] = builder.ReadWrite(io[v].swBits, rhi::PipelineAccess::UavCompute); }
						data.bitPrefix[v] = builder.ReadWrite(io[v].bitPrefix, rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.ReadWrite(io[v].bitBlockSums, rhi::PipelineAccess::UavCompute);
						data.compactedList[v] = builder.ReadWrite(io[v].compactedList, rhi::PipelineAccess::UavCompute); // 走査が端数を埋めた後の部分書き込み
						if (io[v].compactedClass.IsValid())
						{
							// 相2 の追記は相1 の分類 [0, n1) を残したまま末尾へ書く = ReadWrite。
							data.compactedClass[v] = io[v].append
								? builder.ReadWrite(io[v].compactedClass, rhi::PipelineAccess::UavCompute)
								: builder.Write(io[v].compactedClass, rhi::PipelineAccess::UavCompute);
						}
					}
				},
				[device = &device, pipeline = scatterPipeline, bases, viewCount](
					const RenderGraphRegistry& registry, const ScatterData& data, rhi::CommandContext& ctx)
				{
					ctx.SetPipeline(pipeline);
					for (uint32_t v{ 0 }; v < viewCount; ++v)
					{
						MeshletCullConstants constants{ bases[v] };
						constants.hierCountersUav = registry.GetUavIndex(data.hierCounters[v]);
						constants.survivorListSrv = registry.GetSrvIndex(data.survivors[v]);
						constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
						constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
						constants.hwBitsUav = registry.GetUavIndex(data.hwBits[v]);
						constants.swBitsUav = data.swBits[v].IsValid() ? registry.GetUavIndex(data.swBits[v]) : 0xFFFFFFFFu;
						constants.bitPrefixUav = registry.GetUavIndex(data.bitPrefix[v]);
						constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
						constants.compactedListUav = registry.GetUavIndex(data.compactedList[v]);
						constants.compactedClassUav = data.compactedClass[v].IsValid() ? registry.GetUavIndex(data.compactedClass[v]) : 0u;
						constants.swPixelThreshold = data.compactedClass[v].IsValid() ? bases[v].swPixelThreshold : 0.0f;
						UploadPassConstants(*device, ctx, constants);
						ctx.DispatchIndirect(registry.GetBuffer(data.args[v]), 0);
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
		_hierarchyClearPipeline = makeComputePipeline("CsMeshletHierarchyClear", u8"MeshletHierarchyClear");
		_auditMeshesPipeline = makeComputePipeline("CsMeshletAuditMeshes", u8"MeshletAuditMeshes");
		_hierarchySeedPipeline = makeComputePipeline("CsMeshletHierarchySeed", u8"MeshletHierarchySeed");
		_hierarchyLevelPipeline = makeComputePipeline("CsMeshletHierarchyLevel", u8"MeshletHierarchyLevel");
		_meshletCullWorkPipeline = makeComputePipeline("CsMeshletCullWork", u8"MeshletCullWork");
		_deferredCullListPipeline = makeComputePipeline("CsDeferredCullList", u8"MeshletDeferredCullList");
		_hierarchyRetestPipeline = makeComputePipeline("CsMeshletHierarchyRetestNodes", u8"MeshletHierarchyRetestNodes");
		_bitBlockScanPipeline = makeComputePipeline("CsMeshletBitBlockScan", u8"MeshletBitBlockScan");
		_bitScanPipeline = makeComputePipeline("CsMeshletBitScan", u8"MeshletBitScan");
		_bitScatterPipeline = makeComputePipeline("CsMeshletBitScatter", u8"MeshletBitScatter");
		_meshletCullPipeline = makeComputePipeline("CsMeshletCull", u8"MeshletCull");
		_deferredCullPipeline = makeComputePipeline("CsDeferredCull", u8"MeshletDeferredCull");
		_compactScanPipeline = makeComputePipeline("CsMeshletCompactScan", u8"MeshletCompactScan");
		_compactScatterPipeline = makeComputePipeline("CsMeshletCompactScatter", u8"MeshletCompactScatter");
		_classifyMarkPipeline = makeComputePipeline("CsOcclusionClassifyMark", u8"OcclusionClassifyMark");
		_classifyHistoPipeline = makeComputePipeline("CsOcclusionClassifyHisto", u8"OcclusionClassifyHisto");
		_classifyInstancesPipeline = makeComputePipeline("CsOcclusionClassifyInstances", u8"OcclusionClassifyInstances");
	}

	MeshletCullPass::~MeshletCullPass()
	{
	}

	namespace
	{
		// 印の初期化は InstanceCull、OR はクラスタ判定だけ。その他の entry は無効 index のままにする。
		void ApplySwTileConstants(MeshletCullConstants& base, const MeshletCullViewParams& view)
		{
			base.swTileMarksUav = 0xFFFFFFFFu;
			base.swTileArgsUav = 0xFFFFFFFFu;
			if (!view.swTileMarks.IsValid()) { return; }
			ZEN_ASSERT(view.swTileWidth > 0 && view.swTileHeight > 0 && view.swPixelThreshold > 0.0f);
			ZEN_ASSERT(!view.occlusionOrtho && !view.cascadeFit.IsValid()); // 現在の reverse-Z 主ビュー用
			base.swTileWidth = view.swTileWidth;
			base.swTileHeight = view.swTileHeight;
			std::memcpy(&base.swTileViewProj, &view.swTileViewProj, sizeof(base.swTileViewProj));
		}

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

		// 使用 / 要求のリストを定数へ(束縛したときだけ。束縛しないパスは ApplyStreamingConstants の無効値のまま = 印を出さない)。
		void ApplyFeedbackBindings(MeshletCullConstants& constants, const RenderGraphRegistry& registry, const RGBufferWriteAccess& useList,
			const RGBufferWriteAccess& requestList, const MeshStreamingFeedback& feedback)
		{
			if (!useList.IsValid())
			{
				return;
			}
			constants.useListUav = registry.GetUavIndex(useList);
			constants.requestListUav = registry.GetUavIndex(requestList);
			constants.useListCapacity = feedback.useCapacity;
			constants.requestListCapacity = feedback.requestCapacity;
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

		// **スロット詰め(compaction)**: occlusionDebug 以外は常に有効(occludedFlags が疎 index 前提のため debug のみ疎リスト直ラスタ)。
		// 二相も対応済み: 相1は通常の詰め、相2の復活分は AddDeferredCullPass の追記詰めが同じ密リストの末尾([n1, n1+n2))へ載せる =
		// payload スロット空間が一本化され、リゾルブは密リストだけを読む。DAG は可視インスタンスの全クラスタを予約する(cut は一部)ため、
		// 詰めないと空グループ起動が実描画の数倍になる。
		const bool compact{ !(view.occlusionEnabled && view.hzb.IsValid() && view.occlusionDebug) };
		// 木の経路(Docs/Design/MeshletHierarchyCull.md §8): 予約は今のまま、判定する仕事を木で絞り、結果はスロットの bit から詰める。
		// 疎の候補 / 退避 / 分類のバッファとブロック生存数は持たない。詰める経路だけ。
		const bool hierarchy{ view.hierarchyCull != 0 && compact };

		// counters は末尾で count buffer(IndirectArgs)としても読まれるため Indirect も付ける。
		outputs.counters = graph.CreateBuffer(u8"MeshletCounters",
			MeshletCullPassMakeRawBufferDesc(kCountersBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
		outputs.visibleInstances = graph.CreateBuffer(u8"MeshletVisibleInstances",
			MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(scene.InstanceCount()) * 16, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
		// 疎の候補リスト(カリングが予約スロットへ直接書く)。compaction 有効時はこの後の 3 パスで
		// 密リストへ詰め、outputs.visibleList はそちらを指す(消費側は形式不変で透過)。木の経路は持たない。
		RGBufferHandle candidateList{};
		if (!hierarchy)
		{
			candidateList = graph.CreateBuffer(u8"MeshletCandidateList",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
			outputs.visibleList = candidateList; // 既定=疎(compaction 時に下で密リストへ差し替え)
		}
		// dispatch args は **1 コマンド**(D3D12_DISPATCH_MESH_ARGUMENTS = グループ数 xyz)。スキャンが書く。
		outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgs",
			MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
		// CsMeshletCull(スロット中心=1スレッド1スロット)用の dispatch 引数。スキャンが書く。
		const RGBufferHandle cullDispatchArgs{ graph.CreateBuffer(u8"MeshletCullDispatchArgs",
			MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect)) };
		// debug: per-slot occluded フラグ(occlusionDebug 時のみ書き込む。可視化用)。
		outputs.occludedFlags = graph.CreateBuffer(u8"MeshletOccludedFlags",
			MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
		// debug: occlusion 判定の集計(固定 4 KiB。occlusionDebug 時のみ。CPU が readback してログ。256B 以降は診断の分類の度数)。
		outputs.occlusionProbe = graph.CreateBuffer(u8"MeshletOcclusionProbe",
			MeshletCullPassMakeRawBufferDesc(kMeshletOcclusionProbeBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
		// 診断(r.VisBuffer.OcclusionDebug 2): スロットの分類 uint2 とインスタンスの OR(MeshletCookQuality.md §31)。
		const bool occlusionClassify{ view.occlusionClassify && view.occlusionDebug && view.occlusionEnabled && view.hzb.IsValid() };
		if (occlusionClassify)
		{
			outputs.occlusionClass = graph.CreateBuffer(u8"MeshletOcclusionClass",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kMeshletCullPassUavSrv));
			outputs.occlusionInstanceFlags = graph.CreateBuffer(u8"MeshletOcclusionInstanceFlags",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>((std::max)(scene.InstanceCount(), 1u)) * 4, kMeshletCullPassUavSrv));
		}
		// 二相 render-once: 相1 で occluded だったクラスタの退避先(相2 が hzb1 再判定する)。
		const bool twoPhaseDeferred{ view.twoPhaseDeferred && view.occlusionEnabled && view.hzb.IsValid() };
		if (twoPhaseDeferred && !hierarchy) // 木の経路の退避は密の一覧(AddHierarchyTraversal が作る)
		{
			outputs.deferredList = graph.CreateBuffer(u8"MeshletDeferredList",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
		}
		// ハイブリッド SW/HW 分類(uint/slot)。カリングが1回だけ判定し、両ラスタは読むだけ。
		const bool hybridClassify{ view.swPixelThreshold > 0.0f };
		RGBufferHandle sparseSlotClass{};
		if (hybridClassify && !hierarchy) // 木の経路は担当を生存の一覧に持つ(疎の表は無い)
		{
			sparseSlotClass = graph.CreateBuffer(u8"MeshletSlotClass",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kMeshletCullPassUavSrv));
			outputs.slotClass = sparseSlotClass; // compaction 時に下で密版へ差し替え
		}

		RGBufferHandle blockSums{};
		RGBufferHandle compactedList{};
		RGBufferHandle compactedClass{};
		if (compact)
		{
			if (!hierarchy)
			{
				const uint32_t numBlocks{ (outputs.capacity + 63) / 64 };
				blockSums = graph.CreateBuffer(u8"MeshletCompactBlockSums",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kMeshletCullPassUavSrv));
			}
			compactedList = graph.CreateBuffer(u8"MeshletVisibleList",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
			if (hybridClassify)
			{
				compactedClass = graph.CreateBuffer(u8"MeshletSlotClassCompacted",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(outputs.capacity) * 4, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				// 2 区画(HW 担当 → SW 担当)に詰めて、区画ごとの起動引数を出す。
				outputs.hwDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsHw",
					MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				outputs.swDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsSw",
					MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				if (view.swTileMarks.IsValid())
				{
					outputs.swTileArgs = graph.CreateBuffer(u8"MeshletSwTileArgs",
						MeshletCullPassMakeRawBufferDesc(32, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				}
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
		base.maskedLodPixelThreshold = view.maskedLodPixelThreshold;
		base.swPixelThreshold = hybridClassify ? view.swPixelThreshold : 0.0f;
		ApplySwTileConstants(base, view);
		base.partitionByRasterClass = outputs.hwDispatchArgs.IsValid() ? 1u : 0u; // hybrid かつ詰める経路
		// Masked 統合: 除外フラグ(シャドウビュー = hasMasked 除外)と、SW/hybrid 分類の HW 強制用の
		// スロットテーブル。masked が無ければ hasMaskedBuckets=0 でスロットを読まない。
		base.excludeFlagsMask = view.excludeFlagsMask;
		// 影のキャッシュの層(Docs/Design/ShadowCache.md §4.1)。0 = 層で選ばない。
		base.layerSelect = view.layerBits.IsValid() ? view.layerSelect : 0u;
		base.layerBitsSrv = base.layerSelect != 0 ? view.layerBitsSrv : 0xFFFFFFFFu;
		base.minContributionPx = view.minContributionPx;
		base.swClustersPerGroup = view.swClustersPerGroup;
		base.slotsSrv = scene.SlotsSrv();
		base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
		base.hasTwoSidedBuckets = scene.HasTwoSidedBuckets() ? 1u : 0u; // TwoSided スロットはコーンで落とさない
		base.orthoLod = view.orthoLod ? 1u : 0u;             // シャドウカスケード/正射影ビュー = 距離不変 LOD
		base.viewForward = view.viewForward;                  // 透視の LOD 投影 / 正射影のコーンカリング視線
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
		base.occlusionClassify = occlusionClassify ? 1u : 0u;
		base.visBufferWidth = occlusionClassify ? view.classifyWidth : 0u;
		base.visBufferHeight = occlusionClassify ? view.classifyHeight : 0u;
		base.occlusionVertexRefine = (occlusion && view.occlusionVertexRefine) ? 1u : 0u; // 透視の主ビューだけ効く(シェーダが判定)
		base.occlusionClusterBox = (occlusion && view.occlusionClusterBox) ? 1u : 0u; // 主ビュー(透視・正射影)だけ効く(シェーダが判定)
		ApplyStreamingConstants(base, scene);
		const MeshStreamingFeedback streamingFeedback{ view.streamingFeedback };
		MeshStreamer* const streamer{ scene.Streamer() };

		// 順序なしのスロット確保(深度だけのビュー。Docs/Design/MeshletUnorderedSlotAlloc.md): counters を 0 にしてから
		// CsInstanceCull が wave ごとのアトミックで確保し、スキャンの代わりに CsMeshletSlotFill が slotInstance と起動引数を書く。
		// 詰めない経路(occlusionDebug)は対象外。
		const bool unordered{ view.unorderedSlots && !occlusionDebug };
		base.unorderedSlots = unordered ? 1u : 0u;
		// 階層カリング(Docs/Design/MeshletHierarchyCull.md §8): 予約は今のまま、判定する仕事を木で絞る(hierarchy は上で決めた)。
		base.hierarchyMode = hierarchy ? 1u : 0u;
		base.hierarchyPrune = view.hierarchyCull == 1 ? 1u : 0u;
		base.hierarchyListCapacity = outputs.capacity + scene.InstanceCount();
		// ノードを寄与で捨てるのは、寄与の判定があり、このビューが要求を出さないときだけ(平らな判定は印を寄与より前に出す。§8.1)。
		base.hierarchyPruneContribution = (view.minContributionPx > 0.0f
			&& !(streamingFeedback.IsValid() && streamer != nullptr && streamer->IsAvailable())) ? 1u : 0u;
		// ノードの遮蔽(Docs/Design/MeshletHierarchyCull.md §9): 木の経路の二相だけ。相 1 で隠れたノードを退避し、相 2 で判定し直す。
		const bool nodeOcclusion{ hierarchy && twoPhaseDeferred && view.hierarchyNodeOcclusion != 0 };
		base.hierarchyNodeOcclusion = nodeOcclusion
			? (kNodeOcclusionDefer | (view.hierarchyNodeOcclusion >= 2 ? kNodeOcclusionPaged : 0u)) : 0u;
		base.deferredNodeArgsUav = 0xFFFFFFFFu;
		base.deferredNodeListUav = 0xFFFFFFFFu;
		base.deferredNodeListSrv = 0xFFFFFFFFu;
		RGBufferHandle slotInstance{};
		if (unordered)
		{
			// スロット → インスタンスの表は順序なしの従来の判定だけ(木の経路は仕事の一覧がインスタンスを持つ)。
			// counters の初期化は木の経路でも要る(CsInstanceCull がアトミックで足す)。
			if (!hierarchy)
			{
				slotInstance = graph.CreateBuffer(u8"MeshletSlotInstance",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>((std::max)(outputs.capacity, 1u)) * 4, kMeshletCullPassUavSrv));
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
			RGBufferWriteAccess swTileMarks{}; // 既存の先頭 group で初期化
			RGBufferWriteAccess counters{}; // 順序なしだけ(アトミックで予約総数を足す)
			RGTextureSRV hzb{};
			RGBufferReadAccess cascadeFit{};
			RGBufferReadAccess sceneInstances{};  // 順序フック(シェーダは bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			RGBufferReadAccess layerBits{}; // 影のキャッシュの層ビット(順序フック。シェーダは bindless 直読み)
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
				if (view.swTileMarks.IsValid()) { data.swTileMarks = builder.Write(view.swTileMarks, rhi::PipelineAccess::UavCompute); }
				if (unordered) { data.counters = builder.ReadWrite(outputs.counters, rhi::PipelineAccess::UavCompute); }
				if (occlusion) { data.hzb = builder.Read(graph.CreateSRV(view.hzb)); }
				if (cascadeFit) { data.cascadeFit = builder.Read(view.cascadeFit, rhi::PipelineAccess::SrvCompute); }
				if (base.layerSelect != 0) { data.layerBits = builder.Read(view.layerBits, rhi::PipelineAccess::SrvCompute); }
			},
			[device = &_device, pipeline = _instanceCullPipeline, base](
				const RenderGraphRegistry& registry, const InstanceCullPassData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.visibleInstancesUav = registry.GetUavIndex(data.visibleInstances);
				if (data.swTileMarks.IsValid()) { constants.swTileMarksUav = registry.GetUavIndex(data.swTileMarks); }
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
			hierarchyIo.cascadeFit = cascadeFit ? view.cascadeFit : RGBufferHandle{};
			hierarchyIo.hybrid = outputs.hwDispatchArgs.IsValid();
			hierarchyIo.deferred = twoPhaseDeferred;
			hierarchyIo.nodeOcclusion = nodeOcclusion;
			hierarchyIo.deferNodes = nodeOcclusion;
			hierarchyIo.hzb = nodeOcclusion ? view.hzb : RGTextureHandle{};
			if (view.audit)
			{
				// 監査(MeshletHierarchyCull.md §13): インスタンス・段ごと(クリアは木のクリアのパス)と、メッシュごとの木の形(ここで 1 パス)。
				outputs.auditInstanceCount = scene.InstanceCount();
				outputs.auditMeshCount = scene.MeshRecordCount();
				outputs.auditInstances = graph.CreateBuffer(u8"MeshletAuditInstances",
					MeshletCullPassMakeRawBufferDesc((16u * 8u + uint64_t{ outputs.auditInstanceCount } * 8u) * 4u, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				outputs.auditMeshes = graph.CreateBuffer(u8"MeshletAuditMeshes",
					MeshletCullPassMakeRawBufferDesc((std::max)(uint64_t{ outputs.auditMeshCount }, uint64_t{ 1 }) * 22u * 4u, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				hierarchyIo.audit = outputs.auditInstances;
				struct AuditMeshesData final
				{
					RGBufferWriteAccess meshes{};
					RGBufferReadAccess sceneMeshes{};
				};
				graph.AddComputePass<AuditMeshesData>(u8"MeshletAuditMeshes",
					[&](ComputePassBuilder& builder, AuditMeshesData& data)
					{
						data.meshes = builder.Write(outputs.auditMeshes, rhi::PipelineAccess::UavCompute);
						data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
					},
					[device = &_device, pipeline = _auditMeshesPipeline, base, meshCount = outputs.auditMeshCount](
						const RenderGraphRegistry& registry, const AuditMeshesData& data, rhi::CommandContext& ctx)
					{
						MeshletCullConstants constants{ base };
						constants.instanceCount = meshCount; // このパスではメッシュレコードの数
						constants.auditUavPlusOne = registry.GetUavIndex(data.meshes) + 1u;
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, (std::max)((meshCount + 63) / 64, 1u));
					});
			}
			const Span<MeshletCullConstants> hierarchyBases{ graph.AllocateFrameArray<MeshletCullConstants>(1) };
			hierarchyBases[0] = base;
			const uint32_t levelCount{ (std::max)(scene.MaxHierarchyDepth(), 1u) }; // 葉は親の段で展開 = 段数は内部ノードの深さ
			AddHierarchyTraversal(_device, HierarchyPipelines{ _hierarchyClearPipeline, _hierarchySeedPipeline, _hierarchyLevelPipeline },
				graph, scene, Span<const MeshletCullConstants>{ hierarchyBases.data(), 1 }, &hierarchyIo, 1, false, levelCount);
			outputs.hierarchyCounters = hierarchyIo.hierCounters;
			if (twoPhaseDeferred)
			{
				outputs.deferredList = hierarchyIo.deferredList;
				outputs.deferredListIsCompact = true;
				outputs.hierarchyDeferredArgs = hierarchyIo.deferredArgs;
			}
			if (nodeOcclusion)
			{
				outputs.hierarchyDeferredNodes = hierarchyIo.deferredNodes;
				outputs.hierarchyDeferredNodeArgs = hierarchyIo.deferredNodeArgs;
				outputs.hierarchyPhase1Constants = hierarchyBases.data();
				outputs.hierarchyLevelCount = levelCount;
				// 相 2 の判定と印だけの走査が使用 / 要求の印を出す(モード 2 = 退避したページ化メッシュの下のページ)。
				// モード 3 = 印を付けない(計測用: 隠れたページ化メッシュのページが追い出されたときのポップインの比較)。
				if (view.hierarchyNodeOcclusion != 3 && streamingFeedback.IsValid() && streamer != nullptr && streamer->IsAvailable())
				{
					outputs.hierarchyStreamingFeedback = streamingFeedback;
				}
			}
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
			RGBufferWriteAccess occlusionClass{};
			RGBufferWriteAccess occlusionInstanceFlags{};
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
						if (occlusionClassify)
						{
							data.occlusionClass = builder.Write(outputs.occlusionClass, rhi::PipelineAccess::UavCompute);
							data.occlusionInstanceFlags = builder.Write(outputs.occlusionInstanceFlags, rhi::PipelineAccess::UavCompute);
						}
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
					if (data.occlusionClass.IsValid())
					{
						constants.occlusionClassUav = registry.GetUavIndex(data.occlusionClass);
						constants.occlusionInstanceFlagsUav = registry.GetUavIndex(data.occlusionInstanceFlags);
					}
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
						constants.occlusionClassify = 0u;
						UploadPassConstants(*device, ctx, constants);
						DispatchTiled2D(ctx, (base.visibleMeshletCapacity + 63) / 64);
					}
				});
		}

		if (hierarchy)
		{
			// ---- 判定(木の経路): 仕事の一覧 1 件 = 1 スレッド(DispatchIndirect。引数は段のカーネルが書いた)。結果はスロットの bit と
			// 生存 / 退避の一覧へ(§8.2)。 ----
			struct JudgeData
			{
				RGBufferWriteAccess swTileMarks{};
				RGBufferReadAccess args{};
				RGBufferReadAccess work{};
				RGBufferReadAccess visibleInstances{};
				RGBufferReadAccess counters{};
				RGBufferWriteAccess hierCounters{};
				RGBufferWriteAccess hwBits{};
				RGBufferWriteAccess swBits{};
				RGBufferWriteAccess survivors{};
				RGBufferWriteAccess deferred{};
				RGTextureSRV hzb{};
				RGBufferReadAccess cascadeFit{};
				RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload→読み edge)
				RGBufferReadAccess sceneMeshes{};
				RGBufferReadAccess scenePrev{};
				RGBufferReadAccess sceneSlots{};
				StreamingReads streaming{};
				RGBufferWriteAccess stamps{};      // 要求の印(使用 / 要求を出すビューだけ)
				RGBufferWriteAccess useList{};
				RGBufferWriteAccess requestList{};
				RGBufferWriteAccess audit{};       // 監査(主ビュー相 1)
			};
			graph.AddComputePass<JudgeData>(u8"MeshletCullWork",
				[&](ComputePassBuilder& builder, JudgeData& data)
				{
					if (view.swTileMarks.IsValid()) { data.swTileMarks = builder.ReadWrite(view.swTileMarks, rhi::PipelineAccess::UavCompute); }
					DeclareStreamingReads(builder, graph, scene, data.streaming);
					if (streamingFeedback.IsValid() && streamer != nullptr && streamer->IsAvailable())
					{
						data.stamps = builder.ReadWrite(streamer->StampHandle(graph), rhi::PipelineAccess::UavCompute);
						data.useList = builder.ReadWrite(streamingFeedback.useList, rhi::PipelineAccess::UavCompute);
						data.requestList = builder.ReadWrite(streamingFeedback.requestList, rhi::PipelineAccess::UavCompute);
					}
					data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.sceneSlots = builder.Read(scene.SlotsHandle(graph), rhi::PipelineAccess::SrvCompute);
					if (cascadeFit) { data.cascadeFit = builder.Read(view.cascadeFit, rhi::PipelineAccess::SrvCompute); }
					data.args = builder.Read(hierarchyIo.judgeArgs, rhi::PipelineAccess::IndirectArgs);
					data.work = builder.Read(hierarchyIo.workList, rhi::PipelineAccess::SrvCompute);
					data.visibleInstances = builder.Read(outputs.visibleInstances, rhi::PipelineAccess::SrvCompute);
					data.counters = builder.Read(outputs.counters, rhi::PipelineAccess::SrvCompute);
					data.hierCounters = builder.ReadWrite(hierarchyIo.hierCounters, rhi::PipelineAccess::UavCompute);
					data.hwBits = builder.ReadWrite(hierarchyIo.hwBits, rhi::PipelineAccess::UavCompute); // クリア済みへの OR
					if (hierarchyIo.swBits.IsValid()) { data.swBits = builder.ReadWrite(hierarchyIo.swBits, rhi::PipelineAccess::UavCompute); }
					data.survivors = builder.Write(hierarchyIo.survivorList, rhi::PipelineAccess::UavCompute);
					if (twoPhaseDeferred) { data.deferred = builder.Write(hierarchyIo.deferredList, rhi::PipelineAccess::UavCompute); }
					if (occlusion) { data.hzb = builder.Read(graph.CreateSRV(view.hzb)); }
					if (hierarchyIo.audit.IsValid()) { data.audit = builder.ReadWrite(hierarchyIo.audit, rhi::PipelineAccess::UavCompute); }
				},
				[device = &_device, pipeline = _meshletCullWorkPipeline, base,
					useCapacity = streamingFeedback.useCapacity, requestCapacity = streamingFeedback.requestCapacity](
					const RenderGraphRegistry& registry, const JudgeData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ base };
					if (data.swTileMarks.IsValid()) { constants.swTileMarksUav = registry.GetUavIndex(data.swTileMarks); }
					if (data.useList.IsValid())
					{
						constants.useListUav = registry.GetUavIndex(data.useList);
						constants.requestListUav = registry.GetUavIndex(data.requestList);
						constants.useListCapacity = useCapacity;
						constants.requestListCapacity = requestCapacity;
					}
					if (data.audit.IsValid()) { constants.auditUavPlusOne = registry.GetUavIndex(data.audit) + 1u; }
					constants.workListSrv = registry.GetSrvIndex(data.work);
					constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
					constants.countersSrv = registry.GetSrvIndex(data.counters);
					constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
					constants.hwBitsUav = registry.GetUavIndex(data.hwBits);
					constants.swBitsUav = data.swBits.IsValid() ? registry.GetUavIndex(data.swBits) : 0xFFFFFFFFu;
					constants.survivorListUav = registry.GetUavIndex(data.survivors);
					constants.deferredEnabled = data.deferred.IsValid() ? 1u : 0u;
					constants.deferredListUav = data.deferred.IsValid() ? registry.GetUavIndex(data.deferred) : 0u;
					constants.hzbSrv = data.hzb.IsValid() ? registry.GetSrvIndex(data.hzb) : 0xFFFFFFFFu;
					if (data.cascadeFit.IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit); }
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
				});
		}
		else
		{
		struct MeshletCullPassData
		{
			RGBufferWriteAccess swTileMarks{};
			RGBufferReadAccess visibleInstances{};
			RGBufferReadAccess counters{};
			RGBufferReadAccess cullDispatchArgs{};
			RGBufferReadAccess slotInstance{}; // 順序なしだけ
			RGBufferWriteAccess visibleList{};
			RGBufferWriteAccess deferredList{};
			RGBufferWriteAccess slotClass{};
			RGBufferWriteAccess blockSums{};     // ブロックの生存数(詰めの計数を兼ねる。詰める経路だけ)
			RGBufferWriteAccess occludedFlags{};
			RGBufferWriteAccess occlusionProbe{};
			RGBufferWriteAccess occlusionClass{}; // 診断(OcclusionDebug 2)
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
				if (view.swTileMarks.IsValid()) { data.swTileMarks = builder.ReadWrite(view.swTileMarks, rhi::PipelineAccess::UavCompute); }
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
				// 予約スロットの全部へ必ず書く(落ちたら空きマーカー)= 最初の書き手。occlusionDebug はクリアの後に重ねて書く =
				// ReadWrite(Write 宣言だとクリアのパスが自動カリングされる)。
				if (occlusionDebug)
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
					data.blockSums = builder.Write(blockSums, rhi::PipelineAccess::UavCompute);
				}
				if (hybridClassify) { data.slotClass = builder.Write(sparseSlotClass, rhi::PipelineAccess::UavCompute); }
				if (occlusion) { data.hzb = builder.Read(graph.CreateSRV(view.hzb)); }
				if (occlusionDebug)
				{
					data.occludedFlags = builder.ReadWrite(outputs.occludedFlags, rhi::PipelineAccess::UavCompute);
					data.occlusionProbe = builder.ReadWrite(outputs.occlusionProbe, rhi::PipelineAccess::UavCompute);
					if (occlusionClassify) { data.occlusionClass = builder.ReadWrite(outputs.occlusionClass, rhi::PipelineAccess::UavCompute); }
				}
			},
			[device = &_device, pipeline = _meshletCullPipeline, base,
				useCapacity = streamingFeedback.useCapacity, requestCapacity = streamingFeedback.requestCapacity](
				const RenderGraphRegistry& registry, const MeshletCullPassData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				if (data.swTileMarks.IsValid()) { constants.swTileMarksUav = registry.GetUavIndex(data.swTileMarks); }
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
				if (data.occlusionClass.IsValid()) { constants.occlusionClassUav = registry.GetUavIndex(data.occlusionClass); }
				else { constants.occlusionClassify = 0u; }
				if (data.cascadeFit.IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit); }
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// **1 スレッド = 1 スロット**(グループ数 = ceil(合計スロット数/64)。scan が書く=GPU 決定)。
				// インスタンス毎のメッシュレット数格差によるワークバランス崩れを排除する。
				ctx.DispatchIndirect(registry.GetBuffer(data.cullDispatchArgs), 0);
			});
		}

		// ---- スロット詰め(compaction)2 パス: scan(ブロック生存数の排他プレフィックス + ラスタ args を生存数で上書き +
		// 密リストの起動端数を空きマーカーで埋める)→ scatter(密リストへ順序保存で詰め)。ブロックの生存数は判定パスが書いた。
		// 詰め後の相対順序は予約スロット順のまま = 深度タイの勝者が安定(決定的スロット設計を維持)。 ----
		if (compact && !hierarchy)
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
				RGBufferWriteAccess swTileArgs{};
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
					if (outputs.swTileArgs.IsValid()) { data.swTileArgs = builder.Write(outputs.swTileArgs, rhi::PipelineAccess::UavCompute); }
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
					constants.swTileArgsUav = data.swTileArgs.IsValid() ? registry.GetUavIndex(data.swTileArgs) : 0xFFFFFFFFu;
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
		if (hierarchy)
		{
			// ---- bit の詰め(§8.2): BitScan(語ごとの popcount のプレフィックス + 起動引数)→ BitScatter(生存 1 件 = 1 スレッド)。 ----
			BitCompactionIo io{};
			io.hierCounters = hierarchyIo.hierCounters;
			io.survivorList = hierarchyIo.survivorList;
			io.visibleInstances = outputs.visibleInstances;
			io.counters = outputs.counters;
			io.hwBits = hierarchyIo.hwBits;
			io.swBits = hierarchyIo.swBits;
			io.bitPrefix = hierarchyIo.bitPrefix;
			io.bitBlockSums = hierarchyIo.bitBlockSums;
			io.scatterArgs = hierarchyIo.scatterArgs;
			io.deferredArgs = hierarchyIo.deferredArgs;
			io.deferredNodeArgs = hierarchyIo.deferredNodeArgs;
			io.meshDispatchArgs = outputs.meshDispatchArgs;
			io.hwDispatchArgs = outputs.hwDispatchArgs;
			io.swDispatchArgs = outputs.swDispatchArgs;
			io.swTileArgs = outputs.swTileArgs;
			io.compactedList = compactedList;
			io.compactedClass = compactedClass;
			io.append = false;
			const Span<MeshletCullConstants> bitBases{ graph.AllocateFrameArray<MeshletCullConstants>(1) };
			bitBases[0] = base;
			bitBases[0].compactAppendMode = 0u;
			AddBitCompaction(_device, _bitBlockScanPipeline, _bitScanPipeline, _bitScatterPipeline, graph, Span<const MeshletCullConstants>{ bitBases.data(), 1 }, &io, 1, false);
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
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kMeshletCullPassUavSrv));
				anyUnordered = true;
			}
			else
			{
				anyOrdered = true;
			}
			outputs.capacity = capacity;
			outputs.counters = graph.CreateBuffer(u8"MeshletCountersMv",
				MeshletCullPassMakeRawBufferDesc(kCountersBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
			outputs.visibleInstances = graph.CreateBuffer(u8"MeshletVisibleInstancesMv",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(scene.InstanceCount()) * 16, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
			// 疎の候補リスト・ブロック生存数・疎の分類は従来の経路だけ(木の経路は仕事 / 生存の一覧と bitset)。
			if (!hierarchyView[v])
			{
				candidateList[v] = graph.CreateBuffer(u8"MeshletCandidateListMv",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				blockSums[v] = graph.CreateBuffer(u8"MeshletCompactBlockSumsMv",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kMeshletCullPassUavSrv));
			}
			outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsMv",
				MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
			cullDispatchArgs[v] = graph.CreateBuffer(u8"MeshletCullDispatchArgsMv",
				MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
			compactedList[v] = graph.CreateBuffer(u8"MeshletVisibleListMv",
				MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
			outputs.visibleList = compactedList[v]; // 密リスト(消費側は形式不変で透過)
			if (views[v].swPixelThreshold > 0.0f)
			{
				if (!hierarchyView[v])
				{
					sparseSlotClass[v] = graph.CreateBuffer(u8"MeshletSlotClassMv",
						MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kMeshletCullPassUavSrv));
				}
				compactedClass[v] = graph.CreateBuffer(u8"MeshletSlotClassCompactedMv",
					MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(capacity) * 4, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
				outputs.hwDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsHwMv",
					MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				outputs.swDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgsSwMv",
					MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				if (views[v].swTileMarks.IsValid())
				{
					outputs.swTileArgs = graph.CreateBuffer(u8"MeshletSwTileArgsMv",
						MeshletCullPassMakeRawBufferDesc(32, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect | rhi::BufferUsage::CopySrc));
				}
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
			base.maskedLodPixelThreshold = view.maskedLodPixelThreshold;
			base.excludeFlagsMask = view.excludeFlagsMask;
			base.layerSelect = view.layerBits.IsValid() ? view.layerSelect : 0u;
			base.layerBitsSrv = base.layerSelect != 0 ? view.layerBitsSrv : 0xFFFFFFFFu;
			base.minContributionPx = view.minContributionPx;
			base.swClustersPerGroup = view.swClustersPerGroup;
			base.unorderedSlots = view.unorderedSlots ? 1u : 0u;
			base.hierarchyMode = hierarchyView[v] ? 1u : 0u;
			base.hierarchyPrune = view.hierarchyCull == 1 ? 1u : 0u;
			base.hierarchyListCapacity = capacity + scene.InstanceCount();
			base.hierarchyPruneContribution = view.minContributionPx > 0.0f ? 1u : 0u; // 影の一括カリングは要求を出さない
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
			ApplySwTileConstants(base, view);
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
			RGBufferWriteAccess swTileMarks[kMaxMultiViews]{};
			RGBufferWriteAccess counters[kMaxMultiViews]{}; // 順序なしのビューだけ(アトミックで予約総数を足す)
			RGTextureSRV hzb[kMaxMultiViews]{};
			RGBufferReadAccess cascadeFit[kMaxMultiViews]{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み。async 時の upload→読み edge)
			RGBufferReadAccess sceneMeshes{};    // 同上(メッシュレコードの表)
			RGBufferReadAccess scenePrev{};
			RGBufferReadAccess layerBits{}; // 影のキャッシュの層ビット(全ビューで同じバッファ = 1 回だけ宣言)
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
					if (views[v].swTileMarks.IsValid()) { data.swTileMarks[v] = builder.Write(views[v].swTileMarks, rhi::PipelineAccess::UavCompute); }
					if (views[v].unorderedSlots)
					{
						data.counters[v] = builder.ReadWrite(outResults[v].counters, rhi::PipelineAccess::UavCompute);
					}
					if (bases[v].occlusionEnabled != 0) { data.hzb[v] = builder.Read(graph.CreateSRV(views[v].hzb)); }
					if (views[v].cascadeFit.IsValid())
					{
						data.cascadeFit[v] = builder.Read(views[v].cascadeFit, rhi::PipelineAccess::SrvCompute);
					}
					if (bases[v].layerSelect != 0 && !data.layerBits.IsValid())
					{
						data.layerBits = builder.Read(views[v].layerBits, rhi::PipelineAccess::SrvCompute);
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
					if (data.swTileMarks[v].IsValid()) { constants.swTileMarksUav = registry.GetUavIndex(data.swTileMarks[v]); }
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

		// ---- 階層カリング(木を使うビューだけ): 段ごとの走査(§8.1)。判定は下のステージ 3 が CsMeshletCullWork で行う。 ----
		HierarchyViewIo hierarchyIo[kMaxMultiViews]{};
		uint32_t hierarchyCount{ 0 };
		uint32_t hierarchyViewOf[kMaxMultiViews]{};
		{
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
				io.cascadeFit = views[v].cascadeFit;
				io.hybrid = outResults[v].hwDispatchArgs.IsValid();
				io.deferred = false; // マルチビューは二相なし(上の assert)
				hierarchyBases[hierarchyCount] = bases[v];
				// ノードでの受け手の判定(r.Shadow.Meshlet.HierarchyOcclusion。MeshletHierarchyCull.md §10): 今フレームの受光面の HZB でノードを判定し、
				// 隠れたノードはその場で捨てる(単相 = 退避しない。影は要求を出さないのでページ化メッシュも対象)。描く集合は判定しないときと同じ。
				const bool nodeOcclusion{ views[v].hierarchyNodeOcclusion != 0 && bases[v].occlusionEnabled != 0 && views[v].occlusionCurrentFrame };
				io.nodeOcclusion = nodeOcclusion;
				io.hzb = nodeOcclusion ? views[v].hzb : RGTextureHandle{};
				hierarchyBases[hierarchyCount].hierarchyNodeOcclusion = nodeOcclusion ? (kNodeOcclusionPhase2 | kNodeOcclusionPaged) : 0u;
				hierarchyViewOf[hierarchyCount] = v;
				++hierarchyCount;
			}
			if (hierarchyCount > 0)
			{
				AddHierarchyTraversal(_device, HierarchyPipelines{ _hierarchyClearPipeline, _hierarchySeedPipeline, _hierarchyLevelPipeline },
					graph, scene, Span<const MeshletCullConstants>{ hierarchyBases.data(), hierarchyCount }, packed, hierarchyCount, true,
					(std::max)(scene.MaxHierarchyDepth(), 1u) /* 葉は親の段で展開 = 段数は内部ノードの深さ */);
				for (uint32_t h{ 0 }; h < hierarchyCount; ++h)
				{
					hierarchyIo[hierarchyViewOf[h]] = packed[h];
					outResults[hierarchyViewOf[h]].hierarchyCounters = packed[h].hierCounters;
				}
			}
		}

		// ---- ステージ 3: MeshletCull ×N。従来のビュー = 1 スレッド = 1 スロット(予約スロットの全部へ必ず書き、ブロックの生存数も数える)。
		// 木のビュー = 仕事の一覧 1 件 = 1 スレッド(結果はスロットの bit と生存の一覧)。どちらも DispatchIndirect。 ----
		struct MultiMeshletCullData
		{
			RGBufferWriteAccess swTileMarks[kMaxMultiViews]{};
			RGBufferReadAccess visibleInstances[kMaxMultiViews]{};
			RGBufferReadAccess counters[kMaxMultiViews]{};
			RGBufferReadAccess dispatchArgs[kMaxMultiViews]{};   // 従来 = cullDispatchArgs / 木 = judgeArgs
			RGBufferReadAccess slotInstance[kMaxMultiViews]{};   // 順序なし(従来)のビューだけ
			RGBufferReadAccess workList[kMaxMultiViews]{};       // 木を使うビューだけ
			RGBufferWriteAccess hierCounters[kMaxMultiViews]{};
			RGBufferWriteAccess hwBits[kMaxMultiViews]{};
			RGBufferWriteAccess swBits[kMaxMultiViews]{};
			RGBufferWriteAccess survivors[kMaxMultiViews]{};
			RGBufferWriteAccess visibleList[kMaxMultiViews]{};   // 従来のビューだけ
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
					if (views[v].swTileMarks.IsValid()) { data.swTileMarks[v] = builder.ReadWrite(views[v].swTileMarks, rhi::PipelineAccess::UavCompute); }
					data.counters[v] = builder.Read(outResults[v].counters, rhi::PipelineAccess::SrvCompute);
					if (hierarchyView[v])
					{
						data.dispatchArgs[v] = builder.Read(hierarchyIo[v].judgeArgs, rhi::PipelineAccess::IndirectArgs);
						data.workList[v] = builder.Read(hierarchyIo[v].workList, rhi::PipelineAccess::SrvCompute);
						data.hierCounters[v] = builder.ReadWrite(hierarchyIo[v].hierCounters, rhi::PipelineAccess::UavCompute);
						data.hwBits[v] = builder.ReadWrite(hierarchyIo[v].hwBits, rhi::PipelineAccess::UavCompute);
						if (hierarchyIo[v].swBits.IsValid())
						{
							data.swBits[v] = builder.ReadWrite(hierarchyIo[v].swBits, rhi::PipelineAccess::UavCompute);
						}
						data.survivors[v] = builder.Write(hierarchyIo[v].survivorList, rhi::PipelineAccess::UavCompute);
					}
					else
					{
						data.dispatchArgs[v] = builder.Read(cullDispatchArgs[v], rhi::PipelineAccess::IndirectArgs);
						if (slotInstance[v].IsValid())
						{
							data.slotInstance[v] = builder.Read(slotInstance[v], rhi::PipelineAccess::SrvCompute);
						}
						data.visibleList[v] = builder.Write(candidateList[v], rhi::PipelineAccess::UavCompute);
						data.blockSums[v] = builder.Write(blockSums[v], rhi::PipelineAccess::UavCompute);
						if (sparseSlotClass[v].IsValid())
						{
							data.slotClass[v] = builder.Write(sparseSlotClass[v], rhi::PipelineAccess::UavCompute);
						}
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
					const bool tree{ data.workList[v].IsValid() };
					if (data.swTileMarks[v].IsValid()) { constants.swTileMarksUav = registry.GetUavIndex(data.swTileMarks[v]); }
					ctx.SetPipeline(tree ? workPipeline : pipeline);
					constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances[v]);
					constants.countersSrv = registry.GetSrvIndex(data.counters[v]);
					if (tree)
					{
						constants.workListSrv = registry.GetSrvIndex(data.workList[v]);
						constants.hierCountersUav = registry.GetUavIndex(data.hierCounters[v]);
						constants.hwBitsUav = registry.GetUavIndex(data.hwBits[v]);
						constants.swBitsUav = data.swBits[v].IsValid() ? registry.GetUavIndex(data.swBits[v]) : 0xFFFFFFFFu;
						constants.survivorListUav = registry.GetUavIndex(data.survivors[v]);
					}
					else
					{
						if (data.slotInstance[v].IsValid()) { constants.slotInstanceSrv = registry.GetSrvIndex(data.slotInstance[v]); }
						constants.visibleListUav = registry.GetUavIndex(data.visibleList[v]);
						constants.countLiveInCull = 1u;
						constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
						constants.slotClassUav = data.slotClass[v].IsValid() ? registry.GetUavIndex(data.slotClass[v]) : 0u;
						constants.swPixelThreshold = data.slotClass[v].IsValid() ? baseSpan[v].swPixelThreshold : 0.0f;
					}
					constants.hzbSrv = data.hzb[v].IsValid() ? registry.GetSrvIndex(data.hzb[v]) : 0xFFFFFFFFu;
					if (data.cascadeFit[v].IsValid()) { constants.cascadeFitSrv = registry.GetSrvIndex(data.cascadeFit[v]); }
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.dispatchArgs[v]), 0);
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
			RGBufferWriteAccess swTileArgs[kMaxMultiViews]{};
		};
		bool anyFlat{ false };
		for (uint32_t v{ 0 }; v < viewCount; ++v)
		{
			anyFlat = anyFlat || !hierarchyView[v];
		}
		if (anyFlat)
		{
		graph.AddComputePass<MultiCompactScanData>(u8"MeshletCompactScanMulti",
			[&](ComputePassBuilder& builder, MultiCompactScanData& data)
			{
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					if (hierarchyView[v])
					{
						continue; // 木の経路は bit の詰め(下)
					}
					data.blockSums[v] = builder.ReadWrite(blockSums[v], rhi::PipelineAccess::UavCompute);
					data.meshDispatchArgs[v] = builder.ReadWrite(outResults[v].meshDispatchArgs, rhi::PipelineAccess::UavCompute);
					data.counters[v] = builder.ReadWrite(outResults[v].counters, rhi::PipelineAccess::UavCompute);
					data.compacted[v] = builder.Write(compactedList[v], rhi::PipelineAccess::UavCompute);
					if (outResults[v].hwDispatchArgs.IsValid())
					{
						data.hwDispatchArgs[v] = builder.Write(outResults[v].hwDispatchArgs, rhi::PipelineAccess::UavCompute);
						data.swDispatchArgs[v] = builder.Write(outResults[v].swDispatchArgs, rhi::PipelineAccess::UavCompute);
					}
					if (outResults[v].swTileArgs.IsValid()) { data.swTileArgs[v] = builder.Write(outResults[v].swTileArgs, rhi::PipelineAccess::UavCompute); }
				}
			},
			[device = &_device, pipeline = _compactScanPipeline, baseSpan, viewCount](
				const RenderGraphRegistry& registry, const MultiCompactScanData& data, rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pipeline);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					if (!data.blockSums[v].IsValid())
					{
						continue;
					}
					MeshletCullConstants constants{ baseSpan[v] };
					constants.blockSumsUav = registry.GetUavIndex(data.blockSums[v]);
					constants.meshDispatchArgsUav = registry.GetUavIndex(data.meshDispatchArgs[v]);
					constants.countersUav = registry.GetUavIndex(data.counters[v]);
					constants.compactedListUav = registry.GetUavIndex(data.compacted[v]);
					constants.hwDispatchArgsUav = data.hwDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.hwDispatchArgs[v]) : 0u;
					constants.swDispatchArgsUav = data.swDispatchArgs[v].IsValid() ? registry.GetUavIndex(data.swDispatchArgs[v]) : 0u;
					constants.swTileArgsUav = data.swTileArgs[v].IsValid() ? registry.GetUavIndex(data.swTileArgs[v]) : 0xFFFFFFFFu;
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
					if (hierarchyView[v])
					{
						continue;
					}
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
					if (!data.candidates[v].IsValid())
					{
						continue;
					}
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

		// ---- bit の詰め(木を使うビュー): BitScan → BitScatter ×N(§8.2)。 ----
		if (hierarchyCount > 0)
		{
			BitCompactionIo bitIo[kMaxMultiViews]{};
			const Span<MeshletCullConstants> bitBases{ graph.AllocateFrameArray<MeshletCullConstants>(hierarchyCount) };
			for (uint32_t h{ 0 }; h < hierarchyCount; ++h)
			{
				const uint32_t v{ hierarchyViewOf[h] };
				BitCompactionIo& io{ bitIo[h] };
				io.hierCounters = hierarchyIo[v].hierCounters;
				io.survivorList = hierarchyIo[v].survivorList;
				io.visibleInstances = outResults[v].visibleInstances;
				io.counters = outResults[v].counters;
				io.hwBits = hierarchyIo[v].hwBits;
				io.swBits = hierarchyIo[v].swBits;
				io.bitPrefix = hierarchyIo[v].bitPrefix;
				io.bitBlockSums = hierarchyIo[v].bitBlockSums;
				io.scatterArgs = hierarchyIo[v].scatterArgs;
				io.meshDispatchArgs = outResults[v].meshDispatchArgs;
				io.hwDispatchArgs = outResults[v].hwDispatchArgs;
				io.swDispatchArgs = outResults[v].swDispatchArgs;
				io.swTileArgs = outResults[v].swTileArgs;
				io.compactedList = compactedList[v];
				io.compactedClass = compactedClass[v];
				io.append = false;
				bitBases[h] = bases[v];
				bitBases[h].compactAppendMode = 0u;
			}
			AddBitCompaction(_device, _bitBlockScanPipeline, _bitScanPipeline, _bitScatterPipeline, graph,
				Span<const MeshletCullConstants>{ bitBases.data(), hierarchyCount }, bitIo, hierarchyCount, true);
		}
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
		if (phase1.deferredListIsCompact)
		{
			return AddDeferredCullListPasses(graph, scene, phase1, hzb1View);
		}
		outputs.revivedList = graph.CreateBuffer(u8"MeshletVisibleList2",
			MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(phase1.capacity) * 8, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc));
		outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgs2",
			MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
		const uint32_t numBlocks{ (phase1.capacity + 63) / 64 };
		const RGBufferHandle blockSums{ graph.CreateBuffer(u8"MeshletCompactBlockSums2",
			MeshletCullPassMakeRawBufferDesc(static_cast<uint64_t>(numBlocks) * kBlockSumsStride, kMeshletCullPassUavSrv)) };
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
		base.occlusionVertexRefine = hzb1View.occlusionVertexRefine ? 1u : 0u; // 相1 と同じ判定の段(透視の主ビューだけ効く)
		base.occlusionClusterBox = hzb1View.occlusionClusterBox ? 1u : 0u; // 相1 と同じ判定の段(クラスタの箱)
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
			RGBufferWriteAccess compactedClass{}; // hybrid の二相だけ: 追記範囲の密な slotClass へ 0(HW)
		};
		// hybrid の二相(RenderPipeline.md §2-1-l): 復活は全部 HW 担当。密な slotClass の追記範囲へ 0 を書く([0, n1 + n2) で有効に揃える)。
		const bool hybridAppend{ phase1.hwDispatchArgs.IsValid() && phase1.slotClass.IsValid() };
		graph.AddComputePass<AppendScatterData>(u8"MeshletCompactScatter2",
			[&](ComputePassBuilder& builder, AppendScatterData& data)
			{
				data.revived = builder.ReadWrite(visibleList2, rhi::PipelineAccess::UavCompute);
				data.blockSums = builder.ReadWrite(blockSums, rhi::PipelineAccess::UavCompute);
				// 相1の密リスト([0,n1) 書き込み済み)の末尾への部分書き込み = ReadWrite。
				data.compactedList = builder.ReadWrite(phase1.visibleList, rhi::PipelineAccess::UavCompute);
				data.counters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
				if (hybridAppend)
				{
					data.compactedClass = builder.ReadWrite(phase1.slotClass, rhi::PipelineAccess::UavCompute); // 相1 の [0, n1) を残す
				}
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
				constants.compactedClassUav = data.compactedClass.IsValid() ? registry.GetUavIndex(data.compactedClass) : 0u;
				constants.swPixelThreshold = data.compactedClass.IsValid() ? 1.0f : 0.0f; // 分類を書く印(値は使わない)
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, numBlocks);
			});

		return outputs;
	}
}

namespace zen
{
	void MeshletCullPass::AddNodeRetestPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1,
		const MeshletCullViewParams& hzb1View, const RGBufferHandle hwBits2, const RGBufferHandle survivors2)
	{
		// 相 1 の定数(LOD・視錐台・寄与・ストリーミングの参照)をそのまま使い、遮蔽だけ今フレーム(hzb1 + 今の行列 + 今の球)にする。
		// 判定の結果は相 2 の bitset(全部 HW 担当)と復活の一覧(compactAppendMode = kHierCounterRevived)へ = 相 2 の詰めがそのまま読む。
		// 要求は出さない(相 1 と同じ: 相 1 の木の経路で退避したノードの下はページ化メッシュでない = 要求の契約の外。kNodeOcclusionPaged は計測用)。
		MeshletCullConstants nodeBase{ *static_cast<const MeshletCullConstants*>(phase1.hierarchyPhase1Constants) };
		std::memcpy(&nodeBase.prevViewProj, &hzb1View.prevViewProj, sizeof(nodeBase.prevViewProj));
		nodeBase.hzbWidth = hzb1View.hzbWidth;
		nodeBase.hzbHeight = hzb1View.hzbHeight;
		nodeBase.hzbMipCount = hzb1View.hzbMipCount;
		nodeBase.occlusionMinHzbTexels = hzb1View.occlusionMinHzbTexels;
		nodeBase.occlusionEnabled = 1u;
		nodeBase.occlusionCurrentFrame = 1u;
		nodeBase.occlusionDebug = 0u;
		nodeBase.deferredEnabled = 0u;
		nodeBase.hierarchyNodeOcclusion = kNodeOcclusionPhase2 | (nodeBase.hierarchyNodeOcclusion & kNodeOcclusionPaged);
		nodeBase.compactAppendMode = 1u;
		nodeBase.partitionByRasterClass = 0u;
		nodeBase.swTileMarksUav = 0xFFFFFFFFu;
		nodeBase.swTileArgsUav = 0xFFFFFFFFu;
		nodeBase.useListCapacity = 0u;
		nodeBase.requestListCapacity = 0u;
		// 印(MeshletHierarchyCull.md §9.4): 相 2 の判定(相 1 で判定しなかったクラスタ)と、隠れたままのページ化ノードの印だけの走査が、
		// 相 1 と同じ使用 / 要求のリストへ書く。相 1 と同じフレームの値 = 1 ページ 1 フレーム 1 件の規則はそのまま。
		const MeshStreamingFeedback feedback{ phase1.hierarchyStreamingFeedback };
		MeshStreamer* const streamer{ scene.Streamer() };
		const bool stamps{ feedback.IsValid() && streamer != nullptr && streamer->IsAvailable() };
		nodeBase.deferredArgsUav = 0xFFFFFFFFu;
		nodeBase.deferredNodeArgsUav = 0xFFFFFFFFu;
		nodeBase.deferredNodeListUav = 0xFFFFFFFFu;
		const uint32_t levelCount{ phase1.hierarchyLevelCount };
		const uint64_t listBytes{ (std::max)(uint64_t{ nodeBase.hierarchyListCapacity }, uint64_t{ 1 }) * 8 };
		const RGBufferHandle nodes[2]{ graph.CreateBuffer(u8"MeshletHierarchyNodes2A", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv)),
			graph.CreateBuffer(u8"MeshletHierarchyNodes2B", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv)) };
		const RGBufferHandle work{ graph.CreateBuffer(u8"MeshletHierarchyWork2", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv)) };
		const RGBufferHandle judgeArgs{ graph.CreateBuffer(u8"MeshletHierarchyJudgeArgs2", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect)) };
		RGBufferHandle levelArgs[kHierarchyMaxLevels]{};
		for (uint32_t level{ 1 }; level <= levelCount; ++level)
		{
			levelArgs[level] = graph.CreateBuffer(u8"MeshletHierarchyLevelArgs2", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));
		}

		// ---- 入口: 退避したノード 1 件 = 1 スレッド(起動引数は相 1 の BitScan が書いた)。見えるものを段 0 の一覧 / 仕事の一覧へ。 ----
		struct RetestData
		{
			RGBufferReadAccess args{};
			RGBufferReadAccess deferredNodes{};
			RGBufferWriteAccess hierCounters{};
			RGBufferWriteAccess nodesOut{};
			RGBufferWriteAccess work{};
			RGBufferWriteAccess nextArgs{};
			RGBufferWriteAccess judgeArgs{};
			RGTextureSRV hzb{};
			RGBufferReadAccess sceneInstances{};
			RGBufferReadAccess sceneMeshes{};
			StreamingReads streaming{};
			RGBufferWriteAccess stamps{};
			RGBufferWriteAccess useList{};
			RGBufferWriteAccess requestList{};
		};
		graph.AddComputePass<RetestData>(u8"MeshletHierarchyRetestNodes",
			[&](ComputePassBuilder& builder, RetestData& data)
			{
				data.args = builder.Read(phase1.hierarchyDeferredNodeArgs, rhi::PipelineAccess::IndirectArgs);
				data.deferredNodes = builder.Read(phase1.hierarchyDeferredNodes, rhi::PipelineAccess::SrvCompute);
				data.hierCounters = builder.ReadWrite(phase1.hierarchyCounters, rhi::PipelineAccess::UavCompute);
				data.nodesOut = builder.Write(nodes[0], rhi::PipelineAccess::UavCompute);
				data.work = builder.Write(work, rhi::PipelineAccess::UavCompute);
				data.nextArgs = builder.Write(levelArgs[1], rhi::PipelineAccess::UavCompute);
				data.judgeArgs = builder.Write(judgeArgs, rhi::PipelineAccess::UavCompute);
				data.hzb = builder.Read(graph.CreateSRV(hzb1View.hzb));
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				if (stamps)
				{
					data.stamps = builder.ReadWrite(streamer->StampHandle(graph), rhi::PipelineAccess::UavCompute);
					data.useList = builder.ReadWrite(feedback.useList, rhi::PipelineAccess::UavCompute);
					data.requestList = builder.ReadWrite(feedback.requestList, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _hierarchyRetestPipeline, nodeBase, feedback](
				const RenderGraphRegistry& registry, const RetestData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ nodeBase };
				ApplyFeedbackBindings(constants, registry, data.useList, data.requestList, feedback);
				constants.hierarchyLevel = 0u;
				constants.deferredNodeListSrv = registry.GetSrvIndex(data.deferredNodes);
				constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
				constants.nodeListOutUav = registry.GetUavIndex(data.nodesOut);
				constants.workListUav = registry.GetUavIndex(data.work);
				constants.nextLevelArgsUav = registry.GetUavIndex(data.nextArgs);
				constants.judgeArgsUav = registry.GetUavIndex(data.judgeArgs);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
			});

		// ---- 段 1..levelCount(相 1 と同じカーネル。遮蔽は今フレームで、隠れたノードは捨てる)。 ----
		struct LevelData
		{
			RGBufferReadAccess args{};
			RGBufferReadAccess nodesIn{};
			RGBufferReadAccess visibleInstances{};
			RGBufferReadAccess cullCounters{};
			RGBufferWriteAccess hierCounters{};
			RGBufferWriteAccess nodesOut{};
			RGBufferWriteAccess work{};
			RGBufferWriteAccess nextArgs{};
			RGBufferWriteAccess judgeArgs{};
			RGTextureSRV hzb{};
			RGBufferReadAccess sceneInstances{};
			RGBufferReadAccess sceneMeshes{};
			StreamingReads streaming{};
			RGBufferWriteAccess stamps{};
			RGBufferWriteAccess useList{};
			RGBufferWriteAccess requestList{};
			uint32_t level{ 0 };
		};
		for (uint32_t level{ 1 }; level <= levelCount; ++level)
		{
			graph.AddComputePass<LevelData>(u8"MeshletHierarchyLevel2",
				[&, level](ComputePassBuilder& builder, LevelData& data)
				{
					data.level = level;
					data.args = builder.Read(levelArgs[level], rhi::PipelineAccess::IndirectArgs);
					data.nodesIn = builder.Read(nodes[(level - 1) & 1], rhi::PipelineAccess::SrvCompute);
					data.visibleInstances = builder.Read(phase1.visibleInstances, rhi::PipelineAccess::SrvCompute);
					data.cullCounters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
					data.hierCounters = builder.ReadWrite(phase1.hierarchyCounters, rhi::PipelineAccess::UavCompute);
					data.nodesOut = builder.ReadWrite(nodes[level & 1], rhi::PipelineAccess::UavCompute);
					data.work = builder.ReadWrite(work, rhi::PipelineAccess::UavCompute);
					if (level < levelCount)
					{
						data.nextArgs = builder.Write(levelArgs[level + 1], rhi::PipelineAccess::UavCompute);
					}
					data.judgeArgs = builder.ReadWrite(judgeArgs, rhi::PipelineAccess::UavCompute);
					data.hzb = builder.Read(graph.CreateSRV(hzb1View.hzb));
					data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
					data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
					DeclareStreamingReads(builder, graph, scene, data.streaming);
					if (stamps)
					{
						data.stamps = builder.ReadWrite(streamer->StampHandle(graph), rhi::PipelineAccess::UavCompute);
						data.useList = builder.ReadWrite(feedback.useList, rhi::PipelineAccess::UavCompute);
						data.requestList = builder.ReadWrite(feedback.requestList, rhi::PipelineAccess::UavCompute);
					}
				},
				[device = &_device, pipeline = _hierarchyLevelPipeline, nodeBase, feedback](
					const RenderGraphRegistry& registry, const LevelData& data, rhi::CommandContext& ctx)
				{
					MeshletCullConstants constants{ nodeBase };
					ApplyFeedbackBindings(constants, registry, data.useList, data.requestList, feedback);
					constants.hierarchyLevel = data.level;
					constants.nodeListInSrv = registry.GetSrvIndex(data.nodesIn);
					constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
					constants.countersSrv = registry.GetSrvIndex(data.cullCounters);
					constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
					constants.nodeListOutUav = registry.GetUavIndex(data.nodesOut);
					constants.workListUav = registry.GetUavIndex(data.work);
					constants.nextLevelArgsUav = data.nextArgs.IsValid() ? registry.GetUavIndex(data.nextArgs) : 0xFFFFFFFFu;
					constants.judgeArgsUav = registry.GetUavIndex(data.judgeArgs);
					constants.hzbSrv = registry.GetSrvIndex(data.hzb);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
				});
		}

		// ---- 判定(相 1 と同じカーネル): 退避したノードの下のクラスタを今フレームの Hi-Z で。結果は相 2 の bitset と復活の一覧へ。 ----
		struct JudgeData
		{
			RGBufferReadAccess args{};
			RGBufferReadAccess work{};
			RGBufferReadAccess visibleInstances{};
			RGBufferReadAccess counters{};
			RGBufferWriteAccess hierCounters{};
			RGBufferWriteAccess hwBits{};
			RGBufferWriteAccess survivors{};
			RGTextureSRV hzb{};
			RGBufferReadAccess sceneInstances{};
			RGBufferReadAccess sceneMeshes{};
			RGBufferReadAccess scenePrev{};
			RGBufferReadAccess sceneSlots{};
			StreamingReads streaming{};
			RGBufferWriteAccess stamps{};
			RGBufferWriteAccess useList{};
			RGBufferWriteAccess requestList{};
		};
		graph.AddComputePass<JudgeData>(u8"MeshletCullWork2",
			[&](ComputePassBuilder& builder, JudgeData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.args = builder.Read(judgeArgs, rhi::PipelineAccess::IndirectArgs);
				data.work = builder.Read(work, rhi::PipelineAccess::SrvCompute);
				data.visibleInstances = builder.Read(phase1.visibleInstances, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
				data.hierCounters = builder.ReadWrite(phase1.hierarchyCounters, rhi::PipelineAccess::UavCompute);
				data.hwBits = builder.ReadWrite(hwBits2, rhi::PipelineAccess::UavCompute);
				data.survivors = builder.ReadWrite(survivors2, rhi::PipelineAccess::UavCompute); // 退避の一覧の再判定の後へ追記
				data.hzb = builder.Read(graph.CreateSRV(hzb1View.hzb));
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.scenePrev = builder.Read(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneSlots = builder.Read(scene.SlotsHandle(graph), rhi::PipelineAccess::SrvCompute);
				if (stamps)
				{
					data.stamps = builder.ReadWrite(streamer->StampHandle(graph), rhi::PipelineAccess::UavCompute);
					data.useList = builder.ReadWrite(feedback.useList, rhi::PipelineAccess::UavCompute);
					data.requestList = builder.ReadWrite(feedback.requestList, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _meshletCullWorkPipeline, nodeBase, feedback](
				const RenderGraphRegistry& registry, const JudgeData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ nodeBase };
				ApplyFeedbackBindings(constants, registry, data.useList, data.requestList, feedback);
				constants.workListSrv = registry.GetSrvIndex(data.work);
				constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
				constants.hwBitsUav = registry.GetUavIndex(data.hwBits);
				constants.swBitsUav = 0xFFFFFFFFu;
				constants.survivorListUav = registry.GetUavIndex(data.survivors);
				constants.deferredEnabled = 0u;
				constants.deferredListUav = 0u;
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
			});
	}

	MeshletDeferredCullOutputs MeshletCullPass::AddDeferredCullListPasses(
		RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& phase1,
		const MeshletCullViewParams& hzb1View)
	{
		// 相 1 が木の経路(§8): 退避の一覧 1 件 = 1 スレッドで再判定し、復活は相 2 の bitset(全部 HW)と生存の一覧 2 へ。
		// 詰めは bit の詰めの追記(counters[8] / [16] は保持・[12] = 復活数。密リストの末尾 [n1, n1+n2) にスロット順)。
		MeshletDeferredCullOutputs outputs{};
		ZEN_ASSERT(phase1.hierarchyCounters.IsValid() && phase1.hierarchyDeferredArgs.IsValid());
		const uint64_t listBytes{ (std::max)(uint64_t{ phase1.capacity } + scene.InstanceCount(), uint64_t{ 1 }) * 8 };
		const uint64_t words{ (std::max)(HierarchyBitWords(phase1.capacity), uint64_t{ 1 }) };
		const RGBufferHandle survivors2{ graph.CreateBuffer(u8"MeshletHierarchySurvivors2", MeshletCullPassMakeRawBufferDesc(listBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::CopySrc)) };
		const RGBufferHandle hwBits2{ graph.CreateBuffer(u8"MeshletHierarchyHwBits2", MeshletCullPassMakeRawBufferDesc(words * 4, kMeshletCullPassUavSrv)) };
		const RGBufferHandle bitPrefix2{ graph.CreateBuffer(u8"MeshletHierarchyBitPrefix2", MeshletCullPassMakeRawBufferDesc(words * 8, kMeshletCullPassUavSrv)) };
		const RGBufferHandle scatterArgs2{ graph.CreateBuffer(u8"MeshletHierarchyScatterArgs2", MeshletCullPassMakeRawBufferDesc(kHierarchyArgsBytes, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect)) };
		outputs.revivedList = survivors2;
		outputs.meshDispatchArgs = graph.CreateBuffer(u8"MeshletDispatchArgs2",
			MeshletCullPassMakeRawBufferDesc(16, kMeshletCullPassUavSrv | rhi::BufferUsage::Indirect));

		// 定数: hzb1(= 相1 深度から作った今フレーム Hi-Z)+ 現フレーム unjittered 行列で IsOccludedByHzb を回す。
		MeshletCullConstants base{};
		base.cameraPos = hzb1View.cameraPos;
		base.instanceCount = scene.InstanceCount();
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.visibleMeshletCapacity = phase1.capacity;
		base.hierarchyMode = 1u;
		base.hierarchyListCapacity = phase1.capacity + scene.InstanceCount();
		std::memcpy(&base.prevViewProj, &hzb1View.prevViewProj, sizeof(base.prevViewProj));
		base.hzbWidth = hzb1View.hzbWidth;
		base.hzbHeight = hzb1View.hzbHeight;
		base.hzbMipCount = hzb1View.hzbMipCount;
		base.occlusionMinHzbTexels = hzb1View.occlusionMinHzbTexels;
		base.occlusionEnabled = 1u;
		base.occlusionVertexRefine = hzb1View.occlusionVertexRefine ? 1u : 0u; // 相1 と同じ判定の段(透視の主ビューだけ効く)
		base.occlusionClusterBox = hzb1View.occlusionClusterBox ? 1u : 0u; // 相1 と同じ判定の段(クラスタの箱)
		base.occlusionOrtho = hzb1View.occlusionOrtho ? 1u : 0u;
		base.orthoLod = hzb1View.orthoLod ? 1u : 0u;
		base.cascadeFitSrv = 0xFFFFFFFFu;
		ApplyStreamingConstants(base, scene); // 相2 は要求を出さない(相1 が遮蔽の前に出している)
		// ノードの遮蔽(§9): 相 1 が退避したノードを、相 2 で今フレームの Hi-Z で判定し直して走査を続ける。
		const bool nodeRetest{ phase1.hierarchyDeferredNodes.IsValid() && phase1.hierarchyDeferredNodeArgs.IsValid()
			&& phase1.hierarchyPhase1Constants != nullptr && phase1.hierarchyLevelCount > 0 };

		// ---- 相 2 の bitset を 0 に(カウンタは相 1 のまま = hierarchyLevel 1。ノードの遮蔽では仕事と段の件数・完了数も 0 に)。 ----
		struct ClearData
		{
			RGBufferWriteAccess hwBits{};
			RGBufferWriteAccess hierCounters{}; // 読み書きしない(クリアはしない)が、同じカーネルの束縛のため UAV bind
			RGBufferReadAccess cullCounters{};  // 予約した枠の数(bitset は範囲の中だけ消す)
		};
		graph.AddComputePass<ClearData>(u8"MeshletHierarchyClear2",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.hwBits = builder.Write(hwBits2, rhi::PipelineAccess::UavCompute);
				data.hierCounters = builder.ReadWrite(phase1.hierarchyCounters, rhi::PipelineAccess::UavCompute);
				data.cullCounters = builder.Read(phase1.counters, rhi::PipelineAccess::SrvCompute);
			},
			[device = &_device, pipeline = _hierarchyClearPipeline, base, nodeRetest](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.hierarchyLevel = 1u; // カウンタは消さない
				constants.hierarchyNodeOcclusion = nodeRetest ? kNodeOcclusionPhase2 : 0u;
				constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
				constants.countersSrv = registry.GetSrvIndex(data.cullCounters);
				constants.hwBitsUav = registry.GetUavIndex(data.hwBits);
				constants.swBitsUav = 0xFFFFFFFFu;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				const uint64_t words{ (std::max)(HierarchyBitWords(constants.visibleMeshletCapacity), uint64_t{ 64 }) };
				DispatchTiled2D(ctx, static_cast<uint32_t>((words + 63) / 64));
			});

		// ---- 再判定: 退避の一覧 1 件 = 1 スレッド(DispatchIndirect。引数は相 1 の BitScan が書いた)。 ----
		struct RecheckData
		{
			RGBufferReadAccess args{};
			RGBufferReadAccess deferred{};
			RGBufferReadAccess visibleInstances{};
			RGBufferWriteAccess hierCounters{};
			RGBufferWriteAccess hwBits{};
			RGBufferWriteAccess survivors{};
			RGTextureSRV hzb{};
			RGBufferReadAccess sceneInstances{}; // 順序フック(bindless 直読み)
			RGBufferReadAccess sceneMeshes{};
			StreamingReads streaming{};
		};
		graph.AddComputePass<RecheckData>(u8"MeshletDeferredCullList",
			[&](ComputePassBuilder& builder, RecheckData& data)
			{
				DeclareStreamingReads(builder, graph, scene, data.streaming);
				data.sceneInstances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.sceneMeshes = builder.Read(scene.MeshesHandle(graph), rhi::PipelineAccess::SrvCompute);
				data.args = builder.Read(phase1.hierarchyDeferredArgs, rhi::PipelineAccess::IndirectArgs);
				data.deferred = builder.Read(phase1.deferredList, rhi::PipelineAccess::SrvCompute);
				data.visibleInstances = builder.Read(phase1.visibleInstances, rhi::PipelineAccess::SrvCompute);
				data.hierCounters = builder.ReadWrite(phase1.hierarchyCounters, rhi::PipelineAccess::UavCompute);
				data.hwBits = builder.ReadWrite(hwBits2, rhi::PipelineAccess::UavCompute);
				data.survivors = builder.Write(survivors2, rhi::PipelineAccess::UavCompute);
				data.hzb = builder.Read(graph.CreateSRV(hzb1View.hzb));
			},
			[device = &_device, pipeline = _deferredCullListPipeline, base](
				const RenderGraphRegistry& registry, const RecheckData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.deferredListSrv = registry.GetSrvIndex(data.deferred);
				constants.visibleInstancesSrv = registry.GetSrvIndex(data.visibleInstances);
				constants.hierCountersUav = registry.GetUavIndex(data.hierCounters);
				constants.hwBitsUav = registry.GetUavIndex(data.hwBits);
				constants.survivorListUav = registry.GetUavIndex(data.survivors);
				constants.hzbSrv = registry.GetSrvIndex(data.hzb);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.DispatchIndirect(registry.GetBuffer(data.args), 0);
			});

		if (nodeRetest)
		{
			AddNodeRetestPasses(graph, scene, phase1, hzb1View, hwBits2, survivors2);
		}

		// ---- bit の詰め(追記): 復活分を相 1 の密リストの末尾へ。 ----
		BitCompactionIo io{};
		io.hierCounters = phase1.hierarchyCounters;
		io.survivorList = survivors2;
		io.visibleInstances = phase1.visibleInstances;
		io.counters = phase1.counters;
		io.hwBits = hwBits2;
		io.bitPrefix = bitPrefix2;
		io.bitBlockSums = graph.CreateBuffer(u8"MeshletHierarchyBitBlockSums2",
			MeshletCullPassMakeRawBufferDesc((std::max)(HierarchyBitBlocks(phase1.capacity), uint64_t{ 1 }) * 8, kMeshletCullPassUavSrv));
		io.scatterArgs = scatterArgs2;
		io.meshDispatchArgs = outputs.meshDispatchArgs;
		io.compactedList = phase1.visibleList;
		io.append = true;
		// hybrid の二相(RenderPipeline.md §2-1-l): 復活は全部 HW 担当(生存の一覧に SW の印が無い)。密な slotClass の追記範囲 [n1, n1 + n2) へ
		// 0 を書き、「密な slotClass は [0, n1 + n2) で有効」に揃える(散布は swPixelThreshold > 0 のときだけ分類を書く = 値は印にだけ使う)。
		const bool hybridAppend{ phase1.hwDispatchArgs.IsValid() && phase1.slotClass.IsValid() };
		if (hybridAppend)
		{
			io.compactedClass = phase1.slotClass;
		}
		const Span<MeshletCullConstants> bitBases{ graph.AllocateFrameArray<MeshletCullConstants>(1) };
		bitBases[0] = base;
		bitBases[0].compactAppendMode = 1u;
		bitBases[0].swPixelThreshold = hybridAppend ? 1.0f : 0.0f;
		AddBitCompaction(_device, _bitBlockScanPipeline, _bitScanPipeline, _bitScatterPipeline, graph, Span<const MeshletCullConstants>{ bitBases.data(), 1 }, &io, 1, false);
		return outputs;
	}
	void MeshletCullPass::AddOcclusionClassifyPasses(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		RGTextureHandle visBuffer, uint32_t width, uint32_t height)
	{
		if (!cull.occlusionClass.IsValid() || !cull.occlusionInstanceFlags.IsValid() || !cull.occlusionProbe.IsValid()
			|| !visBuffer.IsValid() || cull.capacity == 0)
		{
			return;
		}
		MeshletCullConstants base{};
		base.instanceCount = scene.InstanceCount();
		base.visibleMeshletCapacity = cull.capacity;
		base.visBufferWidth = width;
		base.visBufferHeight = height;
		base.occlusionClassify = 1u;

		// 1/3: 画素を持つスロットに印(1 スレッド = 1 画素)。
		struct MarkData
		{
			RGTextureSRV visBuffer{};
			RGBufferWriteAccess occlusionClass{};
		};
		graph.AddComputePass<MarkData>(u8"OcclusionClassifyMark",
			[&](ComputePassBuilder& builder, MarkData& data)
			{
				data.visBuffer = builder.Read(graph.CreateSRV(visBuffer));
				data.occlusionClass = builder.ReadWrite(cull.occlusionClass, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _classifyMarkPipeline, base](
				const RenderGraphRegistry& registry, const MarkData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.visBufferSrv = registry.GetSrvIndex(data.visBuffer);
				constants.occlusionClassUav = registry.GetUavIndex(data.occlusionClass);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch((base.visBufferWidth + 7) / 8, (base.visBufferHeight + 7) / 8, 1);
			});

		// 2/3: スロットの度数とインスタンスの OR(1 スレッド = 1 スロット)。3/3: インスタンスの度数(1 スレッド = 1 インスタンス)。
		struct HistoData
		{
			RGBufferWriteAccess occlusionClass{};
			RGBufferWriteAccess occlusionInstanceFlags{};
			RGBufferWriteAccess occlusionProbe{};
		};
		graph.AddComputePass<HistoData>(u8"OcclusionClassifyHisto",
			[&](ComputePassBuilder& builder, HistoData& data)
			{
				data.occlusionClass = builder.ReadWrite(cull.occlusionClass, rhi::PipelineAccess::UavCompute);
				data.occlusionInstanceFlags = builder.ReadWrite(cull.occlusionInstanceFlags, rhi::PipelineAccess::UavCompute);
				data.occlusionProbe = builder.ReadWrite(cull.occlusionProbe, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, histoPipeline = _classifyHistoPipeline, instancesPipeline = _classifyInstancesPipeline, base](
				const RenderGraphRegistry& registry, const HistoData& data, rhi::CommandContext& ctx)
			{
				MeshletCullConstants constants{ base };
				constants.occlusionClassUav = registry.GetUavIndex(data.occlusionClass);
				constants.occlusionInstanceFlagsUav = registry.GetUavIndex(data.occlusionInstanceFlags);
				constants.occlusionProbeUav = registry.GetUavIndex(data.occlusionProbe);
				ctx.SetPipeline(histoPipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (base.visibleMeshletCapacity + 63) / 64);
				// 2/3 のインスタンスの OR を 3/3 が読む(同じ UAV の書き → 読み)。
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(instancesPipeline);
				UploadPassConstants(*device, ctx, constants);
				DispatchTiled2D(ctx, (base.instanceCount + 63) / 64);
			});
	}
}
