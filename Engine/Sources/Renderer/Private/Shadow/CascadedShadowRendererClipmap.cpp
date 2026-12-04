#include "CascadedShadowRenderer.h"
#include "MeshletShadowPass.h"
#include "ShadowCache.h"
#include "ShadowDrawSupport.h"
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/MeshletScene.h"
#include "../VisBuffer/MeshletStats.h"
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

// 影のキャッシュ(展開・書き戻し・合成 HZB)のパス定数ミラー。
#include <Passes/ShadowCache.CsShadowCacheWriteback.g.h>

namespace zen
{
	namespace
	{
		namespace cachegen = generated::targets::windows_dx12;

		constexpr const char8_t* kClipmapPassNames[ShadowOutput::kCascadeCount]{
			u8"ShadowCascade0", u8"ShadowCascade1", u8"ShadowCascade2", u8"ShadowCascade3" };
		constexpr const char8_t* kStaticPassNames[ShadowOutput::kCascadeCount]{
			u8"ShadowCacheStatic0", u8"ShadowCacheStatic1", u8"ShadowCacheStatic2", u8"ShadowCacheStatic3" };
		// 合成 HZB = 16 × 16 タイル + mip(16 / 8 / 4 / 2 / 1)。
		constexpr uint32_t kShadowCacheTileHzbMips{ 5 };
		static_assert((kShadowClipmapTilesPerSide >> (kShadowCacheTileHzbMips - 1)) == 1);

		/** FNV-1a(描く形を変える設定が変わったら全段を捨てる)。 */
		struct ShadowCacheShapeHasher final
		{
			uint64_t value{ 14695981039346656037ull };
			template<typename T>
			void Add(const T& field)
			{
				const auto* bytes{ reinterpret_cast<const unsigned char*>(&field) };
				for (size_t i = 0; i < sizeof(T); ++i)
				{
					value = (value ^ bytes[i]) * 1099511628211ull;
				}
			}
		};

		/** 汚れビット・書き戻しの一覧を定数へ詰める。 */
		void FillShadowCacheTileConstants(cachegen::gShadowCacheCB& constants, const ShadowClipmapTileMask& mask, uint32_t& outDirtyCount)
		{
			for (uint32_t i{ 0 }; i < kShadowClipmapTileCount / 32; ++i)
			{
				constants.dirtyBits[i / 4][i % 4] = mask.words[i];
			}
			uint32_t count{ 0 };
			for (uint32_t tile{ 0 }; tile < kShadowClipmapTileCount; ++tile)
			{
				if (!mask.Test(tile))
				{
					continue;
				}
				const uint32_t word{ count >> 2 };
				constants.dirtyTiles[word >> 2][word & 3] |= tile << ((count & 3) * 8);
				++count;
			}
			outDirtyCount = count;
		}
	}

