#include <ZnRenderer/TerrainErosionBake.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <Passes/TerrainErosion.CsTerrainErosionDroplets.g.h> // 4 エントリは同じ定数構造体(gErosionCB)を共有
#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainErosion, Info, All);
		constexpr uint32_t kErosionN{ kTerrainRenderSamplesPerNode };
		constexpr uint32_t kErosionQ{ kTerrainRenderQuadsPerNode };
		constexpr size_t kErosionSamples{ static_cast<size_t>(kErosionN) * kErosionN };
		namespace erosiongen = generated::targets::windows_dx12;

		rhi::TextureHandle CreateFieldTexture(rhi::Device& device, const uint32_t width, const uint32_t height,
			const rhi::TextureFormat format, const rhi::TextureUsage usage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = usage;
			desc.debugName = name;
			return device.CreateTexture(desc);
		}

		/** 整数ハッシュ(TerrainErosion.slang / Erosion.cpp と同式。バッチの格子オフセット)。 */
		[[nodiscard]] uint32_t ErosionBatchHash(const uint32_t seed, const uint32_t index, const uint32_t salt) noexcept
		{
			uint32_t h{ seed * 0x9E3779B1u };
			h ^= index * 0x85EBCA77u;
			h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
			h ^= salt * 0x27D4EB2Fu;
			h = (h ^ (h >> 13)) * 0x165667B1u;
			h ^= h >> 16;
			return h;
		}

		/** 1 軸ぶん: 出発領域 [o+reach, o+reach+jitter) ∩ [0, extent−1) が空でない箱の最初の原点と個数。 */
		void PlanAxis(const uint32_t extent, const uint32_t offset, const uint32_t boxSize, const uint32_t reach, const uint32_t jitter,
			int32_t& outOrigin, uint32_t& outCount) noexcept
		{
			outOrigin = 0;
			outCount = 0;
			const int32_t last{ static_cast<int32_t>(extent) - 1 };
			for (int32_t o = static_cast<int32_t>(offset) - static_cast<int32_t>(boxSize); o + static_cast<int32_t>(reach) < last; o += static_cast<int32_t>(boxSize))
			{
				const int32_t a{ (std::max)(o + static_cast<int32_t>(reach), 0) };
				const int32_t b{ (std::min)(o + static_cast<int32_t>(reach + jitter), last) };
				if (b <= a)
				{
					continue;
				}
				if (outCount == 0)
				{
					outOrigin = o;
				}
				++outCount;
			}
		}

		/** 共通の定数(パラメータ + 場の寸法)。パスごとの SRV/UAV は呼び側が上書きする。 */
		erosiongen::gErosionCB MakeConstants(const TerrainErosionParams& p, const uint32_t width, const uint32_t height,
			const float spacing, const float heightUnit)
		{
			erosiongen::gErosionCB c{};
			c.fieldSrv = 0xFFFFFFFFu;
			c.fieldUav = 0xFFFFFFFFu;
			c.width = width;
			c.height = height;
			c.spacing = spacing;
			c.seed = p.seed;
			c.maxLifetime = p.maxLifetime;
			c.erosionRadius = p.erosionRadius;
			c.inertia = p.inertia;
			c.sedimentCapacityFactor = p.sedimentCapacityFactor;
			c.minSedimentCapacity = p.minSedimentCapacity;
			c.depositSpeed = p.depositSpeed;
			c.erodeSpeed = p.erodeSpeed;
			c.evaporateSpeed = p.evaporateSpeed;
			c.gravity = p.gravity;
			c.initialWater = p.initialWater;
			c.initialSpeed = p.initialSpeed;
			c.thermalTalusTan = p.thermalTalusTan;
			c.thermalRate = p.thermalRate;
			c.heightUnit = heightUnit;
			c.beforeSrv = 0xFFFFFFFFu;
			c.deltaUav = 0xFFFFFFFFu;
			return c;
		}
	}

	TerrainErosionBake::TerrainErosionBake(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _uploads{ uploads }
	{
		const auto make{ [&](const char* entry, const char8_t* name) {
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.TerrainErosion", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		} };
		_dropletsPipeline = make("CsTerrainErosionDroplets", u8"TerrainErosionDroplets");
		_thermalPipeline = make("CsTerrainErosionThermal", u8"TerrainErosionThermal");
		_toDeltaPipeline = make("CsTerrainErosionToDelta", u8"TerrainErosionToDelta");
	}

	TerrainErosionBake::~TerrainErosionBake()
	{
		DestroyTextures();
	}

	void TerrainErosionBake::DestroyTextures()
	{
		// Begin で積んだアップロード(field/before)が Flush 前に残っていると、Flush が破棄済みハンドルへコピーする。
		// 破棄の前に未 Flush の要求を落とす。
		for (rhi::TextureHandle* const t : { &_field[0], &_field[1], &_before, &_delta })
		{
			if (t->IsValid())
			{
				_uploads.CancelPendingTexture(*t);
				_device.DestroyTexture(*t);
			}
			*t = {};
		}
		_fieldSrv[0] = _fieldSrv[1] = _beforeSrv = 0xFFFFFFFFu;
		_terrain = nullptr;
		_state = BakeState{};
		++_serial;
		_readbackDone = false;
		_deltaCpu.clear();
		_afterCpu.clear();
	}

	void TerrainErosionBake::GatherGlobalField(const Span<const float> lod0Heights, const uint32_t sectorsX, const uint32_t sectorsZ, std::vector<float>& out)
	{
		const uint32_t width{ sectorsX * kErosionQ + 1 }, height{ sectorsZ * kErosionQ + 1 };
		out.assign(static_cast<size_t>(width) * height, 0.0f);
		for (uint32_t sz = 0; sz < sectorsZ; ++sz)
		{
			for (uint32_t sx = 0; sx < sectorsX; ++sx)
			{
				const size_t ordinal{ static_cast<size_t>(sz) * sectorsX + sx };
				const float* src{ lod0Heights.data() + ordinal * kErosionSamples };
				for (uint32_t j = 0; j < kErosionN; ++j)
				{
					std::memcpy(out.data() + static_cast<size_t>(sz * kErosionQ + j) * width + sx * kErosionQ, src + static_cast<size_t>(j) * kErosionN, kErosionN * sizeof(float));
				}
			}
		}
	}

	bool TerrainErosionBake::Begin(const TerrainRenderResource& terrain, const Span<const float> lod0Heights,
		const TerrainErosionParams& params, const float heightUnit)
	{
		// ゲーム側(エディタのベイク操作)が描画側の実体を直接作り替える入口。描画中は契約違反・それ以外は窓外として数える。
		RenderSceneWriteGate::NoteWrite(u8"TerrainErosionBake::Begin");
		End();
		const uint32_t sectorsX{ terrain.SectorsX() }, sectorsZ{ terrain.SectorsZ() };
		const size_t sectorCount{ static_cast<size_t>(sectorsX) * sectorsZ };
		if (sectorCount == 0 || lod0Heights.size() < sectorCount * kErosionSamples)
		{
			ZEN_LOG(LogTerrainErosion, Warning, u8"TerrainErosionBake::Begin: LOD0 高さが不足(sectors={S} floats={F})",
				static_cast<uint32_t>(sectorCount), static_cast<uint32_t>(lod0Heights.size()));
			return false;
		}
		_terrain = &terrain;
		_params = params;
		_heightUnit = heightUnit > 0.0f ? heightUnit : 0.01f;
		_sectorsX = sectorsX;
		_sectorsZ = sectorsZ;
		_width = sectorsX * kErosionQ + 1;
		_height = sectorsZ * kErosionQ + 1;

		std::vector<float> field{};
		GatherGlobalField(lod0Heights, sectorsX, sectorsZ, field);
		const Span<const std::byte> fieldBytes{ reinterpret_cast<const std::byte*>(field.data()), field.size() * sizeof(float) };
		constexpr rhi::TextureUsage kRw{ rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess
			| rhi::TextureUsage::CopySource | rhi::TextureUsage::CopyDestination };
		_field[0] = CreateFieldTexture(_device, _width, _height, rhi::TextureFormat::R32_Float, kRw, u8"TerrainErosionField0");
		_field[1] = CreateFieldTexture(_device, _width, _height, rhi::TextureFormat::R32_Float, kRw, u8"TerrainErosionField1");
		_before = CreateFieldTexture(_device, _width, _height, rhi::TextureFormat::R32_Float,
			rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination, u8"TerrainErosionBefore");
		_delta = CreateFieldTexture(_device, _width, _height, rhi::TextureFormat::R16_Sint, kRw, u8"TerrainErosionDelta");
		_fieldSrv[0] = _device.GetSrvIndex(_field[0]);
		_fieldSrv[1] = _device.GetSrvIndex(_field[1]);
		_beforeSrv = _device.GetSrvIndex(_before);
		_uploads.UploadTexture(_field[0], 0, 0, fieldBytes);
		_uploads.UploadTexture(_before, 0, 0, fieldBytes);
		// アップロード済みは SRV 状態、未使用は Undefined から(TerrainEditSession と同じ import 規約)。
		_state = BakeState{};
		_state.fieldReady[0] = true;
		_state.phase = _params.dropletCount > 0 ? Phase::Droplets : (_params.thermalIterations > 0 ? Phase::Thermal : Phase::ToDelta);
		ZEN_LOG(LogTerrainErosion, Info, u8"侵食ベイク開始: {W}x{H} droplets={D} thermal={T}", _width, _height, _params.dropletCount, _params.thermalIterations);
		return true;
	}

	bool TerrainErosionBake::Begin(TerrainGenerationRef hold, const Span<const float> lod0Heights,
		const TerrainErosionParams& params, const float heightUnit)
	{
		if (!hold)
		{
			return false;
		}
		const TerrainRenderResource& terrain{ *hold.Get() };
		if (!Begin(terrain, lod0Heights, params, heightUnit))
		{
			return false;
		}
		_hold = std::move(hold);
		return true;
	}

	void TerrainErosionBake::End()
	{
		DestroyTextures();
		_hold.Reset();
	}

	TerrainErosionBake::DropletBatchPlan TerrainErosionBake::PlanBatch(const uint32_t width, const uint32_t height,
		const TerrainErosionParams& params, const uint32_t batchIndex)
	{
		DropletBatchPlan plan{};
		const uint32_t radius{ std::clamp(params.erosionRadius, 1u, kMaxBrushRadius) };
		plan.reach = params.maxLifetime + radius + 2u;
		plan.jitter = (std::max)(plan.reach, 16u);
		plan.boxSize = 2u * plan.reach + plan.jitter;
		const uint32_t offsetX{ ErosionBatchHash(params.seed, batchIndex, 3) % plan.boxSize };
		const uint32_t offsetZ{ ErosionBatchHash(params.seed, batchIndex, 4) % plan.boxSize };
		PlanAxis(width, offsetX, plan.boxSize, plan.reach, plan.jitter, plan.boxOriginX, plan.boxesX);
		PlanAxis(height, offsetZ, plan.boxSize, plan.reach, plan.jitter, plan.boxOriginZ, plan.boxesZ);
		const uint32_t full{ plan.jitter * plan.jitter };
		for (uint32_t bz = 0; bz < plan.boxesZ; ++bz)
		{
			const int32_t oz{ plan.boxOriginZ + static_cast<int32_t>(bz * plan.boxSize) };
			const int32_t z0{ (std::max)(oz + static_cast<int32_t>(plan.reach), 0) };
			const int32_t z1{ (std::min)(oz + static_cast<int32_t>(plan.reach + plan.jitter), static_cast<int32_t>(height) - 1) };
			for (uint32_t bx = 0; bx < plan.boxesX; ++bx)
			{
				const int32_t ox{ plan.boxOriginX + static_cast<int32_t>(bx * plan.boxSize) };
				const int32_t x0{ (std::max)(ox + static_cast<int32_t>(plan.reach), 0) };
				const int32_t x1{ (std::min)(ox + static_cast<int32_t>(plan.reach + plan.jitter), static_cast<int32_t>(width) - 1) };
				if (x1 <= x0 || z1 <= z0)
				{
					continue;
				}
				const uint32_t area{ static_cast<uint32_t>(x1 - x0) * static_cast<uint32_t>(z1 - z0) };
				plan.dropletCount += (kDropletsPerBox * area + full / 2u) / full;
			}
		}
		return plan;
	}

	float TerrainErosionBake::Progress() const noexcept
	{
		switch (_state.phase)
		{
		case Phase::Idle: return 0.0f;
		case Phase::Droplets: return _params.dropletCount > 0 ? static_cast<float>(_state.dropletsDone) / static_cast<float>(_params.dropletCount) * 0.95f : 0.0f;
		case Phase::Thermal: return _params.thermalIterations > 0
			? 0.95f + 0.04f * static_cast<float>(_state.thermalDone) / static_cast<float>(_params.thermalIterations) : 0.95f;
		case Phase::ToDelta: return 0.99f;
		case Phase::Complete: return 1.0f;
		}
		return 0.0f;
	}

	void TerrainErosionBake::AddPasses(RenderGraph& graph, const uint64_t frameIndex)
	{
		if (_state.phase == Phase::Idle || _state.phase == Phase::Complete || _terrain == nullptr)
		{
			return;
		}
		// CollectDrawLists がビューごとに呼ぶので、フレームで最初のグラフだけが積む(TerrainFeature と同じ FrameGate)。
		if (!_passGate.Begin(frameIndex))
		{
			return;
		}
		AddPasses(graph);
	}

	void TerrainErosionBake::AddPasses(RenderGraph& graph)
	{
		if (_state.phase == Phase::Idle || _state.phase == Phase::Complete || _terrain == nullptr)
		{
			return;
		}
		// 進行は作業コピーで記録し、グラフが**実行されたとき**に確定する。記録だけで捨てたグラフでは何も進まない =
		// 次に積むグラフが同じバッチから積み直す(バッチの格子と液滴 index は状態から決まるので結果は同じ)。
		BakeState work{ _state };
		rhi::Device* const device{ &_device };
		const uint32_t groupsX{ (_width + 7) / 8 }, groupsY{ (_height + 7) / 8 };
		// import は 1 グラフ 1 回(同じテクスチャを複数パスで使う)。final = SrvPixel なので実行後は SrvPixel。
		RGTextureHandle fieldHandles[2]{};
		const auto importField{ [&](uint32_t i) -> RGTextureHandle {
			if (!fieldHandles[i].IsValid())
			{
				fieldHandles[i] = graph.ImportTexture(u8"TerrainErosionField", _field[i], _device.GetTextureDesc(_field[i]),
					work.fieldReady[i] ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel);
				work.fieldReady[i] = true;
			}
			return fieldHandles[i];
		} };
		const erosiongen::gErosionCB base{ MakeConstants(_params, _width, _height, _terrain->SampleSpacing(), _heightUnit) };

		if (work.phase == Phase::Droplets)
		{
			// ---- (a) 液滴: 排他箱のバッチ(1 フレーム kDropletsPerFrame 個 / kMaxBatchesPerFrame バッチまで)----
			const RGTextureHandle field{ importField(work.fieldIndex) };
			uint32_t dropletsThisFrame{ 0 };
			for (uint32_t b = 0; b < kMaxBatchesPerFrame && dropletsThisFrame < kDropletsPerFrame && work.dropletsDone < _params.dropletCount; ++b)
			{
				const DropletBatchPlan plan{ PlanBatch(_width, _height, _params, work.batchIndex) };
				erosiongen::gErosionCB constants{ base };
				constants.dropletBase = work.dropletSlots; // 箱 t の k 番目 = base + t·kDropletsPerBox + k(バッチ間で index が重ならない)
				constants.dropletsPerBox = kDropletsPerBox;
				constants.boxOriginX = plan.boxOriginX;
				constants.boxOriginZ = plan.boxOriginZ;
				constants.boxesX = plan.boxesX;
				constants.boxesZ = plan.boxesZ;
				constants.boxSize = plan.boxSize;
				constants.reach = plan.reach;
				constants.jitter = plan.jitter;
				++work.batchIndex;
				const uint32_t boxCount{ plan.boxesX * plan.boxesZ };
				if (boxCount == 0 || plan.dropletCount == 0)
				{
					continue;
				}
				struct DropletData final { RGTextureUAV field{}; };
				const rhi::PipelineHandle pipeline{ _dropletsPipeline };
				(void)graph.AddComputePass<DropletData>(u8"TerrainErosionDroplets",
					[&](ComputePassBuilder& builder, DropletData& data)
					{
						data.field = builder.Write(graph.CreateUAV(field));
					},
					[device, pipeline, constants, boxCount](const RenderGraphRegistry& registry, const DropletData& data, rhi::CommandContext& ctx) mutable
					{
						constants.fieldUav = registry.GetUavIndex(data.field);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch((boxCount + 15) / 16, 1, 1);
					});
				work.dropletsDone += plan.dropletCount;
				work.dropletSlots += boxCount * kDropletsPerBox;
				dropletsThisFrame += plan.dropletCount;
			}
			if (work.dropletsDone >= _params.dropletCount)
			{
				work.phase = _params.thermalIterations > 0 ? Phase::Thermal : Phase::ToDelta; // 次の相は次のグラフから
			}
		}
		else if (work.phase == Phase::Thermal)
		{
			// ---- (c) 熱侵食(1 フレーム kMaxThermalIterationsPerFrame 反復まで。ダブルバッファ)----
			for (uint32_t i = 0; i < kMaxThermalIterationsPerFrame && work.thermalDone < _params.thermalIterations; ++i, ++work.thermalDone)
			{
				const uint32_t src{ work.fieldIndex }, dst{ 1u - work.fieldIndex };
				erosiongen::gErosionCB constants{ base };
				constants.fieldSrv = _fieldSrv[src];
				const RGTextureHandle srcHandle{ importField(src) };
				const RGTextureHandle dstHandle{ importField(dst) };
				struct ThermalData final { RGTextureSRV src{}; RGTextureUAV dst{}; };
				const rhi::PipelineHandle pipeline{ _thermalPipeline };
				(void)graph.AddComputePass<ThermalData>(u8"TerrainErosionThermal",
					[&](ComputePassBuilder& builder, ThermalData& data)
					{
						data.src = builder.Read(graph.CreateSRV(srcHandle), rhi::PipelineAccess::SrvCompute);
						data.dst = builder.Write(graph.CreateUAV(dstHandle));
					},
					[device, pipeline, constants, groupsX, groupsY](const RenderGraphRegistry& registry, const ThermalData& data, rhi::CommandContext& ctx) mutable
					{
						constants.fieldUav = registry.GetUavIndex(data.dst);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch(groupsX, groupsY, 1);
					});
				work.fieldIndex = dst;
			}
			if (work.thermalDone >= _params.thermalIterations)
			{
				work.phase = Phase::ToDelta;
			}
		}
		else if (work.phase == Phase::ToDelta)
		{
			// ---- (d) 後 − 前 → int16 ----
			erosiongen::gErosionCB constants{ base };
			constants.fieldSrv = _fieldSrv[work.fieldIndex];
			constants.beforeSrv = _beforeSrv;
			const RGTextureHandle after{ importField(work.fieldIndex) };
			const RGTextureHandle before{ graph.ImportTexture(u8"TerrainErosionBefore", _before, _device.GetTextureDesc(_before),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle delta{ graph.ImportTexture(u8"TerrainErosionDelta", _delta, _device.GetTextureDesc(_delta),
				work.deltaReady ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
			work.deltaReady = true;
			struct DeltaData final { RGTextureSRV after{}; RGTextureSRV before{}; RGTextureUAV delta{}; };
			const rhi::PipelineHandle pipeline{ _toDeltaPipeline };
			(void)graph.AddComputePass<DeltaData>(u8"TerrainErosionToDelta",
				[&](ComputePassBuilder& builder, DeltaData& data)
				{
					data.after = builder.Read(graph.CreateSRV(after), rhi::PipelineAccess::SrvCompute);
					data.before = builder.Read(graph.CreateSRV(before), rhi::PipelineAccess::SrvCompute);
					data.delta = builder.Write(graph.CreateUAV(delta));
				},
				[device, pipeline, constants, groupsX, groupsY](const RenderGraphRegistry& registry, const DeltaData& data, rhi::CommandContext& ctx) mutable
				{
					constants.deltaUav = registry.GetUavIndex(data.delta);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(groupsX, groupsY, 1);
				});
			work.phase = Phase::Complete;
		}

		// 実行後に確定(Execute の末尾 = 全バッチ提出後)。途中で End/Begin されていたら捨てる。
		graph.AddPostExecute([this, work, serial = _serial](const RenderGraph&)
			{
				if (serial != _serial)
				{
					return;
				}
				const bool completed{ work.phase == Phase::Complete && _state.phase != Phase::Complete };
				_state = work;
				if (completed)
				{
					ZEN_LOG(LogTerrainErosion, Info, u8"侵食ベイク: GPU パス提出完了(droplets={D})", _state.dropletsDone);
				}
			});
	}

	std::vector<std::byte> TerrainErosionBake::ReadbackTexture(const rhi::TextureHandle texture, const uint32_t bytesPerPixel)
	{
		// 未 Flush のアップロードが残っていると SrvPixel での import が実体と食い違う。Flush は自前のコンテキストで
		// 記録・提出するだけなので、読み戻しの前に流してよい。
		_uploads.Flush();
		const rhi::TextureDesc& desc{ _device.GetTextureDesc(texture) };
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(texture, 0) };
		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = layout.totalBytes;
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"TerrainErosionReadback";
		const rhi::BufferHandle readback{ _device.CreateBuffer(readbackDesc) };
		{
			RenderGraphResourcePool pool{ _device };
			RenderGraph graph{ _device, pool };
			const RGTextureHandle src{ graph.ImportTexture(u8"TerrainErosionReadSrc", texture, desc,
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGBufferHandle dst{ graph.ImportBuffer(u8"TerrainErosionReadDst", readback, readbackDesc,
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData final { RGTextureSRV src{}; };
			(void)graph.AddComputePass<CopyData>(u8"TerrainErosionReadback",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.src = builder.Read(graph.CreateSRV(src), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(dst, rhi::PipelineAccess::CopyDst);
				},
				[readback, src](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(src), 0, 0);
				});
			graph.Compile();
			const rhi::SyncPoint sync{ graph.Execute() };
			_device.WaitCpu(sync);
		}
		std::vector<std::byte> pixels(static_cast<size_t>(desc.width) * desc.height * bytesPerPixel);
		const std::byte* mapped{ static_cast<const std::byte*>(_device.GetMappedAddress(readback)) };
		for (uint32_t y = 0; y < desc.height; ++y)
		{
			std::memcpy(pixels.data() + static_cast<size_t>(y) * desc.width * bytesPerPixel,
				mapped + static_cast<size_t>(y) * layout.rowPitchInBytes, static_cast<size_t>(desc.width) * bytesPerPixel);
		}
		_device.DestroyBuffer(readback);
		return pixels;
	}

	bool TerrainErosionBake::EnsureReadback()
	{
		if (_state.phase != Phase::Complete)
		{
			return false;
		}
		if (_readbackDone)
		{
			return true;
		}
		// ここから先はゲーム側が GPU 作業を直接発行して CPU で待つ(即時の読み戻し)。sim と描画を重ねる段では
		// 「描画側が手持ちのフレームを処理し終えるまで待つ」バリアの内側で行う操作 = 窓外として見えるようにしておく。
		RenderSceneWriteGate::NoteWrite(u8"TerrainErosionBake::EnsureReadback");
		const size_t count{ static_cast<size_t>(_width) * _height };
		const std::vector<std::byte> deltaBytes{ ReadbackTexture(_delta, 2) };
		_deltaCpu.resize(count);
		std::memcpy(_deltaCpu.data(), deltaBytes.data(), count * sizeof(int16_t));
		const std::vector<std::byte> afterBytes{ ReadbackTexture(_field[_state.fieldIndex], 4) };
		_afterCpu.resize(count);
		std::memcpy(_afterCpu.data(), afterBytes.data(), count * sizeof(float));
		_readbackDone = true;
		return true;
	}

	template<class T>
	void TerrainErosionBake::SliceSector(const std::vector<T>& field, const uint32_t sectorX, const uint32_t sectorZ, std::vector<T>& out) const
	{
		out.resize(kErosionSamples);
		for (uint32_t j = 0; j < kErosionN; ++j)
		{
			std::memcpy(out.data() + static_cast<size_t>(j) * kErosionN,
				field.data() + static_cast<size_t>(sectorZ * kErosionQ + j) * _width + sectorX * kErosionQ, kErosionN * sizeof(T));
		}
	}

	bool TerrainErosionBake::ReadbackSectorDelta(const uint32_t sectorX, const uint32_t sectorZ, std::vector<int16_t>& out)
	{
		if (sectorX >= _sectorsX || sectorZ >= _sectorsZ || !EnsureReadback())
		{
			return false;
		}
		SliceSector(_deltaCpu, sectorX, sectorZ, out);
		return true;
	}

	bool TerrainErosionBake::ReadbackSectorHeights(const uint32_t sectorX, const uint32_t sectorZ, std::vector<float>& out)
	{
		if (sectorX >= _sectorsX || sectorZ >= _sectorsZ || !EnsureReadback())
		{
			return false;
		}
		SliceSector(_afterCpu, sectorX, sectorZ, out);
		return true;
	}
}
