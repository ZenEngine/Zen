#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <bit>
#include <cmath>

// パス定数(b2)の生成ミラー。
#include <Passes/RtSurfaceBakeDownsample.CsRtSurfaceBakeDownsample.g.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRtSurfaceBake, Info, All);

		using DownsampleConstants = generated::targets::windows_dx12::gDownsampleCB;

		static CVarInt GCVarRtSurfaceBake(u8"r.RtSurfaceBake", 1,
			u8"レイトレのヒット面をマテリアルごとに UV 空間へ焼く(0 = 焼かない = RT は解析の値。RtSurfaceBake.md)");
		static CVarInt GCVarRtSurfaceBakeResolution(u8"r.RtSurfaceBake.Resolution", 128,
			u8"焼く正方形の一辺(テクセル。2 の冪へ切り上げ・16〜1024)。変えると次の焼き直しで作り直す");
		static CVarInt GCVarRtSurfaceBakeMaxPerFrame(u8"r.RtSurfaceBake.MaxPerFrame", 8,
			u8"1 フレームに焼くマテリアルの上限(読み込み直後のまとめ焼きを分散する)");
		static CVarFloat GCVarRtSurfaceBakeTimeRefresh(u8"r.RtSurfaceBake.TimeRefreshSeconds", 0.5f,
			u8"Time を読むマテリアルを焼き直す周期(秒)。0 = 焼き直さない(最初に焼いた時刻の値のまま)");

		/** 長く要求されないエントリを解放するまでの Record の回数(レベルを離れた後の常駐を消す)。 */
		constexpr uint64_t kEvictAfterRecords{ 600 };

		/** 焼いたテクスチャを読む全シェーダの状態(RT の各パスは compute / pixel のどちらからも読む)。 */
		constexpr rhi::PipelineAccess kSteadyRead{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };

		/**
		* 焼く CS の定数(b2)。ZnShaders/Shading/MaterialSurfaceBake.slang の MaterialSurfaceBakeConstants と一致させる
		* (CS は cook 産でエンジンのビルドに生成ミラーが無いので手で合わせる)。
		*/
		struct SurfaceBakeConstants final
		{
			uint32_t materialBufferSrv;
			uint32_t paramOffset;
			uint32_t resolution;
			uint32_t baseUav;
			uint32_t emissiveUav;
			uint32_t roughMetalUav;
			float timeSeconds;
		};
		static_assert(sizeof(SurfaceBakeConstants) == 28);

		[[nodiscard]] uint32_t CurrentResolution() noexcept
		{
			const uint32_t requested{ static_cast<uint32_t>(std::clamp(GCVarRtSurfaceBakeResolution.Get(), 16, 1024)) };
			return std::bit_ceil(requested);
		}
	}

	RtSurfaceBakeCache::RtSurfaceBakeCache(rhi::Device& device, ShaderLibrary& shaders, MaterialSystem& materials)
		: _device{ device }
		, _materials{ materials }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.RtSurfaceBakeDownsample", "CsRtSurfaceBakeDownsample");
		desc.debugName = u8"RtSurfaceBakeDownsample";
		_downsamplePipeline = _device.CreateComputePipeline(desc);
	}

	RtSurfaceBakeCache::~RtSurfaceBakeCache()
	{
		for (auto& [offset, entry] : _entries)
		{
			DestroyTextures(entry);
		}
		if (_downsamplePipeline.IsValid())
		{
			_device.DestroyPipeline(_downsamplePipeline);
		}
	}

	const RtBakedSurface* RtSurfaceBakeCache::Request(const MeshMaterialBinding& binding, bool* const outPending)
	{
		if (!binding.rtSurfaceBakePipeline.IsValid() || GCVarRtSurfaceBake.Get() == 0)
		{
			return nullptr;
		}
		Entry& entry{ _entries[binding.paramOffset] };
		if (entry.pipeline != binding.rtSurfaceBakePipeline)
		{
			// 同じ位置に別のマテリアル(再結線・ブロックの再利用)= 焼き直すまで前の結果を見せない。
			entry.pipeline = binding.rtSurfaceBakePipeline;
			entry.baked = false;
		}
		entry.readsTime = (binding.rtSurfaceContextReads & kRtSurfaceReadTime) != 0;
		if (entry.lastRequestSerial != _requestSerial)
		{
			entry.lastRequestSerial = _requestSerial;
			_requested.push_back(binding.paramOffset);
		}
		if (!entry.baked && outPending != nullptr)
		{
			*outPending = true;
		}
		return entry.baked ? &entry.srvs : nullptr;
	}

	void RtSurfaceBakeCache::CaptureRequests(RequestSnapshot& out) const
	{
		out.enabled = GCVarRtSurfaceBake.Get() != 0;
		out.records.clear();
		out.records.reserve(_requested.size());
		for (const uint32_t offset : _requested)
		{
			const auto it{ _entries.find(offset) };
			if (it == _entries.end())
			{
				continue; // Request は必ずエントリを作る(ここへは来ない)
			}
			const Entry& entry{ it->second };
			out.records.push_back(RequestRecord{ .paramOffset = offset, .pipeline = entry.pipeline, .readsTime = entry.readsTime,
				.baked = entry.baked, .srvs = entry.baked ? entry.srvs : RtBakedSurface{} });
		}
	}

	bool RtSurfaceBakeCache::ReplayRequests(const RequestSnapshot& snapshot)
	{
		if (snapshot.enabled != (GCVarRtSurfaceBake.Get() != 0))
		{
			return false; // r.RtSurfaceBake を切り替えた = 表の焼いた面の有無が変わる
		}
		for (const RequestRecord& record : snapshot.records)
		{
			// Request(binding) と同じ記録(結線は収集のときと同じ = pipeline と Time の読みは記録の値)。
			Entry& entry{ _entries[record.paramOffset] };
			if (entry.pipeline != record.pipeline)
			{
				entry.pipeline = record.pipeline; // 焼き先を作れずに外した(Record)= Request と同じく試し直す
				entry.baked = false;
			}
			entry.readsTime = record.readsTime;
			if (entry.lastRequestSerial != _requestSerial)
			{
				entry.lastRequestSerial = _requestSerial;
				_requested.push_back(record.paramOffset);
			}
			if (entry.baked != record.baked)
			{
				return false; // 焼き上がった(または焼いた結果を失った)
			}
			if (entry.baked && (entry.srvs.baseSrv != record.srvs.baseSrv || entry.srvs.emissiveSrv != record.srvs.emissiveSrv
				|| entry.srvs.roughMetalSrv != record.srvs.roughMetalSrv))
			{
				return false; // 焼き先を作り直した(解像度の変更)
			}
		}
		return true;
	}

	void RtSurfaceBakeCache::Record(RenderGraph& graph)
	{
		const uint64_t graphId{ graph.Id() };
		if (graphId != _budgetGraph)
		{
			_budgetGraph = graphId;
			_bakedInBudgetGraph = 0;
		}
		_stats.bakedLastFrame = 0;
		_stats.pendingLastFrame = 0;
		_stats.staleLastFrame = 0;

		const uint32_t resolution{ CurrentResolution() };
		const uint32_t maxPerFrame{ static_cast<uint32_t>((std::max)(GCVarRtSurfaceBakeMaxPerFrame.Get(), 1)) };
		const float refresh{ GCVarRtSurfaceBakeTimeRefresh.Get() };
		const uint64_t flushed{ _materials.FlushedRevision() };

		// 優先: まだ焼いていない → ブロックが書き換わった → Time の周期。同じ段の中は要求順。
		const auto priorityOf = [&](const Entry& entry, const uint64_t revision) -> uint32_t
		{
			if (!entry.baked || entry.resolution != resolution)
			{
				return 0;
			}
			if (revision != entry.bakedRevision)
			{
				return 1;
			}
			if (entry.readsTime && refresh > 0.0f && std::abs(_timeSeconds - entry.bakedTimeSeconds) >= refresh)
			{
				return 2;
			}
			return 3; // 焼き直し不要
		};
		struct Candidate final
		{
			uint32_t paramOffset;
			uint32_t priority;
		};
		std::vector<Candidate> candidates;
		candidates.reserve(_requested.size());
		for (const uint32_t offset : _requested)
		{
			const auto it{ _entries.find(offset) };
			if (it == _entries.end() || !it->second.pipeline.IsValid())
			{
				continue;
			}
			const uint64_t revision{ _materials.BlockRevision(offset) };
			if (revision > flushed)
			{
				continue; // 書き換えがまだ GPU へ写っていない(次のフレームで焼く)
			}
			const uint32_t priority{ priorityOf(it->second, revision) };
			if (priority < 3)
			{
				candidates.push_back(Candidate{ offset, priority });
			}
		}
		std::stable_sort(candidates.begin(), candidates.end(),
			[](const Candidate& a, const Candidate& b) { return a.priority < b.priority; });

		for (const Candidate& candidate : candidates)
		{
			Entry& entry{ _entries[candidate.paramOffset] };
			if (entry.lastBakeGraph == graphId)
			{
				continue; // 同じ graph で 2 回焼かない(同じテクスチャを 1 つのグラフへ 2 回 import しない)
			}
			if (_bakedInBudgetGraph >= maxPerFrame)
			{
				++_stats.pendingLastFrame;
				continue;
			}
			if (entry.resolution != resolution)
			{
				DestroyTextures(entry);
				CreateTextures(entry, resolution);
				if (!entry.base.IsValid() || !entry.emissive.IsValid() || !entry.roughMetal.IsValid())
				{
					ZEN_LOG(LogRtSurfaceBake, Warning,
						u8"[RtSurfaceBake] 焼き先のテクスチャを作れませんでした(paramOffset={Offset})。RT は解析の値で描きます",
						candidate.paramOffset);
					DestroyTextures(entry);
					entry.pipeline = rhi::PipelineHandle{}; // 再試行しない(作り直しは再結線で pipeline が入り直したとき)
					continue;
				}
			}
			RecordBake(graph, candidate.paramOffset, entry);
			entry.bakedRevision = _materials.BlockRevision(candidate.paramOffset);
			entry.bakedTimeSeconds = _timeSeconds;
			entry.lastBakeGraph = graphId;
			entry.baked = true;
			++entry.bakeCount;
			++_bakedInBudgetGraph;
			++_stats.bakedLastFrame;
			++_stats.totalBakes;
		}
		// 焼いた結果がブロックの今の版より古いまま残った要求(上限で次へ回した・書き換えがまだ GPU へ写っていない)。このフレームの
		// RT はその面を古い焼きで描く(未焼きの面は Request の outPending が数える。ここは焼いたことのある面だけ)。
		for (const uint32_t offset : _requested)
		{
			const auto it{ _entries.find(offset) };
			if (it != _entries.end() && it->second.pipeline.IsValid() && it->second.baked
				&& it->second.bakedRevision != _materials.BlockRevision(offset))
			{
				++_stats.staleLastFrame;
			}
		}
		_requested.clear();
		AdvanceSerialAndEvict();
	}

	void RtSurfaceBakeCache::AdvanceWithoutRequests()
	{
		// 要求が 0 件の Record と同じ(焼くものが無い = パスは積まない)。前のフレームの要求が残っていれば捨てる。
		_requested.clear();
		_stats.bakedLastFrame = 0;
		_stats.pendingLastFrame = 0;
		_stats.staleLastFrame = 0;
		AdvanceSerialAndEvict();
	}

	void RtSurfaceBakeCache::AdvanceSerialAndEvict()
	{
		// 長く要求されないものを解放する(テクスチャの破棄は GPU の完了まで RHI が遅らせる)。
		++_requestSerial;
		for (auto it{ _entries.begin() }; it != _entries.end();)
		{
			if (_requestSerial - it->second.lastRequestSerial > kEvictAfterRecords)
			{
				DestroyTextures(it->second);
				it = _entries.erase(it);
				continue;
			}
			++it;
		}
		_stats.entryCount = 0;
		for (const auto& [offset, entry] : _entries)
		{
			_stats.entryCount += entry.base.IsValid() ? 1u : 0u;
		}
	}

	uint32_t RtSurfaceBakeCache::BakeCount(const uint32_t paramOffset) const noexcept
	{
		const auto it{ _entries.find(paramOffset) };
		return it != _entries.end() ? it->second.bakeCount : 0;
	}

	RtSurfaceBakeCache::Textures RtSurfaceBakeCache::TexturesOf(const uint32_t paramOffset) const noexcept
	{
		const auto it{ _entries.find(paramOffset) };
		if (it == _entries.end() || !it->second.baked)
		{
			return Textures{};
		}
		return Textures{ it->second.base, it->second.emissive, it->second.roughMetal, it->second.resolution };
	}

	void RtSurfaceBakeCache::CreateTextures(Entry& entry, const uint32_t resolution)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = resolution;
		desc.height = resolution;
		desc.numMipLevels = static_cast<uint8_t>(std::bit_width(resolution)); // 1×1 まで
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.debugName = u8"RtSurfaceBakeBase";
		entry.base = _device.CreateTexture(desc);
		desc.format = rhi::TextureFormat::R16G16B16A16_Float;
		desc.debugName = u8"RtSurfaceBakeEmissive";
		entry.emissive = _device.CreateTexture(desc);
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.debugName = u8"RtSurfaceBakeRoughMetal";
		entry.roughMetal = _device.CreateTexture(desc);
		entry.resolution = resolution;
		entry.baked = false;
		entry.written = false;
		if (entry.base.IsValid() && entry.emissive.IsValid() && entry.roughMetal.IsValid())
		{
			entry.srvs.baseSrv = _device.GetSrvIndex(entry.base);
			entry.srvs.emissiveSrv = _device.GetSrvIndex(entry.emissive);
			entry.srvs.roughMetalSrv = _device.GetSrvIndex(entry.roughMetal);
		}
	}

	void RtSurfaceBakeCache::DestroyTextures(Entry& entry)
	{
		if (entry.base.IsValid()) { _device.DestroyTexture(entry.base); }
		if (entry.emissive.IsValid()) { _device.DestroyTexture(entry.emissive); }
		if (entry.roughMetal.IsValid()) { _device.DestroyTexture(entry.roughMetal); }
		entry.base = {};
		entry.emissive = {};
		entry.roughMetal = {};
		entry.srvs = RtBakedSurface{};
		entry.resolution = 0;
		entry.baked = false;
	}

	void RtSurfaceBakeCache::RecordBake(RenderGraph& graph, const uint32_t paramOffset, Entry& entry)
	{
		// 一度も書いていないテクスチャは Undefined から。以降は全シェーダの読みの状態で置いておく。
		const rhi::PipelineAccess current{ entry.written ? kSteadyRead : rhi::PipelineAccess::Undefined };
		entry.written = true;
		const RGTextureHandle base{ graph.ImportTexture(u8"RtSurfaceBakeBase", entry.base,
			_device.GetTextureDesc(entry.base), current, kSteadyRead) };
		const RGTextureHandle emissive{ graph.ImportTexture(u8"RtSurfaceBakeEmissive", entry.emissive,
			_device.GetTextureDesc(entry.emissive), current, kSteadyRead) };
		const RGTextureHandle roughMetal{ graph.ImportTexture(u8"RtSurfaceBakeRoughMetal", entry.roughMetal,
			_device.GetTextureDesc(entry.roughMetal), current, kSteadyRead) };
		const MaterialBufferRef materials{ _materials.GraphRef(graph) };
		rhi::Device* const device{ &_device };

		// ---- mip 0: マテリアルの CS(中立の文脈で evalSurface)。 ----
		struct BakeData final
		{
			uint32_t materialSrv{ 0xFFFFFFFFu };
			RGTextureUAV base{};
			RGTextureUAV emissive{};
			RGTextureUAV roughMetal{};
		};
		SurfaceBakeConstants constants{};
		constants.paramOffset = paramOffset;
		constants.resolution = entry.resolution;
		constants.timeSeconds = _timeSeconds;
		(void)graph.AddComputePass<BakeData>(u8"RtSurfaceBake",
			[&](ComputePassBuilder& builder, BakeData& data)
			{
				data.materialSrv = DeclareMaterialBufferRead(builder, materials);
				data.base = builder.Write(graph.CreateUAV(base), rhi::PipelineAccess::UavCompute);
				data.emissive = builder.Write(graph.CreateUAV(emissive), rhi::PipelineAccess::UavCompute);
				data.roughMetal = builder.Write(graph.CreateUAV(roughMetal), rhi::PipelineAccess::UavCompute);
			},
			[device, pipeline = entry.pipeline, constants](
				const RenderGraphRegistry& registry, const BakeData& data, rhi::CommandContext& ctx) mutable
			{
				constants.materialBufferSrv = data.materialSrv;
				constants.baseUav = registry.GetUavIndex(data.base);
				constants.emissiveUav = registry.GetUavIndex(data.emissive);
				constants.roughMetalUav = registry.GetUavIndex(data.roughMetal);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				const uint32_t groups{ (constants.resolution + 7u) / 8u };
				ctx.Dispatch(groups, groups, 1);
			});

		// ---- mip 1..: 2×2 平均で 1 段ずつ(3 枚を同じ dispatch で)。 ----
		struct DownsampleData final
		{
			RGTextureSRV baseSrc{};
			RGTextureSRV emissiveSrc{};
			RGTextureSRV roughMetalSrc{};
			RGTextureUAV base{};
			RGTextureUAV emissive{};
			RGTextureUAV roughMetal{};
		};
		const uint16_t mipCount{ static_cast<uint16_t>(std::bit_width(entry.resolution)) };
		for (uint16_t mip{ 1 }; mip < mipCount; ++mip)
		{
			const uint32_t size{ (std::max)(entry.resolution >> mip, 1u) };
			(void)graph.AddComputePass<DownsampleData>(u8"RtSurfaceBakeDownsample",
				[&](ComputePassBuilder& builder, DownsampleData& data)
				{
					const RGTextureSubresourceRange source{ RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip - 1)) };
					const RGTextureSubresourceRange target{ RGTextureSubresourceRange::Mip(mip) };
					data.baseSrc = builder.Read(graph.CreateSRV(base, source), rhi::PipelineAccess::SrvCompute);
					data.emissiveSrc = builder.Read(graph.CreateSRV(emissive, source), rhi::PipelineAccess::SrvCompute);
					data.roughMetalSrc = builder.Read(graph.CreateSRV(roughMetal, source), rhi::PipelineAccess::SrvCompute);
					data.base = builder.Write(graph.CreateUAV(base, target), rhi::PipelineAccess::UavCompute);
					data.emissive = builder.Write(graph.CreateUAV(emissive, target), rhi::PipelineAccess::UavCompute);
					data.roughMetal = builder.Write(graph.CreateUAV(roughMetal, target), rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline = _downsamplePipeline, size](
					const RenderGraphRegistry& registry, const DownsampleData& data, rhi::CommandContext& ctx)
				{
					DownsampleConstants down{};
					down.baseSrv = registry.GetSrvIndex(data.baseSrc);
					down.emissiveSrv = registry.GetSrvIndex(data.emissiveSrc);
					down.roughMetalSrv = registry.GetSrvIndex(data.roughMetalSrc);
					down.baseUav = registry.GetUavIndex(data.base);
					down.emissiveUav = registry.GetUavIndex(data.emissive);
					down.roughMetalUav = registry.GetUavIndex(data.roughMetal);
					down.size = size;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, down);
					const uint32_t groups{ (size + 7u) / 8u };
					ctx.Dispatch(groups, groups, 1);
				});
		}
	}
}
