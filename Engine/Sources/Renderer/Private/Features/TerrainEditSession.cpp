#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainSlopeGradientSqThresholds / kTerrainCurvatureRange(純関数の定数。I/O なし)
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <Passes/TerrainEditCompose.CsTerrainEditCompose.g.h>
#include <Passes/TerrainEditDownsample.CsTerrainEditDownsample.g.h>
#include <Passes/TerrainWorldDataGen.CsTerrainWorldDataGen.g.h>
#include <Passes/TerrainBrushApply.CsTerrainBrushApply.g.h>
#include <ZnCore/Math/Vector4.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainEdit, Info, All);
		constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(kN) * kN };
		constexpr uint32_t kInvalid{ 0xFFFFFFFFu };
		constexpr float kMaxBrushRadiusSectors{ 4.0f }; // ブラシ半径の上限(セクタ辺長の倍数)
		namespace gen = generated::targets::windows_dx12;

		rhi::TextureHandle CreateSectorTexture(rhi::Device& device, const rhi::TextureFormat format, const rhi::TextureUsage usage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kN;
			desc.height = kN;
			desc.format = format;
			desc.usage = usage;
			desc.debugName = name;
			return device.CreateTexture(desc);
		}
	}

	TerrainEditSession::TerrainEditSession(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders,
		PsoCache& psoCache, TerrainFeature& terrainFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _terrainFeature{ terrainFeature }
	{
		rhi::ComputePipelineDesc compose{};
		compose.computeShader = shaders.GetBytecode("Passes.TerrainEditCompose", "CsTerrainEditCompose");
		compose.debugName = u8"TerrainEditCompose";
		_composePipeline = psoCache.GetOrCreate(compose);
		rhi::ComputePipelineDesc down{};
		down.computeShader = shaders.GetBytecode("Passes.TerrainEditDownsample", "CsTerrainEditDownsample");
		down.debugName = u8"TerrainEditDownsample";
		_downsamplePipeline = psoCache.GetOrCreate(down);
		rhi::ComputePipelineDesc wd{};
		wd.computeShader = shaders.GetBytecode("Passes.TerrainWorldDataGen", "CsTerrainWorldDataGen");
		wd.debugName = u8"TerrainWorldDataGen";
		_worldDataPipeline = psoCache.GetOrCreate(wd);
		rhi::ComputePipelineDesc brush{};
		brush.computeShader = shaders.GetBytecode("Passes.TerrainBrushApply", "CsTerrainBrushApply");
		brush.debugName = u8"TerrainBrushApply";
		_brushPipeline = psoCache.GetOrCreate(brush);

		// 傾斜のしきい値表(cook と同じ表 = 同じ整数)。
		const Span<const float> thresholds{ TerrainSlopeGradientSqThresholds() };
		rhi::BufferDesc desc{};
		desc.sizeInBytes = thresholds.size() * sizeof(float);
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		desc.debugName = u8"TerrainSlopeThresholds";
		_slopeThresholds = device.CreateBuffer(desc);
		uploads.UploadBuffer(_slopeThresholds, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(thresholds.data()), desc.sizeInBytes });
		_slopeThresholdsSrv = device.GetSrvIndex(_slopeThresholds);
	}

	TerrainEditSession::~TerrainEditSession()
	{
		DestroySectors();
		DestroyMask();
		if (_slopeThresholds.IsValid())
		{
			_device.DestroyBuffer(_slopeThresholds);
		}
	}

	void TerrainEditSession::DestroyMask()
	{
		if (_maskTexture.IsValid())
		{
			_uploads.CancelPendingTexture(_maskTexture);
			_device.DestroyTexture(_maskTexture);
			_maskTexture = {};
		}
		_maskSrv = kInvalid;
		_maskWidth = _maskHeight = 0;
	}

	void TerrainEditSession::SetBrushMask(const Span<const uint8_t> data, const uint32_t width, const uint32_t height)
	{
		RenderSceneWriteGate::NoteWrite(u8"TerrainEditSession::SetBrushMask");
		DestroyMask();
		if (data.empty() || width == 0 || height == 0 || data.size() < static_cast<size_t>(width) * height)
		{
			return;
		}
		rhi::TextureCreateDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = rhi::TextureFormat::R8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"TerrainBrushMask";
		_maskTexture = _device.CreateTexture(desc);
		_maskSrv = _device.GetSrvIndex(_maskTexture);
		_maskWidth = width;
		_maskHeight = height;
		_uploads.UploadTexture(_maskTexture, 0, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(data.data()), static_cast<size_t>(width) * height });
	}

	void TerrainEditSession::BeginStroke()
	{
		for (Sector& sector : _sectors)
		{
			sector.strokeSnapshotted = false;
		}
	}

	void TerrainEditSession::DestroySectors()
	{
		DrainComposedReadbacks(); // コピー元(composed)を壊す前に、走っている非同期の読み戻しを終わらせる
		for (Sector& sector : _sectors)
		{
			// 同フレームで積んだアップロード(Begin / UploadDelta / SetInitialDelta)が Flush 前に残っていると、
			// Flush が破棄済みハンドルへコピーする。破棄の前に未 Flush の要求を落とす。
			for (const rhi::TextureHandle texture : { sector.base, sector.delta, sector.composed, sector.strokeStart })
			{
				if (texture.IsValid())
				{
					_uploads.CancelPendingTexture(texture);
					_device.DestroyTexture(texture);
				}
			}
		}
		_sectors.clear();
		_lod0Heights.clear();
		_base.clear();
		_baseAdjust.clear();
		_dirtySectors.clear();
		_pendingStrokes.clear();
		_touchedSectors.clear();
		_terrain = nullptr;
		_sectorsX = _sectorsZ = 0;
	}

	bool TerrainEditSession::Begin(const TerrainRenderResource& terrain, const Span<const float> lod0Heights,
		const float heightAlpha, const float heightUnit)
	{
		End();
		const uint32_t sectorsX{ terrain.SectorsX() }, sectorsZ{ terrain.SectorsZ() };
		const size_t sectorCount{ static_cast<size_t>(sectorsX) * sectorsZ };
		if (sectorCount == 0 || lod0Heights.size() < sectorCount * kSamples)
		{
			ZEN_LOG(LogTerrainEdit, Warning, u8"TerrainEditSession::Begin: LOD0 高さが不足(sectors={S} floats={F})",
				static_cast<uint32_t>(sectorCount), static_cast<uint32_t>(lod0Heights.size()));
			return false;
		}
		_terrain = &terrain;
		_sectorsX = sectorsX;
		_sectorsZ = sectorsZ;
		_heightAlpha = heightAlpha;
		_heightUnit = heightUnit;
		_sectors.resize(sectorCount);
		_lod0Heights.assign(lod0Heights.begin(), lod0Heights.begin() + sectorCount * kSamples);
		_base = _lod0Heights;
		_baseAdjust.assign(sectorCount * kSamples, 0.0f);
		const std::vector<int16_t> zeroDelta(kSamples, 0);
		for (size_t s = 0; s < sectorCount; ++s)
		{
			Sector& sector{ _sectors[s] };
			sector.base = CreateSectorTexture(_device, rhi::TextureFormat::R32_Float,
				rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination, u8"TerrainEditBase");
			sector.delta = CreateSectorTexture(_device, rhi::TextureFormat::R16_Sint,
				rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource | rhi::TextureUsage::CopyDestination,
				u8"TerrainEditDelta");
			sector.composed = CreateSectorTexture(_device, rhi::TextureFormat::R32_Float,
				rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource, u8"TerrainEditComposed");
			sector.strokeStart = CreateSectorTexture(_device, rhi::TextureFormat::R16_Sint,
				rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess, u8"TerrainEditStrokeStart");
			sector.baseSrv = _device.GetSrvIndex(sector.base);
			sector.deltaSrv = _device.GetSrvIndex(sector.delta);
			sector.composedSrv = _device.GetSrvIndex(sector.composed);
			_uploads.UploadTexture(sector.base, 0, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(lod0Heights.data() + s * kSamples), kSamples * sizeof(float) });
			_uploads.UploadTexture(sector.delta, 0, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(zeroDelta.data()), kSamples * sizeof(int16_t) });
			sector.deltaUploaded = true;
			_dirtySectors.push_back(static_cast<uint32_t>(s)); // 初回は全セクタを合成(隣接読みの前提)
		}
		return true;
	}

	bool TerrainEditSession::Begin(TerrainGenerationRef hold, const Span<const float> lod0Heights,
		const float heightAlpha, const float heightUnit)
	{
		if (!hold)
		{
			return false;
		}
		const TerrainRenderResource& terrain{ *hold.Get() };
		if (!Begin(terrain, lod0Heights, heightAlpha, heightUnit))
		{
			return false;
		}
		_hold = std::move(hold);
		return true;
	}

	void TerrainEditSession::End()
	{
		RenderSceneWriteGate::NoteWrite(u8"TerrainEditSession::End");
		_brushPreview.enabled = false;
		DestroySectors();
		_hold.Reset();
	}

	void TerrainEditSession::SetBrushPreview(const TerrainBrushPreview& preview)
	{
		RenderSceneWriteGate::NoteWrite(u8"TerrainEditSession::SetBrushPreview");
		_brushPreview = preview;
	}

	bool TerrainEditSession::BrushPreviewWorldData(TerrainWorldDataGpu& out) const
	{
		if (_terrain == nullptr || !_terrain->WorldData().IsValid())
		{
			return false;
		}
		out = _terrain->WorldData();
		out.originX += _brushPreview.translation.GetX();
		out.originZ += _brushPreview.translation.GetZ();
		out.heightOffset += _brushPreview.translation.GetY();
		return true;
	}

	TerrainEditSession::Sector* TerrainEditSession::SectorAt(const int32_t sx, const int32_t sz) noexcept
	{
		if (sx < 0 || sz < 0 || static_cast<uint32_t>(sx) >= _sectorsX || static_cast<uint32_t>(sz) >= _sectorsZ)
		{
			return nullptr;
		}
		return &_sectors[static_cast<size_t>(sz) * _sectorsX + static_cast<size_t>(sx)];
	}

	void TerrainEditSession::UploadDelta(const uint32_t sectorX, const uint32_t sectorZ, const Span<const int16_t> delta)
	{
		if (!UploadDeltaTexture(sectorX, sectorZ, delta))
		{
			return;
		}
		// Undo/Redo の上書きは「触ったセクタ」= 次の読み戻しで物理/CPU 高さも追従させる。
		const uint32_t index{ sectorZ * _sectorsX + sectorX };
		if (std::find(_touchedSectors.begin(), _touchedSectors.end(), index) == _touchedSectors.end())
		{
			_touchedSectors.push_back(index);
		}
	}

	bool TerrainEditSession::UploadDeltaTexture(const uint32_t sectorX, const uint32_t sectorZ, const Span<const int16_t> delta)
	{
		Sector* sector{ SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) };
		if (sector == nullptr || delta.size() < kSamples)
		{
			return false;
		}
		_uploads.UploadTexture(sector->delta, 0, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(delta.data()), kSamples * sizeof(int16_t) });
		MarkSectorDirty(sectorX, sectorZ);
		return true;
	}

	void TerrainEditSession::SetInitialDelta(const uint32_t sectorX, const uint32_t sectorZ, const Span<const int16_t> delta)
	{
		Sector* sector{ SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) };
		if (sector == nullptr || delta.size() < kSamples)
		{
			return;
		}
		const size_t s{ static_cast<size_t>(sectorZ) * _sectorsX + sectorX };
		const float scale{ _heightAlpha * _heightUnit };
		for (size_t i = 0; i < kSamples; ++i)
		{
			const float cooked{ _lod0Heights[s * kSamples + i] };
			_base[s * kSamples + i] = cooked >= 3.0e38f ? cooked : cooked - scale * static_cast<float>(delta[i]);
		}
		UploadBase(s);
		(void)UploadDeltaTexture(sectorX, sectorZ, delta); // cooked と同じ絵 = 読み戻し不要(touched にしない)
	}

	void TerrainEditSession::AdjustBase(const uint32_t sectorX, const uint32_t sectorZ, const Span<const float> offsets)
	{
		if (SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) == nullptr || offsets.size() < kSamples)
		{
			return;
		}
		const size_t s{ static_cast<size_t>(sectorZ) * _sectorsX + sectorX };
		for (size_t i = 0; i < kSamples; ++i)
		{
			if (std::isfinite(offsets[i]))
			{
				_baseAdjust[s * kSamples + i] += offsets[i];
			}
		}
		UploadBase(s);
		MarkSectorDirty(sectorX, sectorZ);
		const uint32_t index{ static_cast<uint32_t>(s) };
		if (std::find(_touchedSectors.begin(), _touchedSectors.end(), index) == _touchedSectors.end())
		{
			_touchedSectors.push_back(index);
		}
	}

	void TerrainEditSession::UploadBase(const size_t sectorOrdinal)
	{
		std::vector<float> base(kSamples);
		for (size_t i = 0; i < kSamples; ++i)
		{
			const float b{ _base[sectorOrdinal * kSamples + i] };
			base[i] = b >= 3.0e38f ? b : b + _baseAdjust[sectorOrdinal * kSamples + i]; // 穴は穴のまま
		}
		_uploads.UploadTexture(_sectors[sectorOrdinal].base, 0, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(base.data()), kSamples * sizeof(float) });
	}

	void TerrainEditSession::MarkSectorDirty(const uint32_t sectorX, const uint32_t sectorZ)
	{
		if (SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) == nullptr)
		{
			return;
		}
		const uint32_t index{ sectorZ * _sectorsX + sectorX };
		if (std::find(_dirtySectors.begin(), _dirtySectors.end(), index) == _dirtySectors.end())
		{
			_dirtySectors.push_back(index);
		}
	}

	void TerrainEditSession::ApplyStroke(const TerrainBrushParams& params, const Span<const TerrainBrushStamp> stamps,
		const Vector3f& terrainTranslation)
	{
		RenderSceneWriteGate::NoteWrite(u8"TerrainEditSession::ApplyStroke");
		if (_terrain == nullptr || stamps.empty())
		{
			return;
		}
		const float sectorSize{ _terrain->SectorSizeMeters() };
		const float originX{ _terrain->Origin().GetX() + terrainTranslation.GetX() };
		const float originZ{ _terrain->Origin().GetZ() + terrainTranslation.GetZ() };
		if (!(sectorSize > 0.0f) || !std::isfinite(originX) || !std::isfinite(originZ))
		{
			return;
		}
		PendingStroke stroke{};
		stroke.params = params;
		// 半径は有限の上限へ丸める(巨大値/NaN で floor → int32 が溢れ、数十億セクタを走査しないように)。
		// ブラシはセクタ辺長の数倍を超えて意味を持たない。CS へ渡す値も丸めた方にそろえる。
		const float maxRadius{ sectorSize * kMaxBrushRadiusSectors };
		stroke.params.radius = std::isfinite(params.radius) ? std::clamp(params.radius, 0.0f, maxRadius) : 0.0f;
		stroke.translation = terrainTranslation;
		// 非有限のスタンプは捨てる(CS にも渡さない)。
		const size_t count{ (std::min)(stamps.size(), static_cast<size_t>(kTerrainBrushMaxStampsPerDispatch)) };
		for (size_t i = 0; i < count; ++i)
		{
			const TerrainBrushStamp& stamp{ stamps[i] };
			if (std::isfinite(stamp.x) && std::isfinite(stamp.z) && std::isfinite(stamp.pressure))
			{
				stroke.stamps.push_back(stamp);
			}
		}
		if (stroke.stamps.empty())
		{
			return;
		}
		// 影響セクタ = スタンプ円の AABB が重なるセクタ(共有境界のサンプルは両側に属する)。
		// 範囲は float のまま [0, sectors−1] へ丸めてから整数化する(地形の外は飛ばす)。
		const float radius{ stroke.params.radius };
		const float lastX{ static_cast<float>(_sectorsX - 1) }, lastZ{ static_cast<float>(_sectorsZ - 1) };
		for (const TerrainBrushStamp& stamp : stroke.stamps)
		{
			const float fx0{ std::floor((stamp.x - radius - originX) / sectorSize) }, fx1{ std::floor((stamp.x + radius - originX) / sectorSize) };
			const float fz0{ std::floor((stamp.z - radius - originZ) / sectorSize) }, fz1{ std::floor((stamp.z + radius - originZ) / sectorSize) };
			if (!(fx1 >= 0.0f && fz1 >= 0.0f && fx0 <= lastX && fz0 <= lastZ))
			{
				continue; // 地形の外
			}
			const int32_t sx0{ static_cast<int32_t>(std::clamp(fx0, 0.0f, lastX)) }, sx1{ static_cast<int32_t>(std::clamp(fx1, 0.0f, lastX)) };
			const int32_t sz0{ static_cast<int32_t>(std::clamp(fz0, 0.0f, lastZ)) }, sz1{ static_cast<int32_t>(std::clamp(fz1, 0.0f, lastZ)) };
			for (int32_t sz = sz0; sz <= sz1; ++sz)
				for (int32_t sx = sx0; sx <= sx1; ++sx)
				{
					if (SectorAt(sx, sz) == nullptr) continue;
					const uint32_t index{ static_cast<uint32_t>(sz) * _sectorsX + static_cast<uint32_t>(sx) };
					if (std::find(stroke.sectors.begin(), stroke.sectors.end(), index) == stroke.sectors.end())
					{
						stroke.sectors.push_back(index);
					}
				}
		}
		stroke.snapshot.reserve(stroke.sectors.size());
		for (const uint32_t s : stroke.sectors)
		{
			MarkSectorDirty(s % _sectorsX, s / _sectorsX);
			if (std::find(_touchedSectors.begin(), _touchedSectors.end(), s) == _touchedSectors.end())
			{
				_touchedSectors.push_back(s);
			}
			// 蓄積上限の基準: ストロークで初めて触るセクタは、このディスパッチの先頭で差分を strokeStart へ写す。
			Sector& sector{ _sectors[s] };
			stroke.snapshot.push_back(sector.strokeSnapshotted ? 0u : 1u);
			sector.strokeSnapshotted = true;
		}
		_pendingStrokes.push_back(std::move(stroke));
	}

	RGTextureHandle TerrainEditSession::ImportComposed(RenderGraph& graph, std::unordered_map<uint32_t, RGTextureHandle>& handles, const uint32_t s)
	{
		const auto found{ handles.find(s) };
		if (found != handles.end()) return found->second;
		Sector& sector{ _sectors[s] };
		const rhi::PipelineAccess current{ sector.composedInitialized ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined };
		const RGTextureHandle h{ graph.ImportTexture(u8"TerrainEditComposed", sector.composed,
			_device.GetTextureDesc(sector.composed), current, rhi::PipelineAccess::SrvPixel) };
		if (!sector.composedInitialized)
		{
			// 初期化済みは**実行後**に確定する(記録だけで捨てたグラフの後に SrvPixel で import しない)。
			// セッションが張り直されてセクタ配列が変わっていたらハンドル不一致で何もしない。
			graph.AddPostExecute([this, s, composed = sector.composed](const RenderGraph&)
				{
					if (s < _sectors.size() && _sectors[s].composed == composed)
					{
						_sectors[s].composedInitialized = true;
					}
				});
		}
		handles.emplace(s, h);
		return h;
	}

	void TerrainEditSession::AddBrushPasses(RenderGraph& graph, std::unordered_map<uint32_t, RGTextureHandle>& deltaHandles,
		std::unordered_map<uint32_t, RGTextureHandle>& composedHandles)
	{
		if (_terrain == nullptr || _pendingStrokes.empty())
		{
			return;
		}
		rhi::Device* const device{ &_device };
		const float sectorSize{ _terrain->SectorSizeMeters() };
		for (const PendingStroke& stroke : _pendingStrokes)
		{
			for (size_t sectorOrdinal = 0; sectorOrdinal < stroke.sectors.size(); ++sectorOrdinal)
			{
				const uint32_t s{ stroke.sectors[sectorOrdinal] };
				Sector& sector{ _sectors[s] };
				const uint32_t sx{ s % _sectorsX }, sz{ s / _sectorsX };
				gen::gBrushCB constants{};
				constants.baseSrv = sector.baseSrv;
				// §13.13 選択肢: フォールオフ・形(マスク)・蓄積上限。
				constants.falloff = static_cast<uint32_t>(stroke.params.falloff);
				const bool useMask{ stroke.params.shape != TerrainBrushShape::Circle && _maskTexture.IsValid() };
				constants.shape = useMask ? static_cast<uint32_t>(stroke.params.shape) : 0u;
				constants.maskSrv = useMask ? _maskSrv : kInvalid;
				constants.maskWidth = useMask ? _maskWidth : 0u;
				constants.maskHeight = useMask ? _maskHeight : 0u;
				constants.maskCos = std::cos(stroke.params.maskRotation);
				constants.maskSin = std::sin(stroke.params.maskRotation);
				constants.patternInvScale = stroke.params.patternScale > 0.0f ? 1.0f / stroke.params.patternScale : 0.0f;
				constants.buildup = (std::max)(stroke.params.buildup, 0.0f);
				constants.snapshotStart = sectorOrdinal < stroke.snapshot.size() ? stroke.snapshot[sectorOrdinal] : 0u;
				constants.strokeStartUav = kInvalid; // 記録時に UAV index を入れる
				constants.mode = static_cast<uint32_t>(stroke.params.mode);
				constants.stampCount = static_cast<uint32_t>(stroke.stamps.size());
				constants.sectorOriginX = _terrain->Origin().GetX() + stroke.translation.GetX() + static_cast<float>(sx) * sectorSize;
				constants.sectorOriginZ = _terrain->Origin().GetZ() + stroke.translation.GetZ() + static_cast<float>(sz) * sectorSize;
				constants.spacing = _terrain->SampleSpacing();
				constants.radius = stroke.params.radius;
				constants.hardness = stroke.params.hardness;
				constants.strength = stroke.params.strength;
				constants.targetHeight = stroke.params.targetHeight;
				constants.heightAlpha = stroke.params.heightAlpha;
				constants.heightUnit = stroke.params.heightUnit;
				constants.samples = kN;
				// Smooth: 3×3 セクタの composed(ストローク前の合成高さ)を読む。合成済みのセクタだけ(未合成 = 無い扱い)。
				const bool smooth{ stroke.params.mode == TerrainBrushMode::Smooth };
				uint32_t neighborSrv[9]{};
				RGTextureHandle neighborHandles[9]{};
				bool neighborValid[9]{};
				for (int32_t dz = -1; dz <= 1; ++dz)
				{
					for (int32_t dx = -1; dx <= 1; ++dx)
					{
						const int32_t k{ (dz + 1) * 3 + (dx + 1) };
						neighborSrv[k] = kInvalid;
						const Sector* n{ smooth ? SectorAt(static_cast<int32_t>(sx) + dx, static_cast<int32_t>(sz) + dz) : nullptr };
						if (n != nullptr && n->composedInitialized)
						{
							const uint32_t ns{ static_cast<uint32_t>((static_cast<int32_t>(sz) + dz) * static_cast<int32_t>(_sectorsX) + (static_cast<int32_t>(sx) + dx)) };
							neighborSrv[k] = n->composedSrv;
							neighborHandles[k] = ImportComposed(graph, composedHandles, ns);
							neighborValid[k] = true;
						}
					}
				}
				constants.neighborSrv0 = neighborSrv[0];
				constants.neighborSrv1 = neighborSrv[1];
				constants.neighborSrv2 = neighborSrv[2];
				constants.neighborSrv3 = neighborSrv[3];
				constants.neighborSrv4 = neighborSrv[4];
				constants.neighborSrv5 = neighborSrv[5];
				constants.neighborSrv6 = neighborSrv[6];
				constants.neighborSrv7 = neighborSrv[7];
				constants.neighborSrv8 = neighborSrv[8];
				constants.smoothRadius = static_cast<uint32_t>(TerrainBrushSmoothRadiusFor(stroke.params.radius, _terrain->SampleSpacing()));
				for (size_t i = 0; i < stroke.stamps.size() && i < kTerrainBrushMaxStampsPerDispatch; ++i)
				{
					constants.stamps[i] = Vector4f{ stroke.stamps[i].x, stroke.stamps[i].z, stroke.stamps[i].pressure, 0.0f };
				}
				RGTextureHandle delta{};
				if (const auto found{ deltaHandles.find(s) }; found != deltaHandles.end())
				{
					delta = found->second;
				}
				else
				{
					delta = graph.ImportTexture(u8"TerrainEditDelta", sector.delta, _device.GetTextureDesc(sector.delta),
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
					deltaHandles.emplace(s, delta);
				}
				// strokeStart(蓄積上限の基準)。初回書き込み前は Undefined から import する(composed と同じ扱い)。
				const RGTextureHandle strokeStart{ graph.ImportTexture(u8"TerrainEditStrokeStart", sector.strokeStart,
					_device.GetTextureDesc(sector.strokeStart),
					sector.strokeStartInitialized ? rhi::PipelineAccess::UavCompute : rhi::PipelineAccess::Undefined,
					rhi::PipelineAccess::UavCompute) };
				if (!sector.strokeStartInitialized)
				{
					graph.AddPostExecute([this, s, texture = sector.strokeStart](const RenderGraph&)
						{
							if (s < _sectors.size() && _sectors[s].strokeStart == texture)
							{
								_sectors[s].strokeStartInitialized = true;
							}
						});
				}
				struct BrushData final { RGTextureUAV delta{}; RGTextureUAV strokeStart{}; RGTextureSRV composed[9]{}; };
				const rhi::PipelineHandle pipeline{ _brushPipeline };
				(void)graph.AddComputePass<BrushData>(u8"TerrainBrushApply",
					[&](ComputePassBuilder& builder, BrushData& data)
					{
						data.delta = builder.Write(graph.CreateUAV(delta));
						data.strokeStart = builder.Write(graph.CreateUAV(strokeStart));
						// bindless で読む composed も宣言する(同じグラフの後段の合成が書く = 読み → 書きの順序/バリアを確定)。
						for (uint32_t k = 0; k < 9; ++k)
						{
							if (neighborValid[k])
							{
								data.composed[k] = builder.Read(graph.CreateSRV(neighborHandles[k]), rhi::PipelineAccess::SrvCompute);
							}
						}
					},
					[device, pipeline, constants](const RenderGraphRegistry& registry, const BrushData& data, rhi::CommandContext& ctx) mutable
					{
						constants.deltaUav = registry.GetUavIndex(data.delta);
						constants.strokeStartUav = registry.GetUavIndex(data.strokeStart);
						ctx.SetPipeline(pipeline);
						UploadPassConstants(*device, ctx, constants);
						ctx.Dispatch((kN + 7) / 8, (kN + 7) / 8, 1);
					});
			}
		}
		_pendingStrokes.clear();
	}

	void TerrainEditSession::AddPasses(RenderGraph& graph)
	{
		if (_terrain == nullptr)
		{
			return;
		}
		// ブラシ → 合成(同じグラフ内。delta は RenderGraph が UAV→SRV のバリアを張る)。
		std::unordered_map<uint32_t, RGTextureHandle> deltaHandles{};   // sector → delta(ブラシと合成で共有)
		std::unordered_map<uint32_t, RGTextureHandle> composedHandles{}; // sector → composed(Smooth の読みと合成の書きで共有)
		AddBrushPasses(graph, deltaHandles, composedHandles);
		if (_dirtySectors.empty())
		{
			return;
		}
		const TerrainRenderResource& terrain{ *_terrain };
		const Span<const TerrainNodeRenderResource> nodes{ terrain.Nodes() };
		rhi::Device* const device{ &_device };

		// ---- 対象集合: 合成 = dirty、WorldData = dirty ∪ 4 隣接(ハロ 1)、祖先 = その全て ----
		std::vector<uint32_t> composeSet{ _dirtySectors };
		std::sort(composeSet.begin(), composeSet.end());
		std::vector<uint32_t> worldDataSet{};
		for (const uint32_t s : composeSet)
		{
			const int32_t sx{ static_cast<int32_t>(s % _sectorsX) }, sz{ static_cast<int32_t>(s / _sectorsX) };
			const int32_t offsets[5][2]{ { 0, 0 }, { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
			for (const auto& o : offsets)
			{
				if (SectorAt(sx + o[0], sz + o[1]) != nullptr)
				{
					worldDataSet.push_back(static_cast<uint32_t>((sz + o[1]) * static_cast<int32_t>(_sectorsX) + (sx + o[0])));
				}
			}
		}
		std::sort(worldDataSet.begin(), worldDataSet.end());
		worldDataSet.erase(std::unique(worldDataSet.begin(), worldDataSet.end()), worldDataSet.end());
		_dirtySectors.clear();

		// ---- グラフ内の import(同じテクスチャは 1 回だけ)。ノードの層テクスチャは層ごとの Texture2DArray(ノード = スライス)
		//      なので、import は配列 1 回・読み書きは Slice ビュー(RG はサブリソース単位で状態を追う = 子スライス読み + 親スライス書きも可)。
		std::unordered_map<uint32_t, RGTextureHandle> heightHandles{};    // texture handle → import(層の配列)
		std::unordered_map<uint32_t, RGTextureHandle> slopeHandles{};
		std::unordered_map<uint32_t, RGTextureHandle> curvHandles{};
		const auto importKeyed{ [&](std::unordered_map<uint32_t, RGTextureHandle>& map, uint32_t key,
			rhi::TextureHandle texture, const char8_t* name) -> RGTextureHandle {
			const auto found{ map.find(key) };
			if (found != map.end()) return found->second;
			const RGTextureHandle h{ graph.ImportTexture(name, texture, _device.GetTextureDesc(texture),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			map.emplace(key, h);
			return h;
		} };
		// ノード層の配列 = テクスチャで 1 回(ノードが違っても同じ配列)。delta(セクタごとの 2D)は AddBrushPasses と同じセクタ鍵。
		const auto importNodeTexture{ [&](std::unordered_map<uint32_t, RGTextureHandle>& map, uint32_t /*nodeIndex*/,
			rhi::TextureHandle texture, const char8_t* name) -> RGTextureHandle {
			return importKeyed(map, texture.index, texture, name);
		} };
		const auto sliceOf{ [&](uint32_t nodeIndex) { return RGTextureSubresourceRange::Slice(static_cast<uint16_t>(nodes[nodeIndex].slice)); } };
		const auto lod0Node{ [&](uint32_t s) -> uint32_t {
			return terrain.NodeAt(0, static_cast<int32_t>(s % _sectorsX), static_cast<int32_t>(s / _sectorsX));
		} };

		// ---- (1) 合成: dirty セクタ ----
		for (const uint32_t s : composeSet)
		{
			const uint32_t nodeIndex{ lod0Node(s) };
			if (nodeIndex == kTerrainRenderInvalidNode || !nodes[nodeIndex].height.IsValid()) continue;
			const Sector& sector{ _sectors[s] };
			const RGTextureHandle composed{ ImportComposed(graph, composedHandles, s) };
			const RGTextureHandle height{ importNodeTexture(heightHandles, nodeIndex, nodes[nodeIndex].height, u8"TerrainNodeHeight") };
			gen::gEditComposeCB constants{};
			constants.baseSrv = sector.baseSrv;
			constants.deltaSrv = sector.deltaUploaded ? sector.deltaSrv : kInvalid;
			constants.heightAlpha = _heightAlpha;
			constants.heightUnit = _heightUnit;
			constants.heightOffset = terrain.HeightOffset();
			constants.heightScale = terrain.HeightScale();
			constants.samples = kN;
			struct ComposeData final { RGTextureUAV composed{}; RGTextureUAV height{}; RGTextureSRV delta{}; };
			const rhi::PipelineHandle pipeline{ _composePipeline };
			// delta は同じグラフ内でブラシ CS が書く可能性がある = 読みを宣言して順序/バリアを確定(import は 1 回)。
			const RGTextureHandle deltaHandle{ importKeyed(deltaHandles, s, sector.delta, u8"TerrainEditDelta") };
			(void)graph.AddComputePass<ComposeData>(u8"TerrainEditCompose",
				[&](ComputePassBuilder& builder, ComposeData& data)
				{
					data.composed = builder.Write(graph.CreateUAV(composed));
					data.height = builder.Write(graph.CreateUAV(height, sliceOf(nodeIndex)));
					data.delta = builder.Read(graph.CreateSRV(deltaHandle), rhi::PipelineAccess::SrvCompute);
				},
				[device, pipeline, constants](const RenderGraphRegistry& registry, const ComposeData& data, rhi::CommandContext& ctx) mutable
				{
					constants.composedUav = registry.GetUavIndex(data.composed);
					constants.heightUav = registry.GetUavIndex(data.height);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((kN + 7) / 8, (kN + 7) / 8, 1);
				});
		}

		// ---- (2) WorldData: dirty ∪ 隣接(合成済み composed を読む)----
		// 局所層(Slope/Curvature = ハロ 1)だけをここで再計算する。有限範囲層(Occlusion/距離場)と大域層(Flow)、
		// ペイント/バイオーム層はセッション中は触らない = 再 cook が正本(ProceduralLandscape.md §4.3 / §9 L6・L7)。
		for (const uint32_t s : worldDataSet)
		{
			const uint32_t nodeIndex{ lod0Node(s) };
			if (nodeIndex == kTerrainRenderInvalidNode || !nodes[nodeIndex].slope.IsValid() || !nodes[nodeIndex].curvature.IsValid()) continue;
			const int32_t sx{ static_cast<int32_t>(s % _sectorsX) }, sz{ static_cast<int32_t>(s / _sectorsX) };
			const auto neighbour{ [&](int32_t dx, int32_t dz) -> uint32_t {
				const Sector* n{ SectorAt(sx + dx, sz + dz) };
				return n != nullptr ? static_cast<uint32_t>((sz + dz) * static_cast<int32_t>(_sectorsX) + (sx + dx)) : kInvalid;
			} };
			const uint32_t ns[4]{ neighbour(-1, 0), neighbour(1, 0), neighbour(0, -1), neighbour(0, 1) };
			struct WorldDataData final
			{
				RGTextureSRV center{};
				RGTextureSRV neighbours[4]{};
				RGTextureUAV slope{};
				RGTextureUAV curvature{};
			};
			const RGTextureHandle center{ ImportComposed(graph, composedHandles, s) };
			RGTextureHandle neighbourHandles[4]{};
			for (uint32_t k = 0; k < 4; ++k) if (ns[k] != kInvalid) neighbourHandles[k] = ImportComposed(graph, composedHandles, ns[k]);
			const RGTextureHandle slope{ importNodeTexture(slopeHandles, nodeIndex, nodes[nodeIndex].slope, u8"TerrainNodeSlope") };
			const RGTextureHandle curvature{ importNodeTexture(curvHandles, nodeIndex, nodes[nodeIndex].curvature, u8"TerrainNodeCurvature") };
			gen::gWorldDataGenCB constants{};
			constants.centerSrv = _sectors[s].composedSrv;
			constants.negXSrv = ns[0] != kInvalid ? _sectors[ns[0]].composedSrv : kInvalid;
			constants.posXSrv = ns[1] != kInvalid ? _sectors[ns[1]].composedSrv : kInvalid;
			constants.negZSrv = ns[2] != kInvalid ? _sectors[ns[2]].composedSrv : kInvalid;
			constants.posZSrv = ns[3] != kInvalid ? _sectors[ns[3]].composedSrv : kInvalid;
			constants.thresholdSrv = _slopeThresholdsSrv;
			constants.spacing = terrain.SampleSpacing();
			constants.curvatureRange = kTerrainCurvatureRange;
			constants.samples = kN;
			const rhi::PipelineHandle pipeline{ _worldDataPipeline };
			(void)graph.AddComputePass<WorldDataData>(u8"TerrainWorldDataGen",
				[&](ComputePassBuilder& builder, WorldDataData& data)
				{
					data.center = builder.Read(graph.CreateSRV(center), rhi::PipelineAccess::SrvCompute);
					for (uint32_t k = 0; k < 4; ++k)
					{
						if (ns[k] != kInvalid) data.neighbours[k] = builder.Read(graph.CreateSRV(neighbourHandles[k]), rhi::PipelineAccess::SrvCompute);
					}
					data.slope = builder.Write(graph.CreateUAV(slope, sliceOf(nodeIndex)));
					data.curvature = builder.Write(graph.CreateUAV(curvature, sliceOf(nodeIndex)));
				},
				[device, pipeline, constants](const RenderGraphRegistry& registry, const WorldDataData& data, rhi::CommandContext& ctx) mutable
				{
					constants.slopeUav = registry.GetUavIndex(data.slope);
					constants.curvatureUav = registry.GetUavIndex(data.curvature);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((kN + 7) / 8, (kN + 7) / 8, 1);
				});
		}

		// ---- (3) 祖先: LOD 段ごとに子 4 個から 2:1 間引き(高さ / Slope / Curvature)----
		std::vector<uint32_t> touched{};
		for (const uint32_t s : worldDataSet)
		{
			const uint32_t n0{ lod0Node(s) };
			if (n0 != kTerrainRenderInvalidNode) touched.push_back(n0);
		}
		std::vector<uint32_t> level{ touched };
		for (uint32_t lod = 1; lod < terrain.LodCount(); ++lod)
		{
			std::vector<uint32_t> parents{};
			for (const uint32_t child : level)
			{
				const TerrainNodeRenderResource& c{ nodes[child] };
				const uint32_t parent{ terrain.NodeAt(lod, c.gridX / 2, c.gridZ / 2) };
				if (parent != kTerrainRenderInvalidNode) parents.push_back(parent);
			}
			std::sort(parents.begin(), parents.end());
			parents.erase(std::unique(parents.begin(), parents.end()), parents.end());
			for (const uint32_t parent : parents)
			{
				uint32_t children[4]{};
				for (uint32_t k = 0; k < 4; ++k) children[k] = terrain.ChildIndex(parent, k & 1u, k >> 1u);
				const auto addDownsample{ [&](std::unordered_map<uint32_t, RGTextureHandle>& map, rhi::TextureHandle TerrainNodeRenderResource::* member,
					uint32_t TerrainNodeRenderResource::* srvMember, const char8_t* name) {
					if (!(nodes[parent].*member).IsValid()) return;
					struct DownData final { RGTextureSRV children[4]{}; RGTextureUAV dst{}; };
					RGTextureHandle childHandles[4]{};
					gen::gDownsampleCB constants{};
					uint32_t* const srvs[4]{ &constants.child00Srv, &constants.child10Srv, &constants.child01Srv, &constants.child11Srv };
					bool has[4]{};
					for (uint32_t k = 0; k < 4; ++k)
					{
						*srvs[k] = kInvalid;
						if (children[k] == kTerrainRenderInvalidNode || !(nodes[children[k]].*member).IsValid()) continue;
						*srvs[k] = nodes[children[k]].*srvMember;
						childHandles[k] = importNodeTexture(map, children[k], nodes[children[k]].*member, name);
						has[k] = true;
					}
					constants.samples = kN;
					const RGTextureHandle dst{ importNodeTexture(map, parent, nodes[parent].*member, name) };
					const rhi::PipelineHandle pipeline{ _downsamplePipeline };
					(void)graph.AddComputePass<DownData>(u8"TerrainEditDownsample",
						[&](ComputePassBuilder& builder, DownData& data)
						{
							for (uint32_t k = 0; k < 4; ++k)
							{
								if (has[k]) data.children[k] = builder.Read(graph.CreateSRV(childHandles[k], sliceOf(children[k])), rhi::PipelineAccess::SrvCompute);
							}
							data.dst = builder.Write(graph.CreateUAV(dst, sliceOf(parent)));
						},
						[device, pipeline, constants](const RenderGraphRegistry& registry, const DownData& data, rhi::CommandContext& ctx) mutable
						{
							constants.dstUav = registry.GetUavIndex(data.dst);
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((kN + 7) / 8, (kN + 7) / 8, 1);
						});
				} };
				addDownsample(heightHandles, &TerrainNodeRenderResource::height, &TerrainNodeRenderResource::heightSrv, u8"TerrainNodeHeight");
				addDownsample(slopeHandles, &TerrainNodeRenderResource::slope, &TerrainNodeRenderResource::slopeSrv, u8"TerrainNodeSlope");
				addDownsample(curvHandles, &TerrainNodeRenderResource::curvature, &TerrainNodeRenderResource::curvatureSrv, u8"TerrainNodeCurvature");
				touched.push_back(parent);
			}
			level = std::move(parents);
		}

		// ---- (4) 描画側へ dirty(頂点再生成・地表再合成)----
		for (const uint32_t nodeIndex : touched)
		{
			_terrainFeature.MarkNodeDirty(terrain, nodeIndex);
		}
	}

	void TerrainEditSession::ExecutePending()
	{
		if (_terrain == nullptr || (_pendingStrokes.empty() && _dirtySectors.empty()))
		{
			return;
		}
		// インポートだけのグラフなので pool はトランジェントを持たない(ReadbackTexture と同じ使い捨て)。
		RenderGraphResourcePool pool{ _device };
		RenderGraph graph{ _device, pool };
		AddPasses(graph);
		graph.Compile();
		(void)graph.Execute(); // CPU 待ちは不要(キューの FIFO が後続の view グラフより先の完了を保証する)
	}

	TerrainEditSession::TextureReadback TerrainEditSession::IssueTextureReadback(const rhi::TextureHandle texture, const uint32_t slice)
	{
		// 未 Flush の初回アップロード(base/delta)が残っていると、SrvPixel での import が実体(Undefined)と食い違う。
		// Flush は自前のコンテキストで記録・提出するだけなので、ここで先に流してよい(読み戻しより先に完了する)。
		//
		// ゲーム側(ブラシの確定処理・ドラッグ中の当たり)が GPU 作業を直接発行する読み戻し。sim と描画を重ねる段では
		// バリアの内側で行う操作 = 描画中は契約違反・それ以外は窓外として数える。
		RenderSceneWriteGate::NoteWrite(u8"TerrainEditSession::ReadbackTexture");
		_uploads.Flush();
		const rhi::TextureDesc& desc{ _device.GetTextureDesc(texture) };
		const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(texture, 0) };
		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = layout.totalBytes;
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"TerrainEditReadback";
		TextureReadback result{};
		result.buffer = _device.CreateBuffer(readbackDesc);
		result.width = desc.width;
		result.height = desc.height;
		result.rowPitch = layout.rowPitchInBytes;
		const rhi::BufferHandle readback{ result.buffer };
		RenderGraphResourcePool pool{ _device };
		RenderGraph graph{ _device, pool };
		const RGTextureHandle src{ graph.ImportTexture(u8"TerrainEditReadSrc", texture, desc,
			rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
		const RGBufferHandle dst{ graph.ImportBuffer(u8"TerrainEditReadDst", readback, readbackDesc,
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		struct CopyData final { RGTextureSRV src{}; };
		(void)graph.AddComputePass<CopyData>(u8"TerrainEditReadback",
			[&](ComputePassBuilder& builder, CopyData& data)
			{
				data.src = builder.Read(graph.CreateSRV(src), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(dst, rhi::PipelineAccess::CopyDst);
			},
			[readback, src, slice](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(src), 0, slice);
			});
		graph.Compile();
		result.sync = graph.Execute();
		return result;
	}

	std::vector<std::byte> TerrainEditSession::TakeTextureReadback(const TextureReadback& readback, const uint32_t bytesPerPixel)
	{
		std::vector<std::byte> pixels(static_cast<size_t>(readback.width) * readback.height * bytesPerPixel);
		const std::byte* mapped{ static_cast<const std::byte*>(_device.GetMappedAddress(readback.buffer)) };
		for (uint32_t y = 0; y < readback.height; ++y)
		{
			std::memcpy(pixels.data() + static_cast<size_t>(y) * readback.width * bytesPerPixel,
				mapped + static_cast<size_t>(y) * readback.rowPitch, static_cast<size_t>(readback.width) * bytesPerPixel);
		}
		_device.DestroyBuffer(readback.buffer);
		return pixels;
	}

	std::vector<std::byte> TerrainEditSession::ReadbackTexture(const rhi::TextureHandle texture, const uint32_t bytesPerPixel)
	{
		const TextureReadback readback{ IssueTextureReadback(texture) };
		_device.WaitCpu(readback.sync);
		return TakeTextureReadback(readback, bytesPerPixel);
	}

	bool TerrainEditSession::RequestComposedReadbackAsync(const uint32_t sectorX, const uint32_t sectorZ)
	{
		Sector* sector{ SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) };
		if (sector == nullptr || !sector->composedInitialized)
		{
			return false;
		}
		const uint32_t index{ sectorZ * _sectorsX + sectorX };
		for (const AsyncComposedReadback& pending : _asyncReadbacks)
		{
			if (pending.sector == index && !pending.discarded)
			{
				return false; // 1 セクタにつき同時に 1 本(GPU の遅延がそのまま頻度の上限になる)
			}
		}
		_asyncReadbacks.push_back(AsyncComposedReadback{ index, IssueTextureReadback(sector->composed), false });
		return true;
	}

	void TerrainEditSession::CollectComposedReadbacks(std::vector<TerrainComposedReadback>& out)
	{
		for (size_t i = 0; i < _asyncReadbacks.size();)
		{
			AsyncComposedReadback& pending{ _asyncReadbacks[i] };
			if (!_device.IsComplete(pending.readback.sync))
			{
				++i;
				continue;
			}
			std::vector<std::byte> bytes{ TakeTextureReadback(pending.readback, 4) };
			if (!pending.discarded && _sectorsX != 0 && bytes.size() >= kSamples * sizeof(float))
			{
				TerrainComposedReadback result{};
				result.sectorX = pending.sector % _sectorsX;
				result.sectorZ = pending.sector / _sectorsX;
				result.heights.resize(kSamples);
				std::memcpy(result.heights.data(), bytes.data(), kSamples * sizeof(float));
				out.push_back(std::move(result));
			}
			_asyncReadbacks.erase(_asyncReadbacks.begin() + static_cast<std::ptrdiff_t>(i));
		}
	}

	void TerrainEditSession::DiscardComposedReadbacks()
	{
		for (AsyncComposedReadback& pending : _asyncReadbacks)
		{
			pending.discarded = true;
		}
	}

	void TerrainEditSession::DrainComposedReadbacks()
	{
		for (const AsyncComposedReadback& pending : _asyncReadbacks)
		{
			_device.WaitCpu(pending.readback.sync);
			_device.DestroyBuffer(pending.readback.buffer);
		}
		_asyncReadbacks.clear();
	}

	bool TerrainEditSession::ReadbackComposed(const uint32_t sectorX, const uint32_t sectorZ, std::vector<float>& out)
	{
		Sector* sector{ SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) };
		if (sector == nullptr || !sector->composedInitialized)
		{
			return false;
		}
		const std::vector<std::byte> bytes{ ReadbackTexture(sector->composed, 4) };
		out.resize(kSamples);
		std::memcpy(out.data(), bytes.data(), kSamples * sizeof(float));
		return true;
	}

	bool TerrainEditSession::ReadbackDelta(const uint32_t sectorX, const uint32_t sectorZ, std::vector<int16_t>& out)
	{
		Sector* sector{ SectorAt(static_cast<int32_t>(sectorX), static_cast<int32_t>(sectorZ)) };
		if (sector == nullptr || !sector->deltaUploaded)
		{
			return false;
		}
		const std::vector<std::byte> bytes{ ReadbackTexture(sector->delta, 2) };
		out.resize(kSamples);
		std::memcpy(out.data(), bytes.data(), kSamples * sizeof(int16_t));
		return true;
	}
}
