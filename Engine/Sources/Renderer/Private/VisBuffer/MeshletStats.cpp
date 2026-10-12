#include "MeshletStats.h"
#include "MeshletCullPass.h"
#include "MeshletScene.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>
#include <Passes/MeshletStats.CsMeshletStatsCount.g.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshletStats, Info, All);

		CVarInt GCVarStatsMeshlet(u8"stats.Meshlet", 0,
			u8"メッシュレットの描画量(可視クラスタ数・三角形数。主ビュー相 1/2・CSM カスケード)を N フレームごとの平均でログ出力(0=Off)");

		using MeshletStatsConstants = generated::targets::windows_dx12::gMeshletStatsCB;

		constexpr uint32_t kSlotBytes{ MeshletStats::kValuesPerSlot * 4 };
		constexpr const char8_t* kSlotNames[]{ u8"main.phase1", u8"main.phase2", u8"cascade0", u8"cascade1", u8"cascade2", u8"cascade3" };
	}

	MeshletStats::MeshletStats(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		static_assert(std::size(kSlotNames) == static_cast<size_t>(Slot::Count));
		rhi::ComputePipelineDesc clear{};
		clear.computeShader = shaders.GetBytecode("Passes.MeshletStats", "CsMeshletStatsClear");
		clear.debugName = u8"MeshletStatsClear";
		_clearPipeline = psoCache.GetOrCreate(clear);
		rhi::ComputePipelineDesc count{};
		count.computeShader = shaders.GetBytecode("Passes.MeshletStats", "CsMeshletStatsCount");
		count.debugName = u8"MeshletStatsCount";
		_countPipeline = psoCache.GetOrCreate(count);
	}

	MeshletStats::~MeshletStats()
	{
		if (_readback.IsValid())
		{
			_device.DestroyBuffer(_readback);
		}
	}

	bool MeshletStats::Enabled()
	{
		return GCVarStatsMeshlet.Get() > 0;
	}

	void MeshletStats::BeginFrame(const uint64_t frameIndex)
	{
		_frameIndex = frameIndex;
		const uint32_t interval{ static_cast<uint32_t>((std::max)(GCVarStatsMeshlet.Get(), 0)) };
		if (interval == 0)
		{
			_framesAccumulated = 0;
			_sums = {};
			_samples = {};
			return;
		}
		// このリングの位置は MaxFramesInFlight 前のフレームが書いた(BeginFrame は GPU の完了を待機済み)。今フレームの copy は
		// graph の実行(この後)なので読み出しと競合しない。
		const uint32_t ring{ static_cast<uint32_t>(frameIndex % rhi::MaxFramesInFlight) };
		if (_readback.IsValid() && frameIndex >= rhi::MaxFramesInFlight
			&& _writtenFrame[ring] == (frameIndex - rhi::MaxFramesInFlight) + 1)
		{
			const auto* values{ static_cast<const uint32_t*>(_device.GetMappedAddress(_readback)) };
			for (uint32_t slot{ 0 }; slot < kSlotCount; ++slot)
			{
				if ((_writtenMask[ring] & (1u << slot)) == 0)
				{
					continue;
				}
				const uint32_t* v{ values + (ring * kSlotCount + slot) * kValuesPerSlot };
				for (uint32_t i{ 0 }; i < kValuesPerSlot; ++i)
				{
					_sums[slot][i] += v[i];
				}
				++_samples[slot];
			}
			++_framesAccumulated;
		}
		_writtenMask[ring] = 0;
		_writtenFrame[ring] = frameIndex + 1;

		if (_framesAccumulated >= interval)
		{
			// シーンのバケット構成(スロット共通。VisBufferRaster の全数再起動の本数 = 1 + twoSided + masked。
			// Docs/Design/VeniceGpuGapPlan.md §3 C2-a: 空グループの単価を測る前に本数 K を確定する)。
			ZEN_LOG(LogMeshletStats, Info,
				u8"[MeshletStats] buckets: live {Live} masked {Masked} twoSided {TwoSided}",
				_liveBucketCount, _maskedBucketCount, _hasTwoSidedBuckets ? 1u : 0u);
			for (uint32_t slot{ 0 }; slot < kSlotCount; ++slot)
			{
				if (_samples[slot] == 0)
				{
					continue;
				}
				const double inv{ 1.0 / static_cast<double>(_samples[slot]) };
				const auto avg = [&](const uint32_t i) { return static_cast<uint64_t>(static_cast<double>(_sums[slot][i]) * inv + 0.5); };
				ZEN_LOG(LogMeshletStats, Info,
					u8"[MeshletStats] {Frames}f avg {Slot}: clusters {Clusters} triangles {Triangles} "
					u8"(SW clusters {SwClusters} triangles {SwTriangles} / Masked clusters {MaskedClusters} triangles {MaskedTriangles}) "
					u8"instances {Instances} slots {Slots} judged {Judged} leaves {Leaves} root clusters {RootClusters} triangles {RootTriangles}",
					_samples[slot], kSlotNames[slot], avg(0), avg(1), avg(2), avg(3), avg(4), avg(5), avg(6), avg(7), avg(9), avg(8), avg(10), avg(11));
			}
			_framesAccumulated = 0;
			_sums = {};
			_samples = {};
		}
	}

	void MeshletStats::AddCount(RenderGraph& graph, const MeshletScene& scene, const MeshletCullOutputs& cull,
		const RGBufferHandle rangeArgs, const bool appendRange, const bool swSplit, const Slot slot)
	{
		if (!Enabled() || cull.capacity == 0 || !rangeArgs.IsValid() || !cull.visibleList.IsValid())
		{
			return;
		}
		if (!_readback.IsValid())
		{
			_readback = _device.CreateBuffer({ .sizeInBytes = static_cast<uint64_t>(rhi::MaxFramesInFlight) * kSlotCount * kSlotBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MeshletStatsReadback" });
			std::memset(_device.GetMappedAddress(_readback), 0, static_cast<size_t>(rhi::MaxFramesInFlight) * kSlotCount * kSlotBytes);
		}
		const uint32_t ring{ static_cast<uint32_t>(_frameIndex % rhi::MaxFramesInFlight) };
		_writtenMask[ring] |= 1u << static_cast<uint32_t>(slot);
		// バケット構成はログ(BeginFrame)で出す。同じフレームの全スロットで同じ scene = 最後の値で足りる。
		_liveBucketCount = scene.LiveBucketCount();
		_maskedBucketCount = scene.MaskedBucketCount();
		_hasTwoSidedBuckets = scene.HasTwoSidedBuckets();

		rhi::BufferDesc statsDesc{};
		statsDesc.sizeInBytes = kSlotBytes;
		statsDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
		statsDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle stats{ graph.CreateBuffer(u8"MeshletStats", statsDesc) };

		MeshletStatsConstants base{};
		base.instancesSrv = scene.InstancesSrv();
		base.meshesSrv = scene.MeshesSrv();
		base.slotsSrv = scene.SlotsSrv();
		base.slotBaseFromCounters = appendRange ? 1u : 0u;
		base.swSplit = swSplit ? 1u : 0u;
		base.hasMaskedBuckets = scene.HasMaskedBuckets() ? 1u : 0u;
		base.visibleMeshletCapacity = cull.capacity;

		struct ClearData
		{
			RGBufferWriteAccess stats{};
		};
		graph.AddComputePass<ClearData>(u8"MeshletStatsClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.stats = builder.Write(stats, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _clearPipeline, base](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				MeshletStatsConstants constants{ base };
				constants.statsUav = registry.GetUavIndex(data.stats);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(1, 1, 1);
			});

		struct CountData
		{
			RGBufferReadAccess rangeArgs{};
			RGBufferReadAccess visibleList{};
			RGBufferReadAccess counters{};
			RGBufferWriteAccess stats{};
		};
		graph.AddComputePass<CountData>(u8"MeshletStatsCount",
			[&](ComputePassBuilder& builder, CountData& data)
			{
				data.rangeArgs = builder.Read(rangeArgs, rhi::PipelineAccess::SrvCompute);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute);
				data.stats = builder.ReadWrite(stats, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _countPipeline, base](
				const RenderGraphRegistry& registry, const CountData& data, rhi::CommandContext& ctx)
			{
				MeshletStatsConstants constants{ base };
				constants.rangeArgsSrv = registry.GetSrvIndex(data.rangeArgs);
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.statsUav = registry.GetUavIndex(data.stats);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// 範囲の要素数の上限 = 容量(GPU で決まる要素数を超えたスレッドは何もしない。デバッグ専用なので起動数は気にしない)。
				DispatchTiled2D(ctx, (constants.visibleMeshletCapacity + 63u) / 64u);
			});

		struct CopyData
		{
			RGBufferReadAccess stats{};
			RGBufferReadAccess hierarchy{}; // 階層カリングの {葉の数, 仕事の数}(木の経路だけ)
		};
		graph.AddComputePass<CopyData>(u8"MeshletStatsReadback",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.stats = builder.Read(stats, rhi::PipelineAccess::CopySrc);
				if (cull.hierarchyCounters.IsValid())
				{
					data.hierarchy = builder.Read(cull.hierarchyCounters, rhi::PipelineAccess::CopySrc);
				}
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[readback = _readback, offset = (static_cast<uint64_t>(ring) * kSlotCount + static_cast<uint32_t>(slot)) * kSlotBytes](
				const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				// [0..7] [10] [11] は計数(MeshletStats.slang)。[8] [9] は木のカウンタ(無ければ 0 のまま = 下で消す)。
				ctx.CopyBuffer(readback, offset, registry.GetBuffer(data.stats), 0, 8 * 4);
				ctx.CopyBuffer(readback, offset + 10 * 4, registry.GetBuffer(data.stats), 10 * 4, 2 * 4);
				if (data.hierarchy.IsValid())
				{
					ctx.CopyBuffer(readback, offset + 8 * 4, registry.GetBuffer(data.hierarchy), 0, 8);
				}
			});
		if (!cull.hierarchyCounters.IsValid())
		{
			// 木を使わないビューは [8] [9] を 0 にする(前のフレームの値が残らないよう CPU 側で消す。読むのは次の周回)。
			auto* values{ static_cast<uint32_t*>(_device.GetMappedAddress(_readback)) };
			uint32_t* v{ values + (static_cast<uint64_t>(ring) * kSlotCount + static_cast<uint32_t>(slot)) * kValuesPerSlot };
			v[8] = 0;
			v[9] = 0;
		}
	}
}
