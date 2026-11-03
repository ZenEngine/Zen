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
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <Passes/MeshletStats.CsMeshletStatsCount.g.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshletStats, Info, All);

		CVarInt GCVarStatsMeshlet(u8"stats.Meshlet", 0,
			u8"メッシュレットの描画量(可視クラスタ数・三角形数。主ビュー相 1/2・CSM カスケード)を N フレームごとの平均でログ出力(0=Off)");

		// stats.MicroPoly の表示するビュー(MeshletStats::OverlayView。0 = off)。
		std::atomic<uint32_t> GMicroPolyView{ 0 };

		void LogMicroPolyViews()
		{
			ZEN_LOG(LogMeshletStats, Info, u8"stats.MicroPoly のビュー: (引数なし)/ main = 主ビュー(Main = 相 1 / Post = 相 2)、shadow = 影の全カスケード、"
				u8"shadow 0〜3 = 影の 1 カスケード、off = 消す");
		}

		// マイクロポリゴンの描画量の表を画面に出す(引数で主ビュー / 影を選ぶ)。計数は stats.Meshlet と同じ GPU の集計。
		ConsoleCommand GCmdStatsMicroPoly{ u8"stats.MicroPoly",
			u8"マイクロポリゴンの描画量(インスタンス・木の段・クラスタ・三角形・頂点)を画面の右上に表で出す: "
			u8"(引数なし)/ main = 主ビュー、shadow [0-3] = 影(全カスケード / 1 カスケード)、list = ビューの一覧(ログ)、off = 消す",
			[](const Span<const StringView> args)
			{
				using View = MeshletStats::OverlayView;
				View view{ View::Main };
				if (!args.empty())
				{
					const StringView first{ args[0] };
					if (first.EqualsIgnoreCase(u8"off") || first.Equals(u8"0"))
					{
						view = View::Off;
					}
					else if (first.EqualsIgnoreCase(u8"main") || first.EqualsIgnoreCase(u8"primary") || first.Equals(u8"1"))
					{
						view = View::Main;
					}
					else if (first.EqualsIgnoreCase(u8"shadow"))
					{
						view = View::Shadow;
						if (args.size() > 1)
						{
							const StringView index{ args[1] };
							if (index.Len() != 1 || index[0] < u8'0' || index[0] > u8'3')
							{
								ZEN_LOG(LogMeshletStats, Warning, u8"stats.MicroPoly shadow の番号は 0〜3: {Index}", index);
								return;
							}
							view = static_cast<View>(static_cast<uint32_t>(View::Cascade0) + static_cast<uint32_t>(index[0] - u8'0'));
						}
					}
					else if (first.EqualsIgnoreCase(u8"list"))
					{
						LogMicroPolyViews();
						return;
					}
					else
					{
						ZEN_LOG(LogMeshletStats, Warning, u8"stats.MicroPoly: 知らない引数 {Arg}", first);
						LogMicroPolyViews();
						return;
					}
				}
				GMicroPolyView.store(static_cast<uint32_t>(view), std::memory_order::relaxed);
			} };

		CVarString GCVarStatsMeshletDump(u8"stats.Meshlet.DumpVisible", u8"",
			u8"stats.Meshlet のログを出すたびに、主ビューの可視クラスタ・インスタンス・メッシュレコードをこのパスへ書き出す(空=Off。上書き)");

		constexpr uint32_t kNoDumpUav{ 0xFFFFFFFFu };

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
		for (const rhi::BufferHandle buffer : _dumpReadback)
		{
			if (buffer.IsValid())
			{
				_device.DestroyBuffer(buffer);
			}
		}
	}

	void MeshletStats::WriteVisibleDump()
	{
		const String& pathValue{ GCVarStatsMeshletDump.Get() };
		if (pathValue.empty())
		{
			return;
		}
		const std::filesystem::path path{ std::u8string{ pathValue.c_str() } };
		std::ofstream out{ path, std::ios::binary | std::ios::trunc };
		if (!out)
		{
			ZEN_LOG(LogMeshletStats, Warning, u8"[MeshletStats] 可視リストを書き出せません: {Path}", pathValue.c_str());
			return;
		}
		out << "# MeshletStats visible dump frame " << (_dumpFrame - 1) << "\n";
		out << _dumpSnapshot;
		uint64_t total{ 0 };
		// P の番号 = スロット + 1(1 = 主ビュー相 1、2 = 相 2、3〜6 = カスケード 0〜3)。
		for (uint32_t phase{ 0 }; phase < kSlotCount; ++phase)
		{
			if ((_dumpSlotMask & (1u << phase)) == 0 || !_dumpReadback[phase].IsValid())
			{
				continue;
			}
			const auto* values{ static_cast<const uint32_t*>(_device.GetMappedAddress(_dumpReadback[phase])) };
			const uint32_t count{ (std::min)(values[0], _dumpCapacity[phase]) };
			out << "P " << (phase + 1) << " " << values[0] << " " << count << "\n";
			std::string line{};
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				line.clear();
				line += "V ";
				line += std::to_string(phase + 1);
				line += ' ';
				line += std::to_string(values[4 + i * 2]);
				line += ' ';
				line += std::to_string(values[4 + i * 2 + 1]);
				line += '\n';
				out << line;
			}
			total += count;
		}
		ZEN_LOG(LogMeshletStats, Info, u8"[MeshletStats] 可視リストを書き出しました: {Count} 件 → {Path}", total, pathValue.c_str());
	}

	bool MeshletStats::Enabled()
	{
		return GCVarStatsMeshlet.Get() > 0 || GMicroPolyView.load(std::memory_order::relaxed) != 0;
	}

	MeshletStats::OverlayView MeshletStats::CurrentOverlayView() noexcept
	{
		return static_cast<OverlayView>(GMicroPolyView.load(std::memory_order::relaxed));
	}

	void MeshletStats::BeginFrame(const uint64_t frameIndex)
	{
		_frameIndex = frameIndex;
		// 可視リストの書き出し: 写したフレームから MaxFramesInFlight 後(GPU は完了済み)に書く。要求は 1 フレームだけ生きる。
		_dumpRequested = false;
		if (_dumpFrame != 0 && frameIndex >= (_dumpFrame - 1) + rhi::MaxFramesInFlight)
		{
			WriteVisibleDump();
			_dumpFrame = 0;
			_dumpSlotMask = 0;
			_dumpSnapshot.clear();
		}
		const uint32_t interval{ static_cast<uint32_t>((std::max)(GCVarStatsMeshlet.Get(), 0)) };
		const bool overlay{ GMicroPolyView.load(std::memory_order::relaxed) != 0 }; // stats.MicroPoly(直近の 1 フレームを表に出す)
		if (interval == 0)
		{
			_framesAccumulated = 0;
			_sums = {};
			_samples = {};
			if (!overlay)
			{
				_latest.validMask = 0;
				return;
			}
		}
		// このリングの位置は MaxFramesInFlight 前のフレームが書いた(BeginFrame は GPU の完了を待機済み)。今フレームの copy は
		// graph の実行(この後)なので読み出しと競合しない。
		const uint32_t ring{ static_cast<uint32_t>(frameIndex % rhi::MaxFramesInFlight) };
		if (_readback.IsValid() && frameIndex >= rhi::MaxFramesInFlight
			&& _writtenFrame[ring] == (frameIndex - rhi::MaxFramesInFlight) + 1)
		{
			const auto* values{ static_cast<const uint32_t*>(_device.GetMappedAddress(_readback)) };
			_latest.validMask = 0;
			for (uint32_t slot{ 0 }; slot < kSlotCount; ++slot)
			{
				if ((_writtenMask[ring] & (1u << slot)) == 0)
				{
					continue;
				}
				const uint32_t* v{ values + (ring * kSlotCount + slot) * kValuesPerSlot };
				std::copy(v, v + kValuesPerSlot, _latest.values[slot].begin());
				_latest.validMask |= 1u << slot;
				if (interval == 0)
				{
					continue; // stats.MicroPoly だけ(平均とログは stats.Meshlet のとき)
				}
				for (uint32_t i{ 0 }; i < kValuesPerSlot; ++i)
				{
					_sums[slot][i] += v[i];
				}
				++_samples[slot];
			}
			if (interval != 0)
			{
				++_framesAccumulated;
			}
		}
		_writtenMask[ring] = 0;
		_writtenFrame[ring] = frameIndex + 1;

		if (interval != 0 && _framesAccumulated >= interval)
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
				if (_sums[slot][28] != 0)
				{
					// 木の統計(MeshletCull.slang の kHierCounterNodeTests / InstancesVisible / RootsRevived / NodeVisits)。相 2 の行は相 1 + 相 2 の累計。
					ZEN_LOG(LogMeshletStats, Info,
						u8"[MeshletStatsHier] {Frames}f avg {Slot}: nodeVisits {NodeVisits} nodeTests {NodeTests} instancesVisible {InstancesVisible} rootsRevived {RootsRevived}",
						_samples[slot], kSlotNames[slot], avg(31), avg(28), avg(29), avg(30));
				}
				if (_sums[slot][23] != 0)
				{
					// 多材質クラスタ(Docs/Design/MeshletMultiMaterialClusters.md §5)。crossBuckets = 範囲の描画の分類(Masked / 両面)が
					// 2 種以上 = 複数のバケット(影は複数のビン)で起動されるクラスタ。
					ZEN_LOG(LogMeshletStats, Info,
						u8"[MeshletStatsMulti] {Frames}f avg {Slot}: multiMaterialClusters {Clusters} triangles {Triangles} ranges {Ranges} "
						u8"crossBuckets {CrossBuckets}",
						_samples[slot], kSlotNames[slot], avg(23), avg(24), avg(25), avg(26));
				}
				if (_sums[slot][2] != 0)
				{
					// SW 担当のレーンの埋まり方(SW ラスタの wave 詰めの見積もり。Docs/Design/RenderPipeline.md §2-1-l)。
					// lanes32 = Σ32·ceil(三角形/32)、hist = 三角形数の度数(16 刻み)、verts / vlanes32 = 頂点の同じ値。
					ZEN_LOG(LogMeshletStats, Info,
						u8"[MeshletStatsSw] {Frames}f avg {Slot}: clusters {Clusters} triangles {Triangles} lanes32 {Lanes32} "
						u8"hist {H0} {H1} {H2} {H3} {H4} {H5} {H6} {H7} verts {Verts} vlanes32 {VLanes32}",
						_samples[slot], kSlotNames[slot], avg(2), avg(3), avg(12), avg(13), avg(14), avg(15), avg(16), avg(17), avg(18),
						avg(19), avg(20), avg(21), avg(22));
				}
			}
			_framesAccumulated = 0;
			_sums = {};
			_samples = {};
			_dumpRequested = !GCVarStatsMeshletDump.Get().empty() && _dumpFrame == 0;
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
		base.dumpUav = kNoDumpUav;
		base.dumpCapacity = 0;

		// 可視リストの書き出し(主ビューの相 1 / 相 2 とカスケード。カスケードはカスケード間の重なりの計測用 = MeshletCookQuality.md §76)。
		const int32_t dumpPhase{ static_cast<int32_t>(slot) };
		const uint64_t dumpBytes{ 16 + static_cast<uint64_t>(cull.capacity) * 8 };
		RGBufferHandle dump{};
		if (_dumpRequested && dumpPhase >= 0)
		{
			if (!_dumpReadback[dumpPhase].IsValid() || _dumpReadbackBytes[dumpPhase] < dumpBytes)
			{
				if (_dumpReadback[dumpPhase].IsValid())
				{
					_device.DestroyBuffer(_dumpReadback[dumpPhase]);
				}
				_dumpReadback[dumpPhase] = _device.CreateBuffer({ .sizeInBytes = dumpBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"MeshletStatsDumpReadback" });
				_dumpReadbackBytes[dumpPhase] = dumpBytes;
			}
			_dumpCapacity[dumpPhase] = cull.capacity;
			_dumpSlotMask |= 1u << static_cast<uint32_t>(dumpPhase);
			if (_dumpFrame == 0)
			{
				// 写したときのメッシュレコード(共有の記録 = 資産)と、使用中のインスタンスの控え。
				_dumpFrame = _frameIndex + 1;
				_dumpSnapshot.clear();
				char buffer[512];
				for (uint32_t m{ 0 }; m < scene.MeshRecordCount(); ++m)
				{
					const StaticMeshRenderResource* const mesh{ scene.MeshRecordResource(m) };
					if (mesh == nullptr)
					{
						continue;
					}
					const Vector3f& lo{ mesh->BoundsMin() };
					const Vector3f& hi{ mesh->BoundsMax() };
					std::snprintf(buffer, sizeof(buffer), "M %u %u %u %zu %.9g %.9g %.9g %.9g %.9g %.9g\n", m, mesh->MeshletCount(),
						mesh->IsPaged() ? 1u : 0u, mesh->SubMeshes().size(), static_cast<double>(lo.GetX()), static_cast<double>(lo.GetY()),
						static_cast<double>(lo.GetZ()), static_cast<double>(hi.GetX()), static_cast<double>(hi.GetY()), static_cast<double>(hi.GetZ()));
					_dumpSnapshot += buffer;
				}
				for (uint32_t i{ 0 }; i < scene.InstanceCount(); ++i)
				{
					const MeshletInstanceGpu& record{ scene.InstanceRecordAt(i) };
					if (record.meshIndex == 0)
					{
						continue;
					}
					int32_t written{ std::snprintf(buffer, sizeof(buffer), "I %u %u", i, record.meshIndex) };
					for (uint32_t k{ 0 }; k < 16 && written > 0 && written < static_cast<int32_t>(sizeof(buffer)); ++k)
					{
						written += std::snprintf(buffer + written, sizeof(buffer) - static_cast<size_t>(written), " %.7g",
							static_cast<double>(record.model[k]));
					}
					_dumpSnapshot += buffer;
					_dumpSnapshot += '\n';
				}
			}
			rhi::BufferDesc dumpDesc{};
			dumpDesc.sizeInBytes = dumpBytes;
			dumpDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc;
			dumpDesc.memory = rhi::MemoryAccess::GpuOnly;
			dump = graph.CreateBuffer(u8"MeshletStatsDump", dumpDesc);
			base.dumpCapacity = cull.capacity;
		}

		struct ClearData
		{
			RGBufferWriteAccess stats{};
			RGBufferWriteAccess dump{};
		};
		graph.AddComputePass<ClearData>(u8"MeshletStatsClear",
			[&](ComputePassBuilder& builder, ClearData& data)
			{
				data.stats = builder.Write(stats, rhi::PipelineAccess::UavCompute);
				if (dump.IsValid())
				{
					data.dump = builder.Write(dump, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _clearPipeline, base](
				const RenderGraphRegistry& registry, const ClearData& data, rhi::CommandContext& ctx)
			{
				MeshletStatsConstants constants{ base };
				constants.statsUav = registry.GetUavIndex(data.stats);
				constants.dumpUav = data.dump.IsValid() ? registry.GetUavIndex(data.dump) : kNoDumpUav;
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
			RGBufferWriteAccess dump{};
		};
		graph.AddComputePass<CountData>(u8"MeshletStatsCount",
			[&](ComputePassBuilder& builder, CountData& data)
			{
				data.rangeArgs = builder.Read(rangeArgs, rhi::PipelineAccess::SrvCompute);
				data.visibleList = builder.Read(cull.visibleList, rhi::PipelineAccess::SrvCompute);
				data.counters = builder.Read(cull.counters, rhi::PipelineAccess::SrvCompute);
				data.stats = builder.ReadWrite(stats, rhi::PipelineAccess::UavCompute);
				if (dump.IsValid())
				{
					data.dump = builder.ReadWrite(dump, rhi::PipelineAccess::UavCompute);
				}
			},
			[device = &_device, pipeline = _countPipeline, base](
				const RenderGraphRegistry& registry, const CountData& data, rhi::CommandContext& ctx)
			{
				MeshletStatsConstants constants{ base };
				constants.rangeArgsSrv = registry.GetSrvIndex(data.rangeArgs);
				constants.visibleListSrv = registry.GetSrvIndex(data.visibleList);
				constants.countersSrv = registry.GetSrvIndex(data.counters);
				constants.statsUav = registry.GetUavIndex(data.stats);
				constants.dumpUav = data.dump.IsValid() ? registry.GetUavIndex(data.dump) : kNoDumpUav;
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				// 範囲の要素数の上限 = 容量(GPU で決まる要素数を超えたスレッドは何もしない。デバッグ専用なので起動数は気にしない)。
				DispatchTiled2D(ctx, (constants.visibleMeshletCapacity + 63u) / 64u);
			});

		struct CopyData
		{
			RGBufferReadAccess stats{};
			RGBufferReadAccess hierarchy{}; // 階層カリングの {葉の数, 仕事の数}(木の経路だけ)
			RGBufferReadAccess dump{};
		};
		graph.AddComputePass<CopyData>(u8"MeshletStatsReadback",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.stats = builder.Read(stats, rhi::PipelineAccess::CopySrc);
				if (cull.hierarchyCounters.IsValid())
				{
					data.hierarchy = builder.Read(cull.hierarchyCounters, rhi::PipelineAccess::CopySrc);
				}
				if (dump.IsValid())
				{
					data.dump = builder.Read(dump, rhi::PipelineAccess::CopySrc);
				}
				builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
			},
			[dumpReadback = dumpPhase >= 0 ? _dumpReadback[dumpPhase] : rhi::BufferHandle{}, dumpBytes,
				readback = _readback, offset = (static_cast<uint64_t>(ring) * kSlotCount + static_cast<uint32_t>(slot)) * kSlotBytes](
				const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
			{
				// [0..7] [10..27] は計数(MeshletStats.slang)。[8] [9] [28..31] は木のカウンタ(無ければ 0 のまま = 下で消す)。
				ctx.CopyBuffer(readback, offset, registry.GetBuffer(data.stats), 0, 8 * 4);
				ctx.CopyBuffer(readback, offset + 10 * 4, registry.GetBuffer(data.stats), 10 * 4, (28 - 10) * 4);
				if (data.hierarchy.IsValid())
				{
					ctx.CopyBuffer(readback, offset + 8 * 4, registry.GetBuffer(data.hierarchy), 0, 8);
					ctx.CopyBuffer(readback, offset + 28 * 4, registry.GetBuffer(data.hierarchy), 160, 4 * 4); // kHierCounterNodeTests .. NodeVisits
				}
				if (data.dump.IsValid())
				{
					ctx.CopyBuffer(dumpReadback, 0, registry.GetBuffer(data.dump), 0, dumpBytes);
				}
			});
		if (!cull.hierarchyCounters.IsValid())
		{
			// 木を使わないビューは [8] [9] を 0 にする(前のフレームの値が残らないよう CPU 側で消す。読むのは次の周回)。
			auto* values{ static_cast<uint32_t*>(_device.GetMappedAddress(_readback)) };
			uint32_t* v{ values + (static_cast<uint64_t>(ring) * kSlotCount + static_cast<uint32_t>(slot)) * kValuesPerSlot };
			v[8] = 0;
			v[9] = 0;
			v[28] = 0;
			v[29] = 0;
			v[30] = 0;
			v[31] = 0;
		}
	}
}
