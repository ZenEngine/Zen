#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/Pipeline/SceneTextures.h> // kGBufferDepthFormat
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>

#include "../Translucency/TranslucentPass.h"
#include "../Translucency/TranslucentSortKey.h"

#include <Passes/EffectSimulation.CsEffectSpawn.g.h>
#include <Passes/EffectLighting.CsEffectLightParticles.g.h> // gEffectLightingCB(粒ごとの照明)
#include "../Translucency/TranslucentPass.h" // TranslucentLightingInputs / 照明資源の宣言と充填
#include <Passes/EffectSprite.VsEffectSprite.g.h>
#include <Passes/WaterDisplacement.VsWaterDisplacement.g.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderer/MaterialSystem.h> // BufferSrvIndex(粒をマテリアルで描くときの b0)
#include <ZnRenderer/StaticMeshRenderResource.h> // Mesh Renderer のメッシュ

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		using EffectConstants = generated::targets::windows_dx12::gEffectCB;
		using SpritePushConstants = generated::targets::windows_dx12::EffectSpritePushConstantsCB;

		// EffectSimulation.slang の骨格と一致させる定数。
		constexpr uint32_t kGroupSize{ 64 };
		constexpr uint32_t kArgsWords{ 52 }; // 4 語 × 4 + Mesh Renderer の indexed draw 8 語 × 4 枠 + Ribbon の draw 4 語
		constexpr uint64_t kArgsRibbonDrawOffset{ 48ull * 4ull };
		constexpr uint32_t kRendererKindRibbon{ 2 };
		constexpr uint64_t kRibbonHeaderBytes{ 16 };
		constexpr uint64_t kRibbonEntryBytes{ 16 };
		// 奥行きソート(EffectSimulation.slang EFFECT_SORT_*)。uint2(鍵, 表示番号)× 2 の冪(≥ ブロック)。
		constexpr uint32_t kSortBlock{ 2048 };
		constexpr uint32_t kSortKeysGroup{ 256 };
		[[nodiscard]] uint32_t SortCount(const uint32_t capacity)
		{
			uint32_t n{ kSortBlock };
			while (n < capacity)
			{
				n <<= 1u;
			}
			return n;
		}
		constexpr uint64_t kArgsUpdateOffset{ 0 };
		constexpr uint64_t kArgsInitOffset{ 4 * 4 };
		constexpr uint64_t kArgsEvaluateOffset{ 8 * 4 };
		constexpr uint64_t kArgsDrawOffset{ 12 * 4 };
		constexpr uint32_t kMaxMeshDraws{ 4 };
		[[nodiscard]] constexpr uint64_t ArgsMeshDrawOffset(const uint32_t slot) { return (16ull + slot * 8ull) * 4ull; }
		constexpr uint32_t kRendererKindMesh{ 1 };
		constexpr uint32_t kRendererKindWaterDisplacement{ 3 };
		using WaterDisplacementConstants = generated::targets::windows_dx12::gWaterDisplacementCB;
		constexpr uint32_t kNoTexture{ 0xFFFFFFFFu };

		// 描画(半透明パス)が読む状態。シミュレーションの最後にこの状態へ揃え、グラフ終端の状態にもする。
		constexpr rhi::PipelineAccess kArgsDrawAccess{ rhi::PipelineAccess::IndirectArgs };
		constexpr rhi::PipelineAccess kDisplayDrawAccess{ rhi::PipelineAccess::SrvNonPixel };
		constexpr rhi::PipelineAccess kSimulationAccess{ rhi::PipelineAccess::UavCompute };

		constexpr float kVelocityStretch{ 0.03f }; // 速度方向の伸び(秒)

		// 再現性のための固定 dt(effect.simulate が使う)。0 = view 時刻の差(0..0.1 秒に丸め)。
		CVarFloat GCVarEffectFixedDeltaTime(u8"r.Effect.FixedDeltaTime", 0.0f,
			u8"エフェクトのシミュレーションの dt を固定する(秒)。0 = view 時刻の差");

		CVarInt GCVarEffectSoftFade(u8"r.Effect.SoftFade", 1, u8"エフェクトのソフトフェード: 0=Off 1=On(A/B 用)");

		constexpr uint32_t kStatsListHeaderBytes{ 64 * 4 };
		constexpr uint32_t kStatsChannelHeaderBytes{ 16 };
		constexpr uint32_t kListHeaderWords{ 64 };                        // EffectSimulation.slang EFFECT_LIST_HEADER_WORDS
		constexpr uint64_t kSnapshotMaxBytes{ 256ull * 1024ull * 1024ull }; // これを超える Effect は読み戻さない

		[[nodiscard]] uint32_t Align16(uint32_t value) { return (value + 15u) & ~15u; }

		[[nodiscard]] uint32_t GroupCount(uint32_t threads) { return (threads + kGroupSize - 1) / kGroupSize; }

		/** 参照から展開した Part の seed(インスタンスの seed に参照の salt を混ぜる。salt 0 = 直接の Part はそのまま)。 */
		[[nodiscard]] uint32_t PartSeed(const uint32_t seed, const uint32_t salt)
		{
			if (salt == 0)
			{
				return seed;
			}
			uint32_t h{ seed ^ (salt + 0x9E3779B9u + (seed << 6) + (seed >> 2)) };
			h ^= h >> 16;
			h *= 0x7FEB352Du;
			h ^= h >> 15;
			return h != 0 ? h : 1u;
		}

		[[nodiscard]] rhi::BufferHandle CreateRawBuffer(rhi::Device& device, uint64_t bytes, rhi::BufferUsage usage, const char8_t* name)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = (std::max<uint64_t>)(bytes, 16);
			desc.usage = usage;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = name;
			return device.CreateBuffer(desc);
		}
	}

	/** Part 1 つの GPU 実体。 */
	struct EffectPartGpu final
	{
		EffectPartDesc layout{}; // Span は空にして保持する(寸法と表示 SoA の配置だけ)
		rhi::BufferHandle particles{};
		rhi::BufferHandle display{};
		rhi::BufferHandle lists{};
		rhi::BufferHandle args{};
		rhi::BufferHandle params{};
		rhi::BufferHandle ribbon{}; // Ribbon Renderer の並び(Part に Ribbon があるときだけ)
		rhi::BufferHandle sort{};   // 奥行きソート(Part に奥行きソートの Renderer があるときだけ)
		uint32_t sortCount{ 0 };
		uint32_t sortSrv{ rhi::InvalidBindlessIndex };
		rhi::PipelineAccess sortAccess{ rhi::PipelineAccess::Undefined };
		uint32_t paramsSrv{ rhi::InvalidBindlessIndex };
		uint32_t displaySrv{ rhi::InvalidBindlessIndex };
		uint32_t ribbonSrv{ rhi::InvalidBindlessIndex };
		rhi::PipelineAccess ribbonAccess{ rhi::PipelineAccess::Undefined };
		rhi::PipelineHandle update{};
		rhi::PipelineHandle init{};
		rhi::PipelineHandle evaluate{};
		// グラフをまたいだ状態追跡(import 時の current = 前グラフの final)。
		rhi::PipelineAccess particlesAccess{ rhi::PipelineAccess::Undefined };
		rhi::PipelineAccess displayAccess{ rhi::PipelineAccess::Undefined };
		rhi::PipelineAccess listsAccess{ rhi::PipelineAccess::Undefined };
		rhi::PipelineAccess argsAccess{ rhi::PipelineAccess::Undefined };
	};

	struct EffectEntry final
	{
		std::vector<EffectPartGpu> parts{};
		std::vector<EffectRendererDesc> renderers{}; // 並び = 描画順(part は範囲内のものだけ持つ)
		rhi::BufferHandle inputs{};
		uint32_t inputsSrv{ rhi::InvalidBindlessIndex };
		uint32_t inputBlockBytes{ 16 };
		EffectInstanceState state{};
		Matrix44f prevLocalToWorld{ Matrix44f::Identity };
		Vector3f boundsMin{};
		Vector3f boundsMax{};
		float time{ 0.0f };
		uint32_t step{ 0 };      // シミュレーションした回数(alive 列の parity = step & 1)
		bool needsReset{ true }; // 次のシミュレーションでリストを初期化する
		bool hasPrev{ false };
		bool simulated{ false }; // 1 回以上シミュレーション済み(引数バッファが有効)
		uint64_t serial{ 0 };    // 統計の識別(Acquire 順)

		// 統計の読み戻し(リング = MaxFramesInFlight スロット。スロット内: Part ごとに [list ヘッダ 256B + 位置 capacity×12B] + Channel ヘッダ)
		struct StatsSlot final
		{
			bool armed{ false };
			uint64_t frameIndex{ 0 };
			uint32_t step{ 0 };
			float time{ 0.0f };
		};
		rhi::BufferHandle statsReadback{};
		uint32_t statsSlotBytes{ 0 };
		std::vector<uint32_t> statsPartOffsets{};
		uint32_t statsChannelOffset{ 0 };
		StatsSlot statsSlots[rhi::MaxFramesInFlight]{};
		EffectStats latestStats{};
		bool hasLatestStats{ false };

		// スナップショット(属性スプレッドシート)。読み戻しバッファ内: Part ごとに [リスト][保存属性][表示](各 16B 境界)。
		struct SnapshotPartRange final
		{
			uint64_t lists{ 0 };
			uint64_t listBytes{ 0 };
			uint64_t particles{ 0 };
			uint64_t particleBytes{ 0 };
			uint64_t display{ 0 };
			uint64_t displayBytes{ 0 };
			uint64_t sort{ 0 };
			uint64_t sortBytes{ 0 }; // 0 = Part が並べていない
		};
		struct SnapshotSlot final
		{
			bool armed{ false };
			uint64_t frameIndex{ 0 };
			uint32_t step{ 0 };
			float time{ 0.0f };
			uint32_t aliveParity{ 0 }; // 読み戻した時点の alive 列(表示の並び = この列の並び)
		};
		rhi::BufferHandle snapshotReadback{};
		std::vector<SnapshotPartRange> snapshotParts{};
		SnapshotSlot snapshotSlot{};
		EffectSnapshot latestSnapshot{};
		bool hasSnapshot{ false };
		// Channel(全 Channel × 二重バッファ。Effect の全 Part が共有する。EffectSystem.md §4)
		rhi::BufferHandle channels{};
		rhi::PipelineAccess channelsAccess{ rhi::PipelineAccess::Undefined };
		uint32_t channelCount{ 0 };
		uint32_t channelCapacity{ 0 };
		uint32_t maxGeneration{ 4 };
	};

	EffectFeature::EffectFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _uploads{ uploads }
		, _psoCache{ psoCache }
	{
		auto makeCompute = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.EffectSimulation", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_resetPipeline = makeCompute("CsEffectReset", u8"EffectResetPipeline");
		_spawnPipeline = makeCompute("CsEffectSpawn", u8"EffectSpawnPipeline");
		_finalizePipeline = makeCompute("CsEffectFinalize", u8"EffectFinalizePipeline");
		_channelBeginPipeline = makeCompute("CsEffectChannelBegin", u8"EffectChannelBeginPipeline");
		_ribbonSortPipeline = makeCompute("CsEffectRibbonSort", u8"EffectRibbonSortPipeline");
		_sortKeysPipeline = makeCompute("CsEffectSortKeys", u8"EffectSortKeysPipeline");
		_sortLocalPipeline = makeCompute("CsEffectSortLocal", u8"EffectSortLocalPipeline");
		_sortGlobalPipeline = makeCompute("CsEffectSortGlobal", u8"EffectSortGlobalPipeline");
		{
			rhi::ComputePipelineDesc lightDesc{};
			lightDesc.computeShader = shaders.GetBytecode("Passes.EffectLighting", "CsEffectLightParticles");
			lightDesc.debugName = u8"EffectLightParticlesPipeline";
			_lightPipeline = psoCache.GetOrCreate(lightDesc);
		}

		// 半透明パス(SceneColorHdr + read-only reverse-Z 深度)と同じ構成。premultiplied(TranslucencyPass.md §8)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.EffectSprite", "VsEffectSprite");
		desc.pixelShader = shaders.GetBytecode("Passes.EffectSprite", "PsEffectSprite");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = true;
		desc.depthStencil.depthWriteEnable = false;
		desc.depthStencil.depthCompareOp = rhi::CompareOp::GreaterEqual;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = kSceneColorHdrFormat;
		desc.depthFormat = kGBufferDepthFormat;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::Zero;
		desc.blend[0].dstAlpha = rhi::BlendFactor::One;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"EffectSpritePipeline";
		_spritePipeline = psoCache.GetOrCreate(desc);

		// 組み込みの Mesh Renderer(同じステートで cull Back。頂点はメッシュの頂点 pull)。
		desc.vertexShader = shaders.GetBytecode("Passes.EffectMesh", "VsEffectMesh");
		desc.pixelShader = shaders.GetBytecode("Passes.EffectMesh", "PsEffectMesh");
		desc.raster.cullMode = rhi::CullMode::Back;
		desc.debugName = u8"EffectMeshPipeline";
		_meshPipeline = psoCache.GetOrCreate(desc);

		// 組み込みの Ribbon Renderer(板はカメラを向く = cull None)。
		desc.vertexShader = shaders.GetBytecode("Passes.EffectRibbon", "VsEffectRibbon");
		desc.pixelShader = shaders.GetBytecode("Passes.EffectRibbon", "PsEffectRibbon");
		desc.raster.cullMode = rhi::CullMode::None;
		desc.debugName = u8"EffectRibbonPipeline";
		_ribbonPipeline = psoCache.GetOrCreate(desc);

		// 水面変位パーティクル(River.md §11): R16G16F(高さ・泡)へ加算。深度なし・両面。
		{
			rhi::GraphicsPipelineDesc waterDesc{};
			waterDesc.vertexShader = shaders.GetBytecode("Passes.WaterDisplacement", "VsWaterDisplacement");
			waterDesc.pixelShader = shaders.GetBytecode("Passes.WaterDisplacement", "PsWaterDisplacement");
			waterDesc.topology = rhi::PrimitiveTopology::TriangleList;
			waterDesc.raster.cullMode = rhi::CullMode::None;
			waterDesc.depthStencil.depthTestEnable = false;
			waterDesc.depthStencil.depthWriteEnable = false;
			waterDesc.numColorTargets = 1;
			waterDesc.colorFormats[0] = rhi::TextureFormat::R16G16_Float;
			waterDesc.blend[0].blendEnable = true;
			waterDesc.blend[0].srcColor = rhi::BlendFactor::One;
			waterDesc.blend[0].dstColor = rhi::BlendFactor::One;
			waterDesc.blend[0].colorOp = rhi::BlendOp::Add;
			waterDesc.blend[0].srcAlpha = rhi::BlendFactor::One;
			waterDesc.blend[0].dstAlpha = rhi::BlendFactor::One;
			waterDesc.blend[0].alphaOp = rhi::BlendOp::Add;
			waterDesc.debugName = u8"EffectWaterDisplacementPipeline";
			_waterDisplacementPipeline = psoCache.GetOrCreate(waterDesc);
		}
	}

	EffectFeature::~EffectFeature()
	{
		for (std::unique_ptr<EffectEntry>& entry : _entries)
		{
			if (entry)
			{
				DestroyGpu(*entry);
			}
		}
	}

	void EffectFeature::CreateGpu(EffectEntry& entry, const EffectDesc& desc)
	{
		entry.inputBlockBytes = (std::max<uint32_t>)(desc.inputBlockBytes, 16);
		entry.boundsMin = desc.boundsMin;
		entry.boundsMax = desc.boundsMax;
		entry.inputs = CreateRawBuffer(_device, entry.inputBlockBytes,
			rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, u8"EffectInputs");
		entry.inputsSrv = _device.GetSrvIndex(entry.inputs);
		std::vector<std::byte> inputs(entry.inputBlockBytes, std::byte{ 0 });
		std::memcpy(inputs.data(), desc.inputDefaults.data(), (std::min<size_t>)(desc.inputDefaults.size(), inputs.size()));
		_uploads.UploadBuffer(entry.inputs, 0, Span<const std::byte>{ inputs.data(), inputs.size() });

		constexpr rhi::BufferUsage kRw{ rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource };
		entry.channelCount = desc.channelCount;
		entry.channelCapacity = desc.channelCapacity;
		entry.maxGeneration = desc.maxGeneration;
		entry.channelsAccess = rhi::PipelineAccess::Undefined;
		if (desc.channelCount > 0 && desc.channelCapacity > 0)
		{
			// Channel c の領域 parity = (c × 2 + parity) × (16B ヘッダ + 容量 × 64B)(EffectModule.slang zfxChannelRegion)。
			const uint64_t regionBytes{ 16ull + static_cast<uint64_t>(desc.channelCapacity) * 64ull };
			entry.channels = CreateRawBuffer(_device, regionBytes * 2ull * desc.channelCount, kRw | rhi::BufferUsage::CopySrc,
				u8"EffectChannels");
		}
		// Ribbon Renderer のある Part は並びのバッファを持つ。
		std::vector<uint8_t> ribbonParts(desc.parts.size(), 0);
		std::vector<uint8_t> sortParts(desc.parts.size(), 0);
		for (const EffectRendererDesc& renderer : desc.renderers)
		{
			if (renderer.part >= ribbonParts.size())
			{
				continue;
			}
			if (renderer.kind == kRendererKindRibbon)
			{
				ribbonParts[renderer.part] = 1;
			}
			else if (renderer.sortByDepth != 0)
			{
				sortParts[renderer.part] = 1; // Sprite / Mesh の粒を遠い順に(Ribbon は帯の順)
			}
		}
		entry.parts.clear();
		entry.parts.reserve(desc.parts.size());
		for (size_t partIndex = 0; partIndex < desc.parts.size(); ++partIndex)
		{
			const EffectPartDesc& partDesc{ desc.parts[partIndex] };
			EffectPartGpu part{};
			part.layout = partDesc;
			part.layout.params = {};
			part.layout.updateKernel = {};
			part.layout.initKernel = {};
			part.layout.evaluateKernel = {};

			part.particles = CreateRawBuffer(_device, partDesc.particleBufferBytes, kRw | rhi::BufferUsage::CopySrc, u8"EffectParticles");
			part.display = CreateRawBuffer(_device, partDesc.displayBufferBytes, kRw | rhi::BufferUsage::CopySrc, u8"EffectDisplay");
			part.displaySrv = _device.GetSrvIndex(part.display);
			part.lists = CreateRawBuffer(_device, partDesc.listBufferBytes, kRw | rhi::BufferUsage::CopySrc, u8"EffectLists");
			part.args = CreateRawBuffer(_device, kArgsWords * 4, kRw | rhi::BufferUsage::Indirect, u8"EffectArgs");
			part.params = CreateRawBuffer(_device, partDesc.params.size(),
				rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst, u8"EffectParams");
			part.paramsSrv = _device.GetSrvIndex(part.params);
			_uploads.UploadBuffer(part.params, 0, partDesc.params);
			if (sortParts[partIndex] != 0)
			{
				part.sortCount = SortCount(partDesc.capacity);
				part.sort = CreateRawBuffer(_device, static_cast<uint64_t>(part.sortCount) * 8ull, kRw | rhi::BufferUsage::CopySrc, u8"EffectSort");
				part.sortSrv = _device.GetSrvIndex(part.sort);
			}
			if (ribbonParts[partIndex] != 0)
			{
				part.ribbon = CreateRawBuffer(_device, kRibbonHeaderBytes + static_cast<uint64_t>(partDesc.capacity) * kRibbonEntryBytes, kRw, u8"EffectRibbon");
				part.ribbonSrv = _device.GetSrvIndex(part.ribbon);
			}

			auto makeCompute = [&](Span<const std::byte> bytes, const char8_t* name)
			{
				rhi::ComputePipelineDesc pipelineDesc{};
				pipelineDesc.computeShader = bytes;
				pipelineDesc.debugName = name;
				return _psoCache.GetOrCreate(pipelineDesc); // 内容ハッシュで共有(同じカーネルの Effect は 1 PSO)
			};
			part.update = makeCompute(partDesc.updateKernel, u8"EffectUpdatePipeline");
			part.init = makeCompute(partDesc.initKernel, u8"EffectInitPipeline");
			part.evaluate = makeCompute(partDesc.evaluateKernel, u8"EffectEvaluatePipeline");
			entry.parts.push_back(part);
		}
		entry.renderers.clear();
		entry.renderers.reserve(desc.renderers.size());
		for (const EffectRendererDesc& renderer : desc.renderers)
		{
			if (renderer.part < entry.parts.size())
			{
				entry.renderers.push_back(renderer);
			}
		}
		// 統計スロットの配置(読み戻しバッファは統計が有効になったときに作る)。
		entry.statsPartOffsets.clear();
		uint32_t statsBytes{ 0 };
		for (const EffectPartGpu& part : entry.parts)
		{
			entry.statsPartOffsets.push_back(statsBytes);
			statsBytes += kStatsListHeaderBytes + Align16(part.layout.capacity * 12u);
		}
		entry.statsChannelOffset = statsBytes;
		statsBytes += entry.channelCount * kStatsChannelHeaderBytes;
		entry.statsSlotBytes = Align16((std::max)(statsBytes, 16u));
		for (EffectEntry::StatsSlot& slot : entry.statsSlots)
		{
			slot = {};
		}
		entry.hasLatestStats = false;
		entry.snapshotParts.clear();
		entry.snapshotSlot = {};
		entry.hasSnapshot = false;

		entry.needsReset = true;
		entry.simulated = false;
		entry.time = 0.0f;
		entry.step = 0;
		entry.hasPrev = false;
	}

	void EffectFeature::DestroyGpu(EffectEntry& entry)
	{
		auto destroy = [&](rhi::BufferHandle& buffer)
		{
			if (buffer.IsValid())
			{
				_uploads.CancelPendingBuffer(buffer);
				_device.DestroyBuffer(buffer); // デバイスが GPU 完了まで遅延破棄する
				buffer = {};
			}
		};
		for (EffectPartGpu& part : entry.parts)
		{
			destroy(part.particles);
			destroy(part.display);
			destroy(part.lists);
			destroy(part.args);
			destroy(part.params);
			destroy(part.ribbon);
			destroy(part.sort);
		}
		entry.parts.clear();
		entry.renderers.clear();
		destroy(entry.inputs);
		destroy(entry.channels);
		if (entry.statsReadback.IsValid())
		{
			_device.DestroyBuffer(entry.statsReadback);
			entry.statsReadback = {};
		}
		if (entry.snapshotReadback.IsValid())
		{
			_device.DestroyBuffer(entry.snapshotReadback);
			entry.snapshotReadback = {};
		}
	}

	bool EffectFeature::EnsureSnapshotBuffer(EffectEntry& entry)
	{
		if (entry.snapshotReadback.IsValid())
		{
			return true;
		}
		entry.snapshotParts.clear();
		uint64_t bytes{ 0 };
		auto place = [&](const rhi::BufferHandle buffer, uint64_t& offset, uint64_t& size)
		{
			offset = bytes;
			size = _device.GetBufferDesc(buffer).sizeInBytes;
			bytes = (bytes + size + 15ull) & ~15ull;
		};
		for (const EffectPartGpu& part : entry.parts)
		{
			EffectEntry::SnapshotPartRange range{};
			place(part.lists, range.lists, range.listBytes);
			place(part.particles, range.particles, range.particleBytes);
			place(part.display, range.display, range.displayBytes);
			if (part.sort.IsValid())
			{
				place(part.sort, range.sort, range.sortBytes);
			}
			entry.snapshotParts.push_back(range);
		}
		if (bytes == 0 || bytes > kSnapshotMaxBytes)
		{
			entry.snapshotParts.clear();
			return false;
		}
		rhi::BufferDesc desc{};
		desc.sizeInBytes = bytes;
		desc.usage = rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::Readback;
		desc.debugName = u8"EffectSnapshotReadback";
		entry.snapshotReadback = _device.CreateBuffer(desc);
		return entry.snapshotReadback.IsValid();
	}

	EffectHandle EffectFeature::Acquire(const EffectDesc& desc, const EffectInstanceState& state)
	{
		auto entry{ std::make_unique<EffectEntry>() };
		entry->state = state;
		CreateGpu(*entry, desc);
		static uint64_t s_serial{ 0 };
		entry->serial = ++s_serial;
		return _entries.emplace(std::move(entry));
	}

	void EffectFeature::Rebuild(const EffectHandle handle, const EffectDesc& desc)
	{
		std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) };
		if (entry == nullptr || !*entry)
		{
			return;
		}
		DestroyGpu(**entry);
		CreateGpu(**entry, desc);
	}

	void EffectFeature::SetRendererMaterial(const EffectHandle handle, const uint32_t rendererIndex,
		const rhi::PipelineHandle pipeline, const uint32_t paramOffset, const bool afterDof)
	{
		std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) };
		if (entry == nullptr || !*entry || rendererIndex >= (*entry)->renderers.size())
		{
			return;
		}
		EffectRendererDesc& renderer{ (*entry)->renderers[rendererIndex] };
		renderer.materialPipeline = pipeline;
		renderer.materialParamOffset = paramOffset;
		renderer.materialAfterDof = afterDof;
	}

	void EffectFeature::SetRendererMesh(const EffectHandle handle, const uint32_t rendererIndex, const StaticMeshRenderResource* mesh)
	{
		std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) };
		if (entry == nullptr || !*entry || rendererIndex >= (*entry)->renderers.size())
		{
			return;
		}
		EffectRendererDesc& renderer{ (*entry)->renderers[rendererIndex] };
		if (mesh == nullptr || !mesh->IsValid())
		{
			renderer.meshVertexSrv = rhi::InvalidBindlessIndex;
			renderer.meshIndexBuffer = 0;
			renderer.meshIndexBytes = 0;
			renderer.meshIndexCount = 0;
			return;
		}
		uint32_t indexCount{ 0 };
		for (const SubMesh& subMesh : mesh->SubMeshes())
		{
			indexCount = (std::max)(indexCount, subMesh.firstIndex + subMesh.indexCount); // 全サブメッシュを 1 draw で(連続前提)
		}
		renderer.meshVertexSrv = mesh->VertexSrv(); // ページ化メッシュは範囲 SRV + 代用形状(MeshStreaming.md §8)
		renderer.meshIndexBuffer = _device.GetGpuAddress(mesh->IndexBuffer());
		renderer.meshIndexBytes = mesh->IndexSizeInBytes();
		renderer.meshIndexFormat = mesh->GetIndexFormat();
		renderer.meshIndexCount = indexCount;
	}

	void EffectFeature::SetHiddenParts(const Span<const uint8_t> hidden)
	{
		_hiddenParts.assign(hidden.begin(), hidden.end());
	}

	void EffectFeature::UpdateState(const EffectHandle handle, const EffectInstanceState& state)
	{
		if (std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) }; entry != nullptr && *entry)
		{
			(*entry)->state = state;
		}
	}

	void EffectFeature::SetInput(const EffectHandle handle, const uint32_t offset, const float (&value)[4])
	{
		std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) };
		if (entry == nullptr || !*entry || offset + 16u > (*entry)->inputBlockBytes)
		{
			return;
		}
		_uploads.UploadBuffer((*entry)->inputs, offset, Span<const std::byte>{ reinterpret_cast<const std::byte*>(value), 16 });
	}

	void EffectFeature::Release(const EffectHandle handle)
	{
		std::unique_ptr<EffectEntry>* entry{ _entries.get(handle) };
		if (entry == nullptr)
		{
			return;
		}
		if (*entry)
		{
			DestroyGpu(**entry);
		}
		_entries.erase(handle);
	}

	uint32_t EffectFeature::InstanceCount() const noexcept
	{
		return static_cast<uint32_t>(_entries.size());
	}

	void EffectFeature::CollectWorldBounds(std::vector<BoxSphereBounds>& out) const
	{
		for (const std::unique_ptr<EffectEntry>& entryPtr : _entries)
		{
			if (!entryPtr || !entryPtr->simulated)
			{
				continue; // CollectDrawPackets と同じ: 未シミュレーションは描かない
			}
			const EffectEntry& entry{ *entryPtr };
			bool drawn{ false };
			for (const EffectRendererDesc& renderer : entry.renderers)
			{
				const bool hidden{ renderer.part < _hiddenParts.size() && _hiddenParts[renderer.part] != 0 };
				if (!hidden && renderer.kind != kRendererKindWaterDisplacement)
				{
					drawn = true; // 画面に描く Renderer がある(水面変位は画面に描かない)
					break;
				}
			}
			if (!drawn)
			{
				continue;
			}
			// 境界箱の 8 隅を世界へ置いて包む(回転・拡大を含む localToWorld)。
			Vector3f worldMin{ 3.0e38f, 3.0e38f, 3.0e38f };
			Vector3f worldMax{ -3.0e38f, -3.0e38f, -3.0e38f };
			for (uint32_t corner{ 0 }; corner < 8; ++corner)
			{
				const Vector4f local{ (corner & 1u) != 0 ? entry.boundsMax.GetX() : entry.boundsMin.GetX(),
					(corner & 2u) != 0 ? entry.boundsMax.GetY() : entry.boundsMin.GetY(),
					(corner & 4u) != 0 ? entry.boundsMax.GetZ() : entry.boundsMin.GetZ(), 1.0f };
				const Vector4f world{ entry.state.localToWorld * local };
				worldMin = Vector3f{ (std::min)(worldMin.GetX(), world.GetX()), (std::min)(worldMin.GetY(), world.GetY()),
					(std::min)(worldMin.GetZ(), world.GetZ()) };
				worldMax = Vector3f{ (std::max)(worldMax.GetX(), world.GetX()), (std::max)(worldMax.GetY(), world.GetY()),
					(std::max)(worldMax.GetZ(), world.GetZ()) };
			}
			BoxSphereBounds bounds{};
			bounds.center = (worldMin + worldMax) * 0.5f;
			bounds.boxHalfExtent = (worldMax - worldMin) * 0.5f;
			bounds.sphereRadius = bounds.boxHalfExtent.Length();
			out.push_back(bounds);
		}
	}

	void EffectFeature::AddSimulationPasses(RenderGraph& graph, const RenderView& view, const RGTextureHandle sceneDepth,
		const uint64_t frameIndex, const TranslucentLightingInputs* lighting)
	{
		if (_simulatedFrame == frameIndex + 1 || _entries.size() == 0)
		{
			return;
		}
		_simulatedFrame = frameIndex + 1;
		const bool paused{ _paused };
		const bool snapshotWanted{ _snapshotRequested };
		bool snapshotTaken{ false };

		// 経過時間(view の時刻の差。巻き戻り・大きな飛びは 0..0.1 秒に丸める)。
		const double now{ view.GetTimeSecondsPrecise() };
		double dt{ _lastTimeSeconds < 0.0 ? 1.0 / 60.0 : now - _lastTimeSeconds };
		dt = std::clamp(dt, 0.0, 0.1);
		if (const float fixedDt{ GCVarEffectFixedDeltaTime.Get() }; fixedDt > 0.0f)
		{
			dt = fixedDt;
		}
		_lastTimeSeconds = now; // 止めている間も更新する(再開した最初のフレームに止めていた時間を足さない)
		if (!paused)
		{
			++_frameCounter;
		}

		const Matrix44f viewProj{ view.GetViewProj() };
		const Matrix44f invViewProj{ viewProj.InverseFast() };
		const uint32_t depthWidth{ view.GetWidth() };
		const uint32_t depthHeight{ view.GetHeight() };

		for (std::unique_ptr<EffectEntry>& entryPtr : _entries)
		{
			if (!entryPtr)
			{
				continue;
			}
			EffectEntry& entry{ *entryPtr };
			PollStats(entry, frameIndex);
			PollSnapshot(entry, frameIndex);

			// スナップショット: リスト・保存属性・表示をそのまま読み戻しバッファへ(属性の意味はエディタが cook のレイアウトで読む)。
			const bool takeSnapshot{ snapshotWanted && entry.simulated && !entry.snapshotSlot.armed && EnsureSnapshotBuffer(entry) };
			auto addSnapshotCopy = [&](const size_t partIndexForCopy, const RGBufferHandle lists, const RGBufferHandle particles,
				const RGBufferHandle display, const RGBufferHandle sort)
			{
				struct SnapshotCopyData
				{
					RGBufferReadAccess lists{};
					RGBufferReadAccess particles{};
					RGBufferReadAccess display{};
					RGBufferReadAccess sort{};
				};
				graph.AddComputePass<SnapshotCopyData>(u8"EffectSnapshotCopy",
					[&](ComputePassBuilder& builder, SnapshotCopyData& d)
					{
						d.lists = builder.Read(lists, rhi::PipelineAccess::CopySrc);
						d.particles = builder.Read(particles, rhi::PipelineAccess::CopySrc);
						d.display = builder.Read(display, rhi::PipelineAccess::CopySrc);
						if (sort.IsValid())
						{
							d.sort = builder.Read(sort, rhi::PipelineAccess::CopySrc);
						}
						builder.SideEffect(); // 出力(読み戻しバッファ)はグラフ外
					},
					[readback = entry.snapshotReadback, range = entry.snapshotParts[partIndexForCopy]](
						const RenderGraphRegistry& r, const SnapshotCopyData& d, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, range.lists, r.GetBuffer(d.lists), 0, range.listBytes);
						ctx.CopyBuffer(readback, range.particles, r.GetBuffer(d.particles), 0, range.particleBytes);
						ctx.CopyBuffer(readback, range.display, r.GetBuffer(d.display), 0, range.displayBytes);
						if (d.sort.IsValid() && range.sortBytes != 0)
						{
							ctx.CopyBuffer(readback, range.sort, r.GetBuffer(d.sort), 0, range.sortBytes);
						}
					});
			};
			auto armSnapshot = [&](const uint32_t aliveParity)
			{
				EffectEntry::SnapshotSlot& slot{ entry.snapshotSlot };
				slot.armed = true;
				slot.frameIndex = frameIndex;
				slot.step = entry.step;
				slot.time = entry.time;
				slot.aliveParity = aliveParity;
				snapshotTaken = true;
			};

			if (paused)
			{
				// 止めている: シミュレーションを積まない(描画は最後の状態のまま)。読み戻しだけは行う。
				// 状態は前のグラフの最終状態のまま(current = final)。alive 列 = 最後のシミュレーションが詰めた列 = step & 1。
				if (takeSnapshot)
				{
					for (size_t p = 0; p < entry.parts.size(); ++p)
					{
						const EffectPartGpu& part{ entry.parts[p] };
						const RGBufferHandle particles{ graph.ImportBuffer(u8"EffectParticles", part.particles,
							_device.GetBufferDesc(part.particles), part.particlesAccess, part.particlesAccess) };
						const RGBufferHandle display{ graph.ImportBuffer(u8"EffectDisplay", part.display,
							_device.GetBufferDesc(part.display), part.displayAccess, part.displayAccess) };
						const RGBufferHandle lists{ graph.ImportBuffer(u8"EffectLists", part.lists,
							_device.GetBufferDesc(part.lists), part.listsAccess, part.listsAccess) };
						const RGBufferHandle sort{ part.sort.IsValid() && part.sortAccess != rhi::PipelineAccess::Undefined
							? graph.ImportBuffer(u8"EffectSort", part.sort, _device.GetBufferDesc(part.sort), part.sortAccess, part.sortAccess)
							: RGBufferHandle{} };
						addSnapshotCopy(p, lists, particles, display, sort);
					}
					armSnapshot(entry.step & 1u);
				}
				continue;
			}
			const bool recordStats{ _statsEnabled };
			if (recordStats && !entry.statsReadback.IsValid())
			{
				rhi::BufferDesc desc{};
				desc.sizeInBytes = static_cast<uint64_t>(entry.statsSlotBytes) * rhi::MaxFramesInFlight;
				desc.usage = rhi::BufferUsage::CopyDst;
				desc.memory = rhi::MemoryAccess::Readback;
				desc.debugName = u8"EffectStatsReadback";
				entry.statsReadback = _device.CreateBuffer(desc);
			}
			const uint32_t statsSlot{ static_cast<uint32_t>(frameIndex % rhi::MaxFramesInFlight) };
			const uint64_t statsSlotBase{ static_cast<uint64_t>(statsSlot) * entry.statsSlotBytes };
			uint32_t partIndex{ 0 };
			entry.time += static_cast<float>(dt);
			const Matrix44f prev{ entry.hasPrev ? entry.prevLocalToWorld : entry.state.localToWorld };
			const uint32_t channelWriteParity{ entry.step & 1u };

			// Channel: このフレームに書く側を空にする(Part のパスより前に 1 回)。読む側 = 前フレームに書かれた分。
			RGBufferHandle channels{};
			if (entry.channels.IsValid())
			{
				channels = graph.ImportBuffer(u8"EffectChannels", entry.channels, _device.GetBufferDesc(entry.channels),
					entry.channelsAccess, kSimulationAccess);
				entry.channelsAccess = kSimulationAccess;

				EffectConstants channelBase{};
				channelBase.channelCount = entry.channelCount;
				channelBase.channelCapacity = entry.channelCapacity;
				channelBase.channelWriteParity = channelWriteParity;
				channelBase.channelClearAll = entry.needsReset ? 1u : 0u;
				struct ChannelBeginData
				{
					RGBufferWriteAccess channels{};
				};
				graph.AddComputePass<ChannelBeginData>(u8"EffectChannelBegin",
					[&](ComputePassBuilder& builder, ChannelBeginData& d)
					{
						d.channels = builder.ReadWrite(channels, kSimulationAccess);
						builder.SideEffect();
					},
					[device = &_device, pipeline = _channelBeginPipeline, channelBase](
						const RenderGraphRegistry& r, const ChannelBeginData& d, rhi::CommandContext& ctx)
					{
						EffectConstants c{ channelBase };
						c.channelBuffer = r.GetUavIndex(d.channels);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, c);
						ctx.Dispatch(GroupCount(c.channelCount), 1, 1);
					});
			}

			for (EffectPartGpu& part : entry.parts)
			{
				const RGBufferHandle particles{ graph.ImportBuffer(u8"EffectParticles", part.particles,
					_device.GetBufferDesc(part.particles), part.particlesAccess, kSimulationAccess) };
				const RGBufferHandle display{ graph.ImportBuffer(u8"EffectDisplay", part.display,
					_device.GetBufferDesc(part.display), part.displayAccess, kDisplayDrawAccess) };
				const RGBufferHandle lists{ graph.ImportBuffer(u8"EffectLists", part.lists,
					_device.GetBufferDesc(part.lists), part.listsAccess, kSimulationAccess) };
				const RGBufferHandle args{ graph.ImportBuffer(u8"EffectArgs", part.args,
					_device.GetBufferDesc(part.args), part.argsAccess, kArgsDrawAccess) };
				part.particlesAccess = kSimulationAccess;
				part.displayAccess = kDisplayDrawAccess;
				part.listsAccess = kSimulationAccess;
				part.argsAccess = kArgsDrawAccess;

				EffectConstants base{};
				base.localToWorld = entry.state.localToWorld * part.layout.placement;
				base.prevLocalToWorld = prev * part.layout.placement;
				base.viewProj = viewProj;
				base.invViewProj = invViewProj;
				base.paramBuffer = part.paramsSrv;
				base.inputBuffer = entry.inputsSrv;
				base.depthTexture = kNoTexture;
				base.capacity = part.layout.capacity;
				base.time = entry.time;
				base.deltaTime = static_cast<float>(dt);
				base.frameIndex = _frameCounter;
				base.parity = entry.step & 1u;
				base.seed = PartSeed(entry.state.seed, part.layout.seedSalt);
				base.inputBase = part.layout.inputBase;
				base.ribbonBuffer = kNoTexture; // execute 時に UAV index を詰める(Ribbon が無ければ無効のまま)
				base.storedUniqueIdOffset = part.layout.storedUniqueId;
				base.storedRibbonIdOffset = part.layout.storedRibbonId;
				base.sortBuffer = kNoTexture; // execute 時に UAV index を詰める
				base.sortCount = part.sortCount;
				base.sortPositionOffset = part.layout.displayPosition;
				// Mesh Renderer の indexed draw の枠(Finalize が alive と組にして引数を書く)。
				uint32_t meshCounts[kMaxMeshDraws]{};
				for (const EffectRendererDesc& renderer : entry.renderers)
				{
					if (renderer.part == partIndex && renderer.kind == kRendererKindMesh && renderer.drawSlot < kMaxMeshDraws)
					{
						meshCounts[renderer.drawSlot] = renderer.meshIndexCount;
					}
				}
				base.meshDrawIndexCount0 = meshCounts[0];
				base.meshDrawIndexCount1 = meshCounts[1];
				base.meshDrawIndexCount2 = meshCounts[2];
				base.meshDrawIndexCount3 = meshCounts[3];
				base.depthWidth = depthWidth;
				base.depthHeight = depthHeight;
				base.spawnEnabled = entry.state.playing ? 1u : 0u;
				base.channelBuffer = kNoTexture; // execute 時に UAV index を詰める(Channel が無ければ無効のまま)
				base.channelCount = entry.channelCount;
				base.channelCapacity = entry.channelCapacity;
				base.channelWriteParity = channelWriteParity;
				base.maxGeneration = entry.maxGeneration;

				struct SimData
				{
					RGBufferWriteAccess particles{};
					RGBufferWriteAccess display{};
					RGBufferWriteAccess lists{};
					RGBufferWriteAccess argsUav{};
					RGBufferReadAccess argsIndirect{};
					RGTextureSRV depth{};
					RGBufferWriteAccess channels{};
					RGBufferWriteAccess ribbon{};
					RGBufferWriteAccess sort{};
				};
				rhi::Device* device{ &_device };
				// bindless index は execute 時にしか確定しないので、ここで詰める。
				auto fill = [base](const RenderGraphRegistry& registry, const SimData& d, bool withDepth)
				{
					EffectConstants c{ base };
					if (d.particles.IsValid()) { c.particleBuffer = registry.GetUavIndex(d.particles); }
					if (d.display.IsValid()) { c.displayBuffer = registry.GetUavIndex(d.display); }
					if (d.lists.IsValid()) { c.listBuffer = registry.GetUavIndex(d.lists); }
					if (d.argsUav.IsValid()) { c.argsBuffer = registry.GetUavIndex(d.argsUav); }
					if (withDepth && d.depth.IsValid()) { c.depthTexture = registry.GetSrvIndex(d.depth); }
					if (d.channels.IsValid()) { c.channelBuffer = registry.GetUavIndex(d.channels); }
					if (d.ribbon.IsValid()) { c.ribbonBuffer = registry.GetUavIndex(d.ribbon); }
					if (d.sort.IsValid()) { c.sortBuffer = registry.GetUavIndex(d.sort); }
					return c;
				};

				// 1. Reset(初回・作り直し直後だけ)
				if (entry.needsReset)
				{
					const uint32_t groups{ GroupCount((std::max<uint32_t>)(part.layout.capacity, kArgsWords * 4)) };
					graph.AddComputePass<SimData>(u8"EffectReset",
						[&](ComputePassBuilder& builder, SimData& d)
						{
							d.lists = builder.ReadWrite(lists, kSimulationAccess);
							d.argsUav = builder.ReadWrite(args, kSimulationAccess);
							builder.SideEffect();
						},
						[device, pipeline = _resetPipeline, fill, groups](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
						{
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, fill(r, d, false));
							ctx.Dispatch(groups, 1, 1);
						});
				}

				// 2. Spawn(1 スレッド): 個数と Update / Init の引数
				graph.AddComputePass<SimData>(u8"EffectSpawn",
					[&](ComputePassBuilder& builder, SimData& d)
					{
						d.lists = builder.ReadWrite(lists, kSimulationAccess);
						d.argsUav = builder.ReadWrite(args, kSimulationAccess);
						if (channels.IsValid())
						{
							d.channels = builder.ReadWrite(channels, kSimulationAccess); // FromChannel の件数を読む
						}
						builder.SideEffect();
					},
					[device, pipeline = _spawnPipeline, fill](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
					{
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, fill(r, d, false));
						ctx.Dispatch(1, 1, 1);
					});

				// 3. Update / 4. Init(indirect)
				auto addIndirect = [&](const char8_t* name, rhi::PipelineHandle pipeline, uint64_t argsOffset, bool withDepth,
					bool writesDisplay, bool usesChannels)
				{
					graph.AddComputePass<SimData>(name,
						[&](ComputePassBuilder& builder, SimData& d)
						{
							d.argsIndirect = builder.Read(args, rhi::PipelineAccess::IndirectArgs);
							d.particles = builder.ReadWrite(particles, kSimulationAccess);
							d.lists = builder.ReadWrite(lists, kSimulationAccess);
							if (writesDisplay)
							{
								d.display = builder.ReadWrite(display, kSimulationAccess);
							}
							if (usesChannels && channels.IsValid())
							{
								d.channels = builder.ReadWrite(channels, kSimulationAccess); // emit / イベントの読み取り
							}
							if (withDepth && sceneDepth.IsValid())
							{
								d.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvCompute);
							}
							builder.SideEffect();
						},
						[device, pipeline, fill, argsOffset, withDepth](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
						{
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, fill(r, d, withDepth));
							ctx.DispatchIndirect(r.GetBuffer(d.argsIndirect), argsOffset);
						});
				};
				addIndirect(u8"EffectUpdate", part.update, kArgsUpdateOffset, true, false, true);
				addIndirect(u8"EffectInit", part.init, kArgsInitOffset, false, false, true);

				// 5. Finalize(1 スレッド): Evaluate / Draw の引数
				graph.AddComputePass<SimData>(u8"EffectFinalize",
					[&](ComputePassBuilder& builder, SimData& d)
					{
						d.lists = builder.ReadWrite(lists, kSimulationAccess);
						d.argsUav = builder.ReadWrite(args, kSimulationAccess);
						builder.SideEffect();
					},
					[device, pipeline = _finalizePipeline, fill](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
					{
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, fill(r, d, false));
						ctx.Dispatch(1, 1, 1);
					});

				// 6. Evaluate(indirect): 表示値を詰めた順に書く
				addIndirect(u8"EffectEvaluate", part.evaluate, kArgsEvaluateOffset, false, true, false); // Evaluate は emit できない

				// 6c. 奥行きソート(Part に奥行きソートの Renderer があるとき): 表示順の粒を視線方向の奥行きで遠い順に並べた
				//       uint2(鍵, 表示番号)を作る。bitonic = 鍵 → ブロック内の完全ソート → 大域の段(比較距離 ≥ 2048 は大域パス、
				//       それ未満はブロック内でまとめる)。段数は容量で決まる(1024 粒 = 2 パス / 65536 粒 = 26 パス)。
				RGBufferHandle sortBuffer{};
				if (part.sort.IsValid() && part.layout.displayPosition != 0xFFFFFFFFu)
				{
					sortBuffer = graph.ImportBuffer(u8"EffectSort", part.sort, _device.GetBufferDesc(part.sort), part.sortAccess, kDisplayDrawAccess);
					part.sortAccess = kDisplayDrawAccess;
					const uint32_t count{ part.sortCount };
					auto addSortPass = [&](const char8_t* name, rhi::PipelineHandle pipeline, uint32_t k, uint32_t j, uint32_t groups, bool readsDisplay)
					{
						graph.AddComputePass<SimData>(name,
							[&](ComputePassBuilder& builder, SimData& d)
							{
								if (readsDisplay)
								{
									d.lists = builder.ReadWrite(lists, kSimulationAccess);
									d.display = builder.ReadWrite(display, kSimulationAccess);
								}
								d.sort = builder.ReadWrite(sortBuffer, kSimulationAccess);
								builder.SideEffect();
							},
							[device, pipeline, fill, k, j, groups](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
							{
								EffectConstants c{ fill(r, d, false) };
								c.sortK = k;
								c.sortJ = j;
								ctx.SetPipeline(pipeline);
								UploadPassConstants(*device, ctx, c);
								ctx.Dispatch(groups, 1, 1);
							});
					};
					addSortPass(u8"EffectSortKeys", _sortKeysPipeline, 0u, 0u, count / kSortKeysGroup, true);
					addSortPass(u8"EffectSortLocal", _sortLocalPipeline, 0u, 0u, count / kSortBlock, false);
					for (uint32_t k = kSortBlock * 2u; k <= count; k <<= 1u)
					{
						for (uint32_t j = k >> 1u; j >= kSortBlock; j >>= 1u)
						{
							addSortPass(u8"EffectSortGlobal", _sortGlobalPipeline, k, j, count / kSortKeysGroup, false);
						}
						addSortPass(u8"EffectSortMerge", _sortLocalPipeline, k, 0u, count / kSortBlock, false);
					}
				}

				// 6''. 粒ごとの照明(Lighting = PerParticle の Renderer があるとき): 表示属性 LitColor = Color × 放射照度。
				//      Evaluate の引数(alive のグループ数)で indirect に回す。照明資源が無ければ何もしない(LitColor は Evaluate の既定 = 白のまま)。
				const bool lightParticles{ part.layout.displayLitColor != 0xFFFFFFFFu && lighting != nullptr
					&& std::any_of(entry.renderers.begin(), entry.renderers.end(),
						[&](const EffectRendererDesc& r) { return r.part == partIndex && r.lit == 1u; }) };
				if (lightParticles)
				{
					struct LightData
					{
						RGBufferReadAccess argsIndirect{};
						RGBufferReadAccess lists{};
						RGBufferWriteAccess display{};
						TranslucentLightingReads lighting{};
					};
					const TranslucentLightingInputs& inputs{ *lighting };
					// 照明ブロック(gLightingConstantsCB)は Execute で詰めるので、キャプチャは残りの小さな値だけにする
					// (定数全体を値キャプチャすると Execute ラムダのキャプチャ上限を超える)。
					struct LightParams
					{
						decltype(generated::targets::windows_dx12::gEffectLightingCB::viewProj) viewProj{};
						Vector3f cameraWorldPos{};
						uint32_t parity{ 0 };
						uint32_t positionOffset{ 0 };
						uint32_t colorOffset{ 0 };
						uint32_t litColorOffset{ 0 };
						uint32_t width{ 0 };
						uint32_t height{ 0 };
					};
					LightParams lightBase{};
					lightBase.viewProj = viewProj;
					const Vector4f cameraColumn{ view.GetWorldToView().InverseFast().GetColumn(3) }; // カメラのワールド位置
					lightBase.cameraWorldPos = Vector3f{ cameraColumn.GetX(), cameraColumn.GetY(), cameraColumn.GetZ() };
					lightBase.parity = 1u - (entry.step & 1u);
					lightBase.positionOffset = part.layout.displayPosition;
					lightBase.colorOffset = part.layout.displayColor;
					lightBase.litColorOffset = part.layout.displayLitColor;
					lightBase.width = depthWidth;
					lightBase.height = depthHeight;
					graph.AddComputePass<LightData>(u8"EffectLightParticles",
						[&](ComputePassBuilder& builder, LightData& d)
						{
							d.argsIndirect = builder.Read(args, rhi::PipelineAccess::IndirectArgs);
							d.lists = builder.Read(lists, rhi::PipelineAccess::SrvCompute);
							d.display = builder.ReadWrite(display, kSimulationAccess);
							DeclareTranslucentLightingReads(builder, graph, inputs, rhi::PipelineAccess::SrvCompute, d.lighting);
							builder.SideEffect();
						},
						[device, pipeline = _lightPipeline, lightBase, inputs](const RenderGraphRegistry& r, const LightData& d, rhi::CommandContext& ctx)
						{
							generated::targets::windows_dx12::gEffectLightingCB c{};
							c.viewProj = lightBase.viewProj;
							c.cameraWorldPos = lightBase.cameraWorldPos;
							c.parity = lightBase.parity;
							c.positionOffset = lightBase.positionOffset;
							c.colorOffset = lightBase.colorOffset;
							c.litColorOffset = lightBase.litColorOffset;
							c.width = lightBase.width;
							c.height = lightBase.height;
							generated::targets::windows_dx12::gLightingConstantsCB light{};
							FillTranslucentLightingConstants(light, inputs, d.lighting, r);
							static_assert(sizeof(c.lighting) == sizeof(light), "LightingPassConstants のネストと遅延ミラーのレイアウトが一致すること");
							std::memcpy(&c.lighting, &light, sizeof(light));
							c.displayBuffer = r.GetUavIndex(d.display);
							c.listBuffer = r.GetSrvIndex(d.lists);
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, c);
							ctx.DispatchIndirect(r.GetBuffer(d.argsIndirect), kArgsEvaluateOffset);
						});
				}

				// 6'. Ribbon Renderer: 帯ごとの出生順に並べ、draw の引数を書く(1 グループ)。
				RGBufferHandle ribbon{};
				if (part.ribbon.IsValid())
				{
					ribbon = graph.ImportBuffer(u8"EffectRibbon", part.ribbon, _device.GetBufferDesc(part.ribbon), part.ribbonAccess, kDisplayDrawAccess);
					part.ribbonAccess = kDisplayDrawAccess;
					graph.AddComputePass<SimData>(u8"EffectRibbonSort",
						[&](ComputePassBuilder& builder, SimData& d)
						{
							d.lists = builder.ReadWrite(lists, kSimulationAccess);
							d.particles = builder.ReadWrite(particles, kSimulationAccess);
							d.argsUav = builder.ReadWrite(args, kSimulationAccess);
							d.ribbon = builder.ReadWrite(ribbon, kSimulationAccess);
							builder.SideEffect();
						},
						[device, pipeline = _ribbonSortPipeline, fill](const RenderGraphRegistry& r, const SimData& d, rhi::CommandContext& ctx)
						{
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, fill(r, d, false));
							ctx.Dispatch(1, 1, 1);
						});
				}

				if (takeSnapshot)
				{
					addSnapshotCopy(partIndex, lists, particles, display, sortBuffer);
				}

				// 統計: list ヘッダと表示位置を読み戻しバッファへ(描画用の遷移より前 = 最終状態を崩さない)。
				if (recordStats && entry.statsReadback.IsValid())
				{
					struct StatsCopyData
					{
						RGBufferReadAccess lists{};
						RGBufferReadAccess display{};
					};
					const uint64_t dst{ statsSlotBase + entry.statsPartOffsets[partIndex] };
					const uint32_t positionOffset{ part.layout.displayPosition };
					const uint32_t positionBytes{ part.layout.capacity * 12u };
					graph.AddComputePass<StatsCopyData>(u8"EffectStatsCopy",
						[&](ComputePassBuilder& builder, StatsCopyData& d)
						{
							d.lists = builder.Read(lists, rhi::PipelineAccess::CopySrc);
							d.display = builder.Read(display, rhi::PipelineAccess::CopySrc);
							builder.SideEffect(); // 出力(読み戻しバッファ)はグラフ外
						},
						[readback = entry.statsReadback, dst, positionOffset, positionBytes](
							const RenderGraphRegistry& r, const StatsCopyData& d, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(readback, dst, r.GetBuffer(d.lists), 0, kStatsListHeaderBytes);
							if (positionOffset != 0xFFFFFFFFu)
							{
								ctx.CopyBuffer(readback, dst + kStatsListHeaderBytes, r.GetBuffer(d.display), positionOffset, positionBytes);
							}
						});
				}
				++partIndex;

				// 7. 描画で読む状態へ揃えるだけのパス(半透明パスはこれらを宣言しない = ここで遷移を済ませる)。
				struct DrawPrepData
				{
					RGBufferReadAccess args{};
					RGBufferReadAccess display{};
					RGBufferReadAccess ribbon{};
					RGBufferReadAccess sort{};
				};
				graph.AddComputePass<DrawPrepData>(u8"EffectDrawPrep",
					[&](ComputePassBuilder& builder, DrawPrepData& d)
					{
						d.args = builder.Read(args, kArgsDrawAccess);
						d.display = builder.Read(display, kDisplayDrawAccess);
						if (ribbon.IsValid())
						{
							d.ribbon = builder.Read(ribbon, kDisplayDrawAccess);
						}
						if (sortBuffer.IsValid())
						{
							d.sort = builder.Read(sortBuffer, kDisplayDrawAccess);
						}
						builder.SideEffect();
					},
					[](const RenderGraphRegistry&, const DrawPrepData&, rhi::CommandContext&) {});
			}

			if (recordStats && entry.statsReadback.IsValid())
			{
				// Channel: このフレームに書かれた側のヘッダ(count / overflow / 世代打ち切り)。
				if (channels.IsValid())
				{
					struct ChannelStatsData
					{
						RGBufferReadAccess channels{};
					};
					const uint64_t dst{ statsSlotBase + entry.statsChannelOffset };
					const uint64_t regionBytes{ 16ull + static_cast<uint64_t>(entry.channelCapacity) * 64ull };
					graph.AddComputePass<ChannelStatsData>(u8"EffectChannelStatsCopy",
						[&](ComputePassBuilder& builder, ChannelStatsData& d)
						{
							d.channels = builder.Read(channels, rhi::PipelineAccess::CopySrc);
							builder.SideEffect();
						},
						[readback = entry.statsReadback, dst, regionBytes, count = entry.channelCount, parity = channelWriteParity](
							const RenderGraphRegistry& r, const ChannelStatsData& d, rhi::CommandContext& ctx)
						{
							for (uint32_t c = 0; c < count; ++c)
							{
								ctx.CopyBuffer(readback, dst + c * kStatsChannelHeaderBytes, r.GetBuffer(d.channels),
									(c * 2ull + parity) * regionBytes, kStatsChannelHeaderBytes);
							}
						});
				}
				EffectEntry::StatsSlot& slot{ entry.statsSlots[statsSlot] };
				slot.armed = true;
				slot.frameIndex = frameIndex;
				slot.step = entry.step;
				slot.time = entry.time;
			}

			if (takeSnapshot)
			{
				armSnapshot(1u - (entry.step & 1u)); // このフレームのシミュレーションが詰めた列(step は下で進める)
			}
			entry.prevLocalToWorld = entry.state.localToWorld;
			entry.hasPrev = true;
			entry.needsReset = false;
			entry.simulated = true;
			++entry.step;
		}
		if (snapshotTaken)
		{
			_snapshotRequested = false; // 読み戻せるインスタンスが無い間(ロード待ち)は次のフレームへ持ち越す
		}
	}

	void EffectFeature::PollStats(EffectEntry& entry, const uint64_t frameIndex)
	{
		const void* mapped{ entry.statsReadback.IsValid() ? _device.GetMappedAddress(entry.statsReadback) : nullptr };
		if (mapped == nullptr)
		{
			return;
		}
		// 提出から MaxFramesInFlight 経過 = GPU 完了済み(SkinningFeature / Picking と同じ根拠)。最も新しい完了スロットを採る。
		const EffectEntry::StatsSlot* newest{ nullptr };
		uint32_t newestIndex{ 0 };
		for (uint32_t i = 0; i < rhi::MaxFramesInFlight; ++i)
		{
			EffectEntry::StatsSlot& slot{ entry.statsSlots[i] };
			if (!slot.armed || frameIndex < slot.frameIndex + rhi::MaxFramesInFlight)
			{
				continue;
			}
			slot.armed = false;
			if (newest == nullptr || slot.frameIndex > newest->frameIndex)
			{
				newest = &slot;
				newestIndex = i;
			}
		}
		if (newest == nullptr)
		{
			return;
		}
		const uint8_t* base{ static_cast<const uint8_t*>(mapped) + static_cast<size_t>(newestIndex) * entry.statsSlotBytes };
		auto word = [](const uint8_t* p, uint32_t index) { uint32_t v{ 0 }; std::memcpy(&v, p + index * 4u, 4); return v; };

		EffectStats stats{};
		stats.instance = entry.serial;
		stats.step = newest->step;
		stats.time = newest->time;
		const uint32_t parity{ newest->step & 1u };
		for (size_t p = 0; p < entry.parts.size(); ++p)
		{
			const EffectPartGpu& part{ entry.parts[p] };
			const uint8_t* header{ base + entry.statsPartOffsets[p] };
			EffectPartStats ps{};
			ps.capacity = part.layout.capacity;
			ps.alive = (std::min)(word(header, 1u - parity), part.layout.capacity); // シミュレーション後の alive = 次の列
			ps.dead = word(header, 2);
			ps.spawned = word(header, 3);
			if (part.layout.displayPosition != 0xFFFFFFFFu)
			{
				const uint8_t* positions{ header + kStatsListHeaderBytes };
				for (uint32_t i = 0; i < ps.alive; ++i)
				{
					float v[3];
					std::memcpy(v, positions + i * 12u, sizeof(v));
					if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]))
					{
						++ps.nanCount;
						continue;
					}
					if (!ps.hasBounds)
					{
						ps.boundsMin = Vector3f{ v[0], v[1], v[2] };
						ps.boundsMax = ps.boundsMin;
						ps.hasBounds = true;
					}
					else
					{
						ps.boundsMin = Vector3f{ (std::min)(ps.boundsMin.GetX(), v[0]), (std::min)(ps.boundsMin.GetY(), v[1]),
							(std::min)(ps.boundsMin.GetZ(), v[2]) };
						ps.boundsMax = Vector3f{ (std::max)(ps.boundsMax.GetX(), v[0]), (std::max)(ps.boundsMax.GetY(), v[1]),
							(std::max)(ps.boundsMax.GetZ(), v[2]) };
					}
				}
			}
			stats.parts.push_back(ps);
		}
		for (uint32_t c = 0; c < entry.channelCount; ++c)
		{
			const uint8_t* header{ base + entry.statsChannelOffset + c * kStatsChannelHeaderBytes };
			stats.channels.push_back(EffectChannelStats{ word(header, 0), word(header, 1), word(header, 2) });
		}
		entry.latestStats = std::move(stats);
		entry.hasLatestStats = true;
	}

	void EffectFeature::PollSnapshot(EffectEntry& entry, const uint64_t frameIndex)
	{
		EffectEntry::SnapshotSlot& slot{ entry.snapshotSlot };
		if (!slot.armed || frameIndex < slot.frameIndex + rhi::MaxFramesInFlight)
		{
			return;
		}
		slot.armed = false;
		const void* mapped{ entry.snapshotReadback.IsValid() ? _device.GetMappedAddress(entry.snapshotReadback) : nullptr };
		if (mapped == nullptr || entry.snapshotParts.size() != entry.parts.size())
		{
			return;
		}
		const std::byte* base{ static_cast<const std::byte*>(mapped) };
		auto word = [](const std::byte* p, const uint64_t index) { uint32_t v{ 0 }; std::memcpy(&v, p + index * 4u, 4); return v; };

		EffectSnapshot snapshot{};
		snapshot.instance = entry.serial;
		snapshot.step = slot.step;
		snapshot.time = slot.time;
		for (size_t p = 0; p < entry.parts.size(); ++p)
		{
			const EffectEntry::SnapshotPartRange& range{ entry.snapshotParts[p] };
			const uint32_t capacity{ entry.parts[p].layout.capacity };
			const std::byte* lists{ base + range.lists };
			EffectPartSnapshot ps{};
			ps.capacity = capacity;
			// alive ×2 の列まで読めるときだけ(リストの寸法は cook の値。足りなければ空にする)。
			if ((static_cast<uint64_t>(kListHeaderWords) + 2ull * capacity) * 4ull <= range.listBytes)
			{
				ps.alive = (std::min)(word(lists, slot.aliveParity), capacity);
				ps.slots.resize(ps.alive);
				const uint64_t first{ kListHeaderWords + static_cast<uint64_t>(slot.aliveParity) * capacity };
				for (uint32_t i = 0; i < ps.alive; ++i)
				{
					ps.slots[i] = word(lists, first + i);
				}
			}
			ps.particles.assign(base + range.particles, base + range.particles + range.particleBytes);
			ps.display.assign(base + range.display, base + range.display + range.displayBytes);
			if (range.sortBytes >= static_cast<uint64_t>(ps.alive) * 8ull)
			{
				ps.sortedKeys.resize(ps.alive);
				ps.sortedIndices.resize(ps.alive);
				for (uint32_t k = 0; k < ps.alive; ++k)
				{
					ps.sortedKeys[k] = word(base + range.sort, k * 2ull);
					ps.sortedIndices[k] = word(base + range.sort, k * 2ull + 1ull);
				}
			}
			snapshot.parts.push_back(std::move(ps));
		}
		entry.latestSnapshot = std::move(snapshot);
		entry.hasSnapshot = true;
	}

	void EffectFeature::TakeSnapshots(std::vector<EffectSnapshot>& out)
	{
		for (std::unique_ptr<EffectEntry>& entry : _entries)
		{
			if (entry && entry->hasSnapshot)
			{
				out.push_back(std::move(entry->latestSnapshot));
				entry->latestSnapshot = {};
				entry->hasSnapshot = false;
			}
		}
	}

	void EffectFeature::CollectStats(std::vector<EffectStats>& out) const
	{
		for (const std::unique_ptr<EffectEntry>& entry : _entries)
		{
			if (entry && entry->hasLatestStats)
			{
				out.push_back(entry->latestStats);
			}
		}
	}

	void EffectFeature::SetViewExposure(const uint64_t viewId, const uint32_t exposureStateSrv, const float manualExposure)
	{
		for (ViewExposure& entry : _viewExposures)
		{
			if (entry.viewId == viewId)
			{
				entry.stateSrv = exposureStateSrv;
				entry.manual = manualExposure;
				return;
			}
		}
		_viewExposures.push_back(ViewExposure{ viewId, exposureStateSrv, manualExposure });
	}

	bool EffectFeature::HasWaterDisplacement() const noexcept
	{
		for (const std::unique_ptr<EffectEntry>& entry : _entries)
		{
			if (!entry || !entry->simulated)
			{
				continue;
			}
			for (const EffectRendererDesc& renderer : entry->renderers)
			{
				if (renderer.kind == kRendererKindWaterDisplacement)
				{
					return true;
				}
			}
		}
		return false;
	}

	void EffectFeature::AddWaterDisplacementPass(RenderGraph& graph, const RGTextureHandle target, const WaterDisplacementWindow& window)
	{
		struct Draw final
		{
			WaterDisplacementConstants constants;
			rhi::BufferHandle args;
		};
		size_t count{ 0 };
		for (const std::unique_ptr<EffectEntry>& entry : _entries)
		{
			if (!entry || !entry->simulated)
			{
				continue;
			}
			for (const EffectRendererDesc& renderer : entry->renderers)
			{
				count += renderer.kind == kRendererKindWaterDisplacement ? 1u : 0u;
			}
		}
		Span<Draw> draws{ graph.AllocateFrameArray<Draw>(count) };
		size_t used{ 0 };
		for (const std::unique_ptr<EffectEntry>& entryPtr : _entries)
		{
			if (!entryPtr || !entryPtr->simulated)
			{
				continue;
			}
			const EffectEntry& entry{ *entryPtr };
			for (const EffectRendererDesc& renderer : entry.renderers)
			{
				if (renderer.kind != kRendererKindWaterDisplacement || renderer.part >= entry.parts.size()
					|| (renderer.part < _hiddenParts.size() && _hiddenParts[renderer.part] != 0))
				{
					continue;
				}
				const EffectPartGpu& part{ entry.parts[renderer.part] };
				Draw& draw{ draws[used++] };
				draw = Draw{};
				draw.constants.displayBuffer = part.displaySrv;
				draw.constants.positionOffset = part.layout.displayPosition;
				draw.constants.colorOffset = part.layout.displayColor;
				draw.constants.sizeOffset = part.layout.displaySize;
				draw.constants.windowOriginX = window.originX;
				draw.constants.windowOriginZ = window.originZ;
				draw.constants.windowInvSize = 1.0f / (std::max)(window.sizeMeters, 1.0e-3f);
				draw.constants.sizeScale = renderer.sizeScale;
				draw.constants.amplitudeScale = renderer.uvTiles;
				draw.constants.profile = renderer.facing;
				draw.constants.foamScale = renderer.waterFoam;
				draw.args = part.args;
			}
		}
		struct PassData final
		{
			RGTextureHandle target{};
		};
		(void)graph.AddRasterPass<PassData>(u8"WaterDisplacement",
			[&](RasterPassBuilder& builder, PassData& data)
			{
				data.target = builder.UseColorTarget(graph.CreateRTV(target), rhi::RenderTargetAction::Clear_Store);
				builder.SideEffect(); // 読み手は次のフレームの水パス(グラフ外)
			},
			[device = &_device, pipeline = _waterDisplacementPipeline, draws = Span<const Draw>{ draws.data(), used }](
				const RenderGraphRegistry&, const PassData&, rhi::CommandContext& commandContext)
			{
				if (draws.empty())
				{
					return;
				}
				commandContext.SetPipeline(pipeline);
				for (const Draw& draw : draws)
				{
					UploadPassConstants(*device, commandContext, draw.constants);
					commandContext.DrawIndirect(draw.args, kArgsDrawOffset, 1);
				}
			});
	}

	void EffectFeature::CollectDrawPackets(RenderView& view)
	{
		// 組み込みスプライト / 通常のマテリアルは Translucent、Composite After DOF のマテリアルは TranslucentAfterDof(TranslucencyPass.md §10)。
		const bool wantTranslucent{ view.NeedsDrawList(DrawListTags::Translucent) };
		const bool wantTranslucentAfterDof{ view.NeedsDrawList(DrawListTags::TranslucentAfterDof) };
		if (!wantTranslucent && !wantTranslucentAfterDof)
		{
			return;
		}
		ViewExposure exposure{};
		for (const ViewExposure& entry : _viewExposures)
		{
			if (entry.viewId == view.GetViewId())
			{
				exposure = entry;
			}
		}
		uint32_t stableId{ 0 };
		for (std::unique_ptr<EffectEntry>& entryPtr : _entries)
		{
			if (!entryPtr || !entryPtr->simulated)
			{
				continue;
			}
			const EffectEntry& entry{ *entryPtr };
			const Vector3f centerLocal{ (entry.boundsMin + entry.boundsMax) * 0.5f };
			const Vector4f centerWorld{ entry.state.localToWorld
				* Vector4f{ centerLocal.GetX(), centerLocal.GetY(), centerLocal.GetZ(), 1.0f } };
			const Vector4f centerView{ view.GetWorldToView() * centerWorld };
			const float viewDepth{ -centerView.GetZ() }; // RH: 前方 = -Z

			// Renderer ごとに 1 draw(同じ Part の粒を何通りにも描く)。同じ深度なので ID の昇順 = Renderer の並び順に描く。
			for (const EffectRendererDesc& renderer : entry.renderers)
			{
				const uint32_t id{ 0x80000000u | (stableId++ & 0x7FFFFFFFu) }; // メッシュの ID 帯と重ねない(隠しても番号は進める)
				if (renderer.part < _hiddenParts.size() && _hiddenParts[renderer.part] != 0)
				{
					continue; // プレビューの Hide / Solo(シミュレーションは続いている)
				}
				if (renderer.kind == kRendererKindWaterDisplacement)
				{
					continue; // 水面変位バッファへ描く(AddWaterDisplacementPass)= 画面には描かない
				}
				const bool isMesh{ renderer.kind == kRendererKindMesh };
				const bool isRibbon{ renderer.kind == kRendererKindRibbon };
				if (isMesh && (renderer.meshIndexCount == 0 || renderer.drawSlot >= kMaxMeshDraws))
				{
					continue; // メッシュ未解決
				}
				const EffectPartGpu& part{ entry.parts[renderer.part] };
				if (isRibbon && !part.ribbon.IsValid())
				{
					continue;
				}
				// マテリアルがあり、粒用 PSO と共有パラメータバッファが揃っていればマテリアルで描く(無ければ組み込み)。
				const uint32_t materialBufferSrv{ _materials != nullptr ? _materials->BufferSrvIndex() : rhi::InvalidBindlessIndex };
				const bool useMaterial{ renderer.materialPipeline.IsValid() && materialBufferSrv != rhi::InvalidBindlessIndex };
				SpritePushConstants push{};
				push.gDisplayBuffer = part.displaySrv;
				push.gPositionOffset = part.layout.displayPosition;
				// 粒ごとの照明 = 照明済みの LitColor を色として描く(無ければ unlit と同じ Color)。
				const bool perParticle{ renderer.lit == 1u && part.layout.displayLitColor != 0xFFFFFFFFu };
				push.gColorOffset = perParticle ? part.layout.displayLitColor : part.layout.displayColor;
				push.gSizeOffset = part.layout.displaySize;
				push.gRotationOffset = part.layout.displayRotation;
				push.gVelocityOffset = part.layout.displayVelocity;
				push.gFacing = renderer.facing;
				push.gVelocityStretch = kVelocityStretch;
				push.gExposureState = exposure.stateSrv;
				push.gManualExposure = exposure.manual;
				push.gSoftFadeDistance = GCVarEffectSoftFade.Get() != 0 ? renderer.softFadeDistance : 0.0f;
				push.gMaterialBufferIndex = useMaterial ? materialBufferSrv : 0u;
				push.gMaterialParamOffset = useMaterial ? renderer.materialParamOffset : 0u;
				push.gTimeSeconds = view.GetTimeSeconds();
				push.gSubUVOffset = part.layout.displaySubUV;
				push.gSubUVColumns = (std::max)(renderer.subUVColumns, 1u);
				push.gSubUVRows = (std::max)(renderer.subUVRows, 1u);
				push.gSizeScale = renderer.sizeScale;
				push.gMeshVertexBuffer = isMesh ? renderer.meshVertexSrv : 0u;
				push.gMeshVertexOffsetBytes = 0u;
				push.gLit = perParticle ? 1u : renderer.lit == 2u ? 2u : 0u;
				push.gRibbonBuffer = isRibbon ? part.ribbonSrv : 0u;
				// 奥行きソート: Sprite / Mesh で、この Renderer が並べる指定で、Part が並びを持つとき(Ribbon は帯の順)。
				push.gSortBuffer = !isRibbon && renderer.sortByDepth != 0 && part.sort.IsValid() && entry.simulated ? part.sortSrv : kNoTexture;
				push.gRibbonUvTiles = renderer.uvTiles;
				const uint64_t sortKey{ MakeTranslucentSortKey(viewDepth, id) };
				DrawPacket packet{ isMesh
					? DrawPacket::CreateDrawIndexedIndirect(StringId{ useMaterial ? u8"EffectMeshMaterial" : u8"EffectMesh" },
						useMaterial ? renderer.materialPipeline : _meshPipeline, part.args, ArgsMeshDrawOffset(renderer.drawSlot), 1, sortKey)
					: isRibbon
					? DrawPacket::CreateDrawIndirect(StringId{ useMaterial ? u8"EffectRibbonMaterial" : u8"EffectRibbon" },
						useMaterial ? renderer.materialPipeline : _ribbonPipeline, part.args, kArgsRibbonDrawOffset, 1, sortKey)
					: DrawPacket::CreateDrawIndirect(StringId{ useMaterial ? u8"EffectSpriteMaterial" : u8"EffectSprite" },
						useMaterial ? renderer.materialPipeline : _spritePipeline, part.args, kArgsDrawOffset, 1, sortKey) };
				if (isMesh)
				{
					packet.state.indexBuffer = renderer.meshIndexBuffer;
					packet.state.indexBufferSizeInBytes = renderer.meshIndexBytes;
					packet.state.indexFormat = renderer.meshIndexFormat;
				}
				// DOF 後に合成する層は TAA の後で重ねるので unjittered の b1(ジッタ入りで描くと毎フレーム ±0.5px 揺れる)。
				const bool afterDof{ useMaterial && renderer.materialAfterDof };
				if (afterDof ? !wantTranslucentAfterDof : !wantTranslucent)
				{
					continue;
				}
				packet.state.viewConstants = afterDof ? view.GetViewConstantsUnjittered() : view.GetViewConstants();
				packet.SetPushConstants(push);
				view.AddDrawPacket(afterDof ? DrawListTags::TranslucentAfterDof : DrawListTags::Translucent, std::move(packet));
			}
		}
	}
}
