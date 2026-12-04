#include "HairRasterPass.h"
#include "HairDepthLinearize.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <algorithm>
#include <cmath>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairRaster.CsHairRaster.g.h>

namespace zen
{
	namespace hairgen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kTileSize{ 16 };
		constexpr uint32_t kLevelCount{ 8 };
		constexpr uint32_t kMaxTileEntries32{ 65536 }; // 32bit の経路: 層の鍵に入る順位は 16bit

		[[nodiscard]] rhi::BufferDesc MakeBufferDesc(const uint64_t sizeInBytes)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = (std::max)(sizeInBytes, uint64_t{ 16 });
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return desc;
		}

		// 段が触るバッファ(bit)。
		enum : uint32_t
		{
			kHistogram = 1u << 0,
			kTileLevel = 1u << 1,
			kTileCount = 1u << 2,
			kTileOffset = 1u << 3,
			kTileCursor = 1u << 4,
			kEntries = 1u << 5,
			kStats = 1u << 6,
			kSortedEntries = 1u << 7,
		};
	}

	HairRasterPass::HairRasterPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makePipeline = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.HairRaster", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makePipeline("CsHairTileClear", u8"HairTileClearPipeline");
		_countPipeline = makePipeline("CsHairTileCount", u8"HairTileCountPipeline");
		_budgetTilePipeline = makePipeline("CsHairBudgetTile", u8"HairBudgetTilePipeline");
		_budgetGlobalPipeline = makePipeline("CsHairBudgetGlobal", u8"HairBudgetGlobalPipeline");
		_allocatePipeline = makePipeline("CsHairTileAllocate", u8"HairTileAllocatePipeline");
		_writePipeline = makePipeline("CsHairTileWrite", u8"HairTileWritePipeline");
		// 64bit のアトミックを使うシェーダは、使えない機種では PSO を作らない(作ると失敗する)。
		if (device.SupportsInt64Atomics())
		{
			_rasterPipeline = makePipeline("CsHairRaster", u8"HairRasterPipeline");
			_rasterEarlyOutPipeline = makePipeline("CsHairRasterEarlyOut", u8"HairRasterEarlyOutPipeline");
		}
		_raster32Pipeline = makePipeline("CsHairRaster32", u8"HairRaster32Pipeline");
		_raster32EarlyOutPipeline = makePipeline("CsHairRaster32EarlyOut", u8"HairRaster32EarlyOutPipeline");
	}

	HairRasterPass::~HairRasterPass()
	{
	}

	HairRasterOutput HairRasterPass::AddPass(RenderGraph& graph, const RenderView& view, const RGBufferHandle segments,
		const uint32_t segmentCount, const RGBufferHandle colors, const RGTextureHandle sceneDepth, const HairRasterSettings& settings)
	{
		const uint32_t width{ view.GetWidth() };
		const uint32_t height{ view.GetHeight() };
		const uint32_t tilesX{ (width + kTileSize - 1) / kTileSize };
		const uint32_t tilesY{ (height + kTileSize - 1) / kTileSize };
		const uint64_t tileCount{ static_cast<uint64_t>(tilesX) * tilesY };

		const RGBufferHandle histogram{ graph.CreateBuffer(u8"HairTileHistogram", MakeBufferDesc(tileCount * kLevelCount * 4)) };
		const RGBufferHandle tileLevels{ graph.CreateBuffer(u8"HairTileLevel", MakeBufferDesc(tileCount * 4)) };
		const RGBufferHandle tileCounts{ graph.CreateBuffer(u8"HairTileCount", MakeBufferDesc(tileCount * 4)) };
		const RGBufferHandle tileOffsets{ graph.CreateBuffer(u8"HairTileOffset", MakeBufferDesc(tileCount * 4)) };
		const RGBufferHandle tileCursors{ graph.CreateBuffer(u8"HairTileCursor", MakeBufferDesc(tileCount * 4)) };
		const RGBufferHandle entries{ graph.CreateBuffer(u8"HairTileEntries", MakeBufferDesc(static_cast<uint64_t>(settings.maxEntries) * 4)) };
		const RGBufferHandle stats{ graph.CreateBuffer(u8"HairRasterStats", MakeBufferDesc(sizeof(HairRasterStats))) };
		const RGBufferHandle sortedEntries{ graph.CreateBuffer(u8"HairTileEntriesSorted", MakeBufferDesc(static_cast<uint64_t>(settings.maxEntries) * 4)) };

		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		colorDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle color{ graph.CreateTexture(u8"HairColor", colorDesc) };
		rhi::TextureDesc depthDesc{ colorDesc };
		depthDesc.format = rhi::TextureFormat::R32_Float;
		const RGTextureHandle hairDepth{ graph.CreateTexture(u8"HairDepth", depthDesc) };

		const HairDepthLinearize linearize{ MakeHairDepthLinearize(view) };
		const bool atomics32{ settings.force32BitAtomics || !_rasterPipeline.IsValid() };

		hairgen::gHairCB base{};
		base.segmentCount = segmentCount;
		base.width = width;
		base.height = height;
		base.tilesX = tilesX;
		base.tilesY = tilesY;
		base.maxEntries = settings.maxEntries;
		base.maxTileEntries = atomics32 ? (std::min)(settings.maxTileEntries, kMaxTileEntries32) : settings.maxTileEntries;
		base.depthLinearizeMul = linearize.mul;
		base.depthLinearizeAdd = linearize.add;
		base.thickWidth = settings.thickWidth;
		base.experimentFlags = settings.experimentFlags;
		base.lodKeep = settings.lodKeep;
		base.transmittanceCutoff = settings.transmittanceCutoff;
		base.depthCoverage = settings.depthCoverage;
		base.keyNear = (std::max)(settings.keyNear, 1.0e-4f);
		base.keyInvLogRange = 1.0f / std::log((std::max)(settings.keyFar, base.keyNear * 1.001f) / base.keyNear);

		struct StageData
		{
			RGBufferReadAccess segments{};
			RGBufferReadAccess colors{};
			RGBufferWriteAccess histogram{};
			RGBufferWriteAccess tileLevel{};
			RGBufferWriteAccess tileCount{};
			RGBufferWriteAccess tileOffset{};
			RGBufferWriteAccess tileCursor{};
			RGBufferWriteAccess entries{};
			RGBufferWriteAccess stats{};
			RGBufferWriteAccess sortedEntries{};
			RGTextureSRV depth{};
			RGTextureUAV output{};
			RGTextureUAV depthOutput{};
		};
		// 1 段ぶんのコンピュートパス。writes = この段が初めて全体を書くバッファ / readWrites = 読んで書く(または読むだけの)バッファ。
		// シェーダは全部 RW の raw バッファとして触る(読むだけの段も UAV で読む = SRV への遷移を挟まない)。
		uint32_t stageNumber{ 0 };
		uint32_t written{ 0 }; // ここまでの段が書いたバッファ(計測用の打ち切りで飛ばした段のぶんは立たない)
		const auto addStage = [&](const char8_t* name, const rhi::PipelineHandle pipeline, uint32_t writes,
			uint32_t readWrites, const bool readSegments, const bool raster, const bool dispatch,
			const uint32_t groupsX, const uint32_t groupsY)
		{
			++stageNumber;
			// 計測用の打ち切り: 最後の段は出力を確保するために積むが、実行はしない。
			const bool run{ dispatch && stageNumber <= settings.stageLimit };
			if (!raster && !run)
			{
				return;
			}
			// 前の段が書いていないバッファは、この段が「書く」と宣言する(読んでから書く宣言は、誰も書いていない資源にはできない。
			// 飛ばした段がある = 計測用の打ち切り or 線分なし = どちらも中身は読まれない)。
			const uint32_t unwritten{ readWrites & ~written };
			writes |= unwritten;
			readWrites &= ~unwritten;
			written |= writes;
			(void)graph.AddComputePass<StageData>(name,
				[&](ComputePassBuilder& builder, StageData& data)
				{
					const auto declare = [&](const uint32_t bit, const RGBufferHandle buffer, RGBufferWriteAccess& access)
					{
						if ((writes & bit) != 0)
						{
							access = builder.Write(buffer, rhi::PipelineAccess::UavCompute);
						}
						else if ((readWrites & bit) != 0)
						{
							access = builder.ReadWrite(buffer, rhi::PipelineAccess::UavCompute);
						}
					};
					declare(kHistogram, histogram, data.histogram);
					declare(kTileLevel, tileLevels, data.tileLevel);
					declare(kTileCount, tileCounts, data.tileCount);
					declare(kTileOffset, tileOffsets, data.tileOffset);
					declare(kTileCursor, tileCursors, data.tileCursor);
					declare(kEntries, entries, data.entries);
					declare(kStats, stats, data.stats);
					declare(kSortedEntries, sortedEntries, data.sortedEntries);
					if (readSegments)
					{
						data.segments = builder.Read(segments, rhi::PipelineAccess::SrvCompute);
					}
					if (raster)
					{
						if (colors.IsValid())
						{
							data.colors = builder.Read(colors, rhi::PipelineAccess::SrvCompute);
						}
						if (sceneDepth.IsValid())
						{
							data.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvCompute);
						}
						data.output = builder.Write(graph.CreateUAV(color));
						data.depthOutput = builder.Write(graph.CreateUAV(hairDepth));
					}
				},
				[device = &_device, pipeline, base, groupsX, groupsY, run](
					const RenderGraphRegistry& registry, const StageData& data, rhi::CommandContext& ctx)
				{
					if (!run)
					{
						return;
					}
					hairgen::gHairCB constants{ base };
					const auto uav = [&](const RGBufferWriteAccess& access)
					{
						return access.IsValid() ? registry.GetUavIndex(access) : rhi::InvalidBindlessIndex;
					};
					// ゼロ初期化は有効 index 0 なので、使わない添字も必ず無効で明示する。
					constants.segmentsSrv = data.segments.IsValid() ? registry.GetSrvIndex(data.segments) : rhi::InvalidBindlessIndex;
					constants.colorsSrv = data.colors.IsValid() ? registry.GetSrvIndex(data.colors) : rhi::InvalidBindlessIndex;
					constants.histogramUav = uav(data.histogram);
					constants.tileLevelUav = uav(data.tileLevel);
					constants.tileCountUav = uav(data.tileCount);
					constants.tileOffsetUav = uav(data.tileOffset);
					constants.tileCursorUav = uav(data.tileCursor);
					constants.entriesUav = uav(data.entries);
					constants.statsUav = uav(data.stats);
					constants.sortedEntriesUav = uav(data.sortedEntries);
					constants.depthSrv = data.depth.IsValid() ? registry.GetSrvIndex(data.depth) : rhi::InvalidBindlessIndex;
					constants.outputUav = data.output.IsValid() ? registry.GetUavIndex(data.output) : rhi::InvalidBindlessIndex;
					constants.depthOutputUav = data.depthOutput.IsValid() ? registry.GetUavIndex(data.depthOutput) : rhi::InvalidBindlessIndex;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(groupsX, groupsY, 1);
				});
		};

		const uint32_t tileGroups{ (std::max)(static_cast<uint32_t>((tileCount + 63) / 64), 1u) };
		const uint32_t segmentGroups{ (segmentCount + 63) / 64 };
		const bool hasSegments{ segmentCount > 0 };
		addStage(u8"Hair.TileClear", _clearPipeline, kHistogram | kTileCursor | kStats, 0, false, false, true, tileGroups, 1);
		addStage(u8"Hair.TileCount", _countPipeline, 0, kHistogram, true, false, hasSegments, segmentGroups, 1);
		addStage(u8"Hair.BudgetTile", _budgetTilePipeline, kTileLevel, kHistogram | kStats, false, false, true, tileGroups, 1);
		addStage(u8"Hair.BudgetGlobal", _budgetGlobalPipeline, 0, kStats, false, false, true, 1, 1);
		addStage(u8"Hair.TileAllocate", _allocatePipeline, kTileCount | kTileOffset, kHistogram | kTileLevel | kStats, false, false, true, tileGroups, 1);
		addStage(u8"Hair.TileWrite", _writePipeline, kEntries, kTileLevel | kTileOffset | kTileCursor, true, false, hasSegments, segmentGroups, 1);
		// 線分が無いときも最後の段は走らせる(全画素へ「透過率 1」を書く = 出力を未初期化で返さない。全タイルの件数は 0)。
		const bool earlyOut{ settings.transmittanceCutoff > 0.0f };
		addStage(u8"Hair.Raster", atomics32 ? (earlyOut ? _raster32EarlyOutPipeline : _raster32Pipeline) : (earlyOut ? _rasterEarlyOutPipeline : _rasterPipeline), kSortedEntries, kTileLevel | kTileCount | kTileOffset | kEntries | kStats, hasSegments, true, true, tilesX, tilesY);

		HairRasterOutput output{};
		output.color = color;
		output.depth = hairDepth;
		output.stats = stats;
		return output;
	}
}