	ShadowOutput CascadedShadowRenderer::AddClipmapPasses(RenderGraph& graph, const RenderView& mainView,
		const Vector3f& lightDirection, const Span<const DrawPacket> packets, const MeshletShadowContext* meshlet,
		const ShadowClipmapPassInputs& inputs)
	{
		ShadowOutput output{};
		if (_clipmapCache == nullptr)
		{
			_clipmapCache = std::make_unique<ShadowClipmapCache>(_device);
		}

		// ---- 形を変える設定(変わったら全段を捨てる。§4.2)。 ----
		ShadowCacheShapeHasher shape{};
		shape.Add(_settings.resolution);
		shape.Add(_settings.distance);
		shape.Add(_settings.depthBias);
		shape.Add(_settings.slopeScaledDepthBias);
		if (meshlet != nullptr)
		{
			shape.Add(meshlet->lodPixelThreshold);
			shape.Add(meshlet->maskedLodPixelThreshold);
			shape.Add(meshlet->clusterLodEnabled);
			shape.Add(meshlet->minContributionTexels);
			// SW ラスタを実際に使うか(履歴二相 = Occlusion 1 では使わない。CascadedShadowRenderer::BuildCascadeCullView と同じ条件。
			// SW と HW は被覆・深度の補間がビット一致しない = 切り替わったら全段を捨てる。Codex 実装レビュー 1 巡目)。
			const bool swActive{ meshlet->swRaster && !meshlet->occlusionEnabled };
			shape.Add(swActive);
			shape.Add(meshlet->swPixelThreshold);
		}

		ShadowClipmapCache::FrameInputs frame{};
		frame.scene = meshlet != nullptr ? meshlet->scene : nullptr;
		frame.materials = inputs.materials;
		frame.collections = inputs.collections;
		frame.cameraPosition = mainView.GetCameraPosition();
		frame.lightDirection = lightDirection;
		frame.settings.resolution = _settings.resolution;
		frame.settings.distance = _settings.distance;
		frame.frameIndex = mainView.GetFrameIndex();
		frame.shapeHash = shape.value;
		frame.cacheEnabled = inputs.mode >= 2;
		frame.forceRebuild = inputs.forceRebuild;
		frame.invalidateCounter = inputs.invalidateCounter;
		frame.settleFrames = inputs.settleFrames;
		const ShadowClipmapCache::FramePlan plan{ _clipmapCache->BeginFrame(graph, frame) };
		if (!plan.layout.valid)
		{
			return output;
		}
		const ShadowClipmapLayout& layout{ plan.layout };
		_lastClipmapStats = ShadowClipmapFrameStats{};
		for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
		{
			_lastClipmapStats.dirtyTiles[level] = plan.dirty[level].Count();
		}
		_lastClipmapStats.dirtyAabbs = plan.dirtyAabbs;
		_lastClipmapStats.staticInstances = plan.staticInstances;
		_lastClipmapStats.settlingInstances = plan.dynamicInstances;
		_lastClipmapStats.fullInvalidate = plan.fullInvalidate;
		_lastClipmapStats.useCache = plan.useCache;
		output.clipmap = true;
		output.count = ShadowOutput::kCascadeCount;
		output.nearPlane = mainView.GetNearPlane();
		for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
		{
			output.cascades[level].viewProj = layout.levels[level].viewProj;
			output.cascades[level].texelWorldSize = layout.levels[level].texelWorldSize;
			output.splits[level] = layout.levels[level].selectLimit;
		}

		const bool useCache{ plan.useCache && meshlet != nullptr };
		const uint32_t resolution{ layout.resolution };

		// ---- 静的層: 汚れたタイルのある段だけ、合成 HZB(汚れ = 何も隠さない / きれい = 全部隠す)で静的なキャスターをカリング。 ----
		bool staticDraw[ShadowOutput::kCascadeCount]{};
		MeshletCullOutputs staticCull[ShadowOutput::kCascadeCount]{};
		if (useCache && !inputs.debugSkipStaticRedraw)
		{
			MeshletCullViewParams views[ShadowOutput::kCascadeCount]{};
			uint32_t viewLevel[ShadowOutput::kCascadeCount]{};
			uint32_t viewCount{ 0 };
			for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
			{
				if (!plan.dirty[level].Any())
				{
					continue;
				}
				MeshletCullViewParams view{ BuildCascadeCullView(*meshlet, level, output.cascades[level], RGBufferHandle{}, nullptr) };
				view.layerSelect = 1;
				view.layerBits = plan.layerBits;
				view.layerBitsSrv = plan.layerBitsSrv;
				if (!plan.dirty[level].All())
				{
					rhi::TextureDesc hzbDesc{};
					hzbDesc.width = kShadowClipmapTilesPerSide;
					hzbDesc.height = kShadowClipmapTilesPerSide;
					hzbDesc.format = rhi::TextureFormat::R32_Float;
					hzbDesc.numMipLevels = static_cast<uint8_t>(kShadowCacheTileHzbMips);
					hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
					const RGTextureHandle hzb{ graph.CreateTexture(u8"ShadowCacheTileHzb", hzbDesc) };
					struct TileHzbData
					{
						RGTextureUAV mips[kShadowCacheTileHzbMips]{};
					};
					cachegen::gShadowCacheCB constants{};
					uint32_t dirtyCount{ 0 };
					FillShadowCacheTileConstants(constants, plan.dirty[level], dirtyCount);
					constants.hzbMipCount = kShadowCacheTileHzbMips;
					graph.AddComputePass<TileHzbData>(u8"ShadowCacheTileHzb",
						[&](ComputePassBuilder& builder, TileHzbData& data)
						{
							for (uint32_t mip{ 0 }; mip < kShadowCacheTileHzbMips; ++mip)
							{
								data.mips[mip] = builder.Write(graph.CreateUAV(hzb, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))));
							}
						},
						[device = &_device, pipeline = _cacheTileHzbPipeline, constants](
							const RenderGraphRegistry& registry, const TileHzbData& data, rhi::CommandContext& ctx)
						{
							cachegen::gShadowCacheCB filled{ constants };
							for (uint32_t mip{ 0 }; mip < 4; ++mip)
							{
								filled.hzbUavs[mip] = registry.GetUavIndex(data.mips[mip]);
							}
							filled.hzbUav4 = registry.GetUavIndex(data.mips[4]);
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, filled);
							ctx.Dispatch(1, 1, 1);
						});
					// 受光面カリングと同じ判定(ortho・標準 Z・Max = nearest > farthest で隠れる)。今フレームの行列で球を投影する。
					view.hzb = hzb;
					view.hzbWidth = kShadowClipmapTilesPerSide;
					view.hzbHeight = kShadowClipmapTilesPerSide;
					view.hzbMipCount = kShadowCacheTileHzbMips;
					view.occlusionEnabled = true;
					view.occlusionOrtho = true;
					view.occlusionMinHzbTexels = 1;
					view.prevViewProj = output.cascades[level].viewProj;
					view.occlusionCurrentFrame = true;
				}
				viewLevel[viewCount] = level;
				views[viewCount++] = view;
			}
			if (viewCount > 0)
			{
				const RenderGraph::AsyncComputeScope asyncScope{ graph, meshlet->asyncCompute };
				MeshletCullOutputs outs[ShadowOutput::kCascadeCount]{};
				meshlet->cullPass->AddMultiViewPasses(graph, *meshlet->scene, Span<const MeshletCullViewParams>{ views, viewCount }, outs);
				for (uint32_t v{ 0 }; v < viewCount; ++v)
				{
					staticCull[viewLevel[v]] = outs[v];
					staticDraw[viewLevel[v]] = outs[v].capacity > 0;
				}
			}
		}

		// ---- 動的層(キャッシュなしなら全部): 今と同じ受光面カリング。 ----
		MeshletCullOutputs dynamicCull[ShadowOutput::kCascadeCount]{};
		if (meshlet != nullptr)
		{
			const RenderGraph::AsyncComputeScope asyncScope{ graph, meshlet->asyncCompute };
			ReceiverHzbSet receivers{};
			if (meshlet->occlusionReproject)
			{
				Matrix44f matrices[ShadowOutput::kCascadeCount]{};
				for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
				{
					matrices[level] = output.cascades[level].viewProj;
				}
				receivers = AddReceiverHzbPasses(graph, *meshlet, ShadowOutput::kCascadeCount, matrices);
			}
			MeshletCullViewParams views[ShadowOutput::kCascadeCount]{};
			for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
			{
				views[level] = BuildCascadeCullView(*meshlet, level, output.cascades[level], RGBufferHandle{},
					receivers.valid ? &receivers : nullptr);
				if (useCache)
				{
					views[level].layerSelect = 2;
					views[level].layerBits = plan.layerBits;
					views[level].layerBitsSrv = plan.layerBitsSrv;
				}
			}
			meshlet->cullPass->AddMultiViewPasses(graph, *meshlet->scene,
				Span<const MeshletCullViewParams>{ views, ShadowOutput::kCascadeCount }, dynamicCull);
		}

		// SW 深度は全段・全層で 1 枚(最初に SW を使うところで作り、1 回だけクリア)。
		MeshletShadowSw swTarget{};
		const auto prepareSw = [&](const MeshletCullOutputs& cull, const Matrix44f& viewProj) -> MeshletShadowSw
		{
			const bool useSw{ meshlet != nullptr && meshlet->swRaster && cull.capacity > 0 && cull.swDispatchArgs.IsValid() };
			if (!useSw)
			{
				return MeshletShadowSw{};
			}
			if (!swTarget.IsValid())
			{
				swTarget = meshlet->shadowPass->CreateSwTarget(graph, resolution, resolution);
			}
			return meshlet->shadowPass->AddSwRasterPasses(graph, *meshlet->scene, cull, viewProj, swTarget);
		};

		for (uint32_t level{ 0 }; level < ShadowOutput::kCascadeCount; ++level)
		{
			const ShadowClipmapLevel& window{ layout.levels[level] };
			const Matrix44f viewProj{ window.viewProj };
			const ShadowClipmapTileMask& dirty{ plan.dirty[level] };

			rhi::TextureDesc depthDesc{};
			depthDesc.width = resolution;
			depthDesc.height = resolution;
			depthDesc.format = rhi::TextureFormat::D32_Float;
			depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			depthDesc.clearDepth = 1.0f; // 標準 Z: far = 1 でクリア
			RGTextureHandle depth{ graph.CreateTexture(u8"ShadowCascade", depthDesc) };

			// 展開の定数(汚れビット・トーラスのずれ)。
			cachegen::gShadowCacheCB cacheConstants{};
			uint32_t dirtyCount{ 0 };
			FillShadowCacheTileConstants(cacheConstants, dirty, dirtyCount);
			cacheConstants.physOffset[0] = ShadowClipmapPhysicalOffset(window.originX, resolution);
			cacheConstants.physOffset[1] = ShadowClipmapPhysicalOffset(window.originY, resolution);
			cacheConstants.resolution = resolution;
			cacheConstants.tileTexels = layout.tileTexels;
			cacheConstants.dirtyTileCount = dirtyCount;
			const RGTextureHandle cache{ useCache ? _clipmapCache->ImportCache(graph, level) : RGTextureHandle{} };
			const bool expand{ useCache && cache.IsValid() && !dirty.All() };
			bool cleared{ false }; // 毎フレームの深度を作った(クリア + 展開 + 静的)か

			// ---- 1〜3: 汚れたタイルがある段 = 展開 + 静的の描き直し → 書き戻し。 ----
			if (useCache && cache.IsValid() && dirtyCount > 0)
			{
				const MeshletCullOutputs& cull{ staticCull[level] };
				const MeshletShadowBins bins{ staticDraw[level]
					? meshlet->shadowPass->AddBinPasses(graph, *meshlet->scene, cull, cull.meshDispatchArgs) : MeshletShadowBins{} };
				const MeshletShadowSw sw{ staticDraw[level] ? prepareSw(cull, viewProj) : MeshletShadowSw{} };
				struct StaticPassData
				{
					RGTextureHandle depth{};
					RGTextureSRV cache{};
					MeshletShadowDraw meshletDraw{};
				};
				const StaticPassData& staticPass{ graph.AddRasterPass<StaticPassData>(kStaticPassNames[level],
					[&](RasterPassBuilder& builder, StaticPassData& data)
					{
						data.depth = builder.UseDepthTarget(graph.CreateDSV(depth), rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
						if (expand)
						{
							data.cache = builder.Read(graph.CreateSRV(cache), rhi::PipelineAccess::SrvPixel);
						}
						if (staticDraw[level])
						{
							data.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, cull,
								RGBufferHandle{}, 0u, meshlet->material, bins, sw);
						}
					},
					[device = &_device, expandPipeline = _cacheExpandPipeline, cacheConstants, viewProj,
						meshletShadow = meshlet->shadowPass](
						const RenderGraphRegistry& registry, const StaticPassData& data, rhi::CommandContext& ctx)
					{
						if (data.cache.IsValid())
						{
							cachegen::gShadowCacheCB filled{ cacheConstants };
							filled.cacheSrv = registry.GetSrvIndex(data.cache);
							ctx.SetPipeline(expandPipeline);
							UploadPassConstants(*device, ctx, filled);
							ctx.Draw(3, 1, 0, 0);
						}
						meshletShadow->ExecuteDepth(registry, data.meshletDraw, ctx, viewProj);
					}) };
				depth = staticPass.depth;
				cleared = true;

				struct WritebackData
				{
					RGTextureSRV depth{};
					RGTextureUAV cache{};
				};
				const uint32_t groupsPerTile{ (layout.tileTexels + 7) / 8 };
				graph.AddComputePass<WritebackData>(u8"ShadowCacheWriteback",
					[&](ComputePassBuilder& builder, WritebackData& data)
					{
						data.depth = builder.Read(graph.CreateSRV(depth), rhi::PipelineAccess::SrvCompute);
						data.cache = builder.ReadWrite(graph.CreateUAV(cache), rhi::PipelineAccess::UavCompute); // 汚れたタイルだけ書く
						builder.SideEffect(); // 書き先は永続キャッシュ(このフレームの読み手は無い)
					},
					[device = &_device, pipeline = _cacheWritebackPipeline, cacheConstants, groupsPerTile, dirtyCount](
						const RenderGraphRegistry& registry, const WritebackData& data, rhi::CommandContext& ctx)
					{
						cachegen::gShadowCacheCB filled{ cacheConstants };
						filled.depthSrv = registry.GetSrvIndex(data.depth);
						filled.cacheUav = registry.GetUavIndex(data.cache);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, filled);
						ctx.Dispatch(groupsPerTile, groupsPerTile, dirtyCount);
					});
			}

			// ---- 4: 動的なキャスター + 従来経路の packet(キャッシュなしなら全部)。汚れたタイルが無い段は展開もここで行う。 ----
			const MeshletCullOutputs& cull{ dynamicCull[level] };
			const bool dynamicDraw{ meshlet != nullptr && cull.capacity > 0 };
			const MeshletShadowBins bins{ dynamicDraw
				? meshlet->shadowPass->AddBinPasses(graph, *meshlet->scene, cull, cull.meshDispatchArgs) : MeshletShadowBins{} };
			if (dynamicDraw && meshlet->stats != nullptr)
			{
				meshlet->stats->AddCount(graph, *meshlet->scene, cull, cull.meshDispatchArgs, false, cull.swDispatchArgs.IsValid(),
					static_cast<MeshletStats::Slot>(static_cast<uint32_t>(MeshletStats::Slot::Cascade0) + level));
			}
			const MeshletShadowSw sw{ dynamicDraw ? prepareSw(cull, viewProj) : MeshletShadowSw{} };
			const rhi::GpuVirtualAddress viewConstants{ AllocateShadowViewConstants(_device, viewProj) };
			const bool expandHere{ expand && !cleared };
			struct DynamicPassData
			{
				RGTextureHandle depth{};
				RGTextureSRV cache{};
				Span<const DrawPacket> packets{};
				MeshletShadowDraw meshletDraw{};
			};
			const DynamicPassData& pass{ graph.AddRasterPass<DynamicPassData>(kClipmapPassNames[level],
				[&](RasterPassBuilder& builder, DynamicPassData& data)
				{
					data.depth = builder.UseDepthTarget(graph.CreateDSV(depth),
						cleared ? rhi::DepthStencilTargetAction::Load_Store : rhi::DepthStencilTargetAction::Clear_Store, 1.0f);
					if (expandHere)
					{
						data.cache = builder.Read(graph.CreateSRV(cache), rhi::PipelineAccess::SrvPixel);
					}
					data.packets = packets;
					if (dynamicDraw)
					{
						data.meshletDraw = meshlet->shadowPass->Declare(builder, *meshlet->scene, cull,
							RGBufferHandle{}, 0u, meshlet->material, bins, sw);
					}
				},
				[pipelines = _pipelines, device = &_device, expandPipeline = _cacheExpandPipeline, cacheConstants, viewConstants,
					viewProj, meshletShadow = meshlet != nullptr ? meshlet->shadowPass : nullptr](
					const RenderGraphRegistry& registry, const DynamicPassData& data, rhi::CommandContext& ctx)
				{
					if (data.cache.IsValid())
					{
						cachegen::gShadowCacheCB filled{ cacheConstants };
						filled.cacheSrv = registry.GetSrvIndex(data.cache);
						ctx.SetPipeline(expandPipeline);
						UploadPassConstants(*device, ctx, filled);
						ctx.Draw(3, 1, 0, 0);
					}
					ctx.SetPipeline(pipelines.Get(ShadowCullVariant::SingleSided));
					SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstants); // b1 = この段のライト viewProj
					ExecuteShadowPackets(ctx, pipelines, data.packets, ShadowPacketMode::HonorMasked);
					if (meshletShadow != nullptr)
					{
						meshletShadow->ExecuteDepth(registry, data.meshletDraw, ctx, viewProj);
					}
				}) };
			output.maps[level] = pass.depth;
		}
		return output;
	}
}
