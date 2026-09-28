#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/FoliageScatterGen.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/Pipeline/SceneTextures.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include "../VisBuffer/MeshletScene.h"
#include "../VisBuffer/MeshletCullPass.h"
#include "../VisBuffer/VisBufferPass.h"
#include "../VisBuffer/VisBufferResolvePass.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#include <Passes/FoliageScatterGen.CsFoliageScatterGen.g.h>
#include <Passes/ImpostorBake.CsImpostorBakeCopy.g.h>

namespace zen
{
	namespace
	{
		using FoliageScatterGenConstants = generated::targets::windows_dx12::gScatterCB;
		using ImpostorBakeCopyConstants = generated::targets::windows_dx12::gBakeCopyCB;

		constexpr uint32_t kMeshletInstanceFlagImpostor{ 0x40 };
		constexpr uint32_t kBakeViewsPerFrame{ 16 };

		// 風スケール s → 8bit(0 は「1.0」の意味なので、1.0 は 64 に写す。シェーダ FoliageEncodeWindScale と対称)。
		[[nodiscard]] uint32_t EncodeWindScale(const float scale) noexcept
		{
			const float clamped{ std::clamp(scale, 0.0f, 3.98f) };
			const uint32_t bits{ static_cast<uint32_t>(std::lround(clamped * 64.0f)) };
			return std::clamp<uint32_t>(bits, 1u, 255u);
		}

		// インポスタの板 = XY 平面の unit quad(z=0、法線 +Z)。頂点フック(ApplyImpostorVertex)が位置と UV を
		// 全て書き換えるので、ここの UV/接線は形式だけ。backface cone は「常に可視」(cutoff 127)にする =
		// ビルボードはどの向きからも描く。
		[[nodiscard]] RenderMeshData MakeImpostorQuadMesh()
		{
			RenderMeshData mesh{};
			const float positions[4][3]{ { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.0f }, { 0.5f, 0.5f, 0.0f }, { -0.5f, 0.5f, 0.0f } };
			const float uvs[4][2]{ { 0.0f, 1.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 0.0f, 0.0f } };
			for (uint32_t i = 0; i < 4; ++i)
			{
				StaticMeshVertex v{};
				v.position[0] = positions[i][0]; v.position[1] = positions[i][1]; v.position[2] = positions[i][2];
				v.normal[2] = 1.0f;
				v.uv[0] = uvs[i][0]; v.uv[1] = uvs[i][1];
				v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 1, 2, 0, 2, 3 };
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, 6, 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
			BuildMeshlets(mesh);
			for (StaticMeshMeshlet& meshlet : mesh.meshlets)
			{
				meshlet.coneAxisCutoff = (meshlet.coneAxisCutoff & 0x00FFFFFFu) | (127u << 24);
			}
			return mesh;
		}

		/** 散布の生成モードとセル数(Acquire と TryUpdateInPlace の共通規則)。cellCount 0 = 生成しない/不正。 */
		struct ScatterLayout final
		{
			uint32_t sourceMode{ 0 }; // 0 = ハッシュ / 1 = ペイント / 2 = 焼き込み配置 / 3 = viability
			uint32_t cellCount{ 0 };
			FoliageScatterGrid grid{};
		};

		[[nodiscard]] ScatterLayout ComputeScatterLayout(const FoliageScatterDesc& desc)
		{
			ScatterLayout layout{};
			const bool placedMode{ !desc.placedRecords.empty() };
			const bool viabilityMode{ !placedMode && !desc.viabilityProgram.empty() };
			const bool sourceMode{ placedMode || !desc.instanceData.empty() };
			layout.sourceMode = placedMode ? 2u : (sourceMode ? 1u : (viabilityMode ? 3u : 0u));
			if (viabilityMode)
			{
				// Runtime tier: 格子セル = footprint(density は採用確率にだけ効く = §5.2 の格子規則)。生成円で切る。
				FoliageScatterParams params{};
				params.center = desc.center;
				params.radius = desc.radius;
				params.density = 100.0f / (std::max)(desc.footprintCellSize * desc.footprintCellSize, 0.01f); // cellSize = sqrt(100/density)
				params.seed = desc.seed;
				params.maxInstances = desc.maxInstances;
				params.generationRadius = desc.generationRadius;
				params.generationCenter = desc.center;
				layout.grid = ComputeFoliageScatterGrid(params);
				layout.cellCount = layout.grid.CellCount();
			}
			else if (placedMode)
			{
				if (desc.placedSectorIndex.size() != desc.placedRecords.size() || desc.placedSectors.empty())
				{
					return layout;
				}
				layout.cellCount = static_cast<uint32_t>(desc.placedRecords.size());
			}
			else if (sourceMode)
			{
				layout.cellCount = static_cast<uint32_t>(desc.instanceData.size() / 5u);
				if (desc.maxInstances > 0)
				{
					layout.cellCount = (std::min)(layout.cellCount, desc.maxInstances);
				}
			}
			else
			{
				FoliageScatterParams params{};
				params.center = desc.center;
				params.radius = desc.radius;
				params.density = desc.density;
				params.seed = desc.seed;
				params.maxInstances = desc.maxInstances;
				params.generationRadius = desc.generationRadius;
				params.generationCenter = desc.center; // 初期格子(毎フレーム AddGeneratePasses でカメラ中心へ動く)
				layout.grid = ComputeFoliageScatterGrid(params);
				layout.cellCount = layout.grid.CellCount();
			}
			return layout;
		}

		/** スロットテーブル/焼き込みに効く結線の一致(PSO ハンドルは世代付き = 差し替えは不一致になる)。 */
		[[nodiscard]] bool SameSlotMaterials(const std::vector<MeshMaterialBinding>& a, const std::vector<MeshMaterialBinding>& b)
		{
			if (a.size() != b.size())
			{
				return false;
			}
			for (size_t i = 0; i < a.size(); ++i)
			{
				const MeshMaterialBinding& x{ a[i] };
				const MeshMaterialBinding& y{ b[i] };
				if (!(x.pipeline == y.pipeline) || !(x.mirroredPipeline == y.mirroredPipeline)
					|| !(x.resolvePipeline == y.resolvePipeline) || !(x.visBufferMaskPipeline == y.visBufferMaskPipeline)
					|| !(x.shadowPipeline == y.shadowPipeline) || !(x.shadowDistancePipeline == y.shadowDistancePipeline)
					|| x.masked != y.masked || x.twoSided != y.twoSided || x.usesVertexStage != y.usesVertexStage
					|| x.paramOffset != y.paramOffset || x.shaderCostDwords != y.shaderCostDwords
					|| x.rtDefaultMaterialLayout != y.rtDefaultMaterialLayout)
				{
					return false;
				}
			}
			return true;
		}

		/** Upload 常駐の元バッファの内容が data と一致するか(サイズは呼び側が照合済み)。 */
		[[nodiscard]] bool SameUploadContents(rhi::Device& device, const rhi::BufferHandle buffer, const void* data, const size_t bytes)
		{
			if (bytes == 0)
			{
				return true;
			}
			if (!buffer.IsValid() || data == nullptr)
			{
				return false;
			}
			const void* const mapped{ device.GetMappedAddress(buffer) };
			return mapped != nullptr && std::memcmp(mapped, data, bytes) == 0;
		}

		[[nodiscard]] Vector3f HemiOctDecodeCpu(const float u, const float v)
		{
			const float fx{ u * 2.0f - 1.0f };
			const float fy{ v * 2.0f - 1.0f };
			const float x{ (fx + fy) * 0.5f };
			const float z{ (fx - fy) * 0.5f };
			const float y{ (std::max)(1.0f - std::fabs(x) - std::fabs(z), 0.0f) };
			const float len{ std::sqrt(x * x + y * y + z * z) };
			return Vector3f{ x / len, y / len, z / len };
		}
	}

	Vector3f FoliageImpostorCellDirection(const uint32_t cellX, const uint32_t cellY, const uint32_t viewsPerAxis)
	{
		const float n{ static_cast<float>((std::max)(viewsPerAxis, 1u)) };
		return HemiOctDecodeCpu((static_cast<float>(cellX) + 0.5f) / n, (static_cast<float>(cellY) + 0.5f) / n);
	}

	Matrix44f FoliageImpostorViewProj(const Vector3f& center, const float radius, const Vector3f& dir)
	{
		// カメラの +Z = dir(center から離れる向き)= 視線 -Z が center を向く。ヨー θ・ピッチ φ で
		// カメラ→ワールド = RotY(θ)·RotX(-φ)、ワールド→ビュー = RotX(φ)·RotY(-θ)·T(-eye)。
		const float yaw{ std::atan2(dir.GetX(), dir.GetZ()) };
		const float pitch{ std::asin(std::clamp(dir.GetY(), -1.0f, 1.0f)) };
		const float distance{ radius * 2.0f };
		const Vector3f eye{ center.GetX() + dir.GetX() * distance, center.GetY() + dir.GetY() * distance,
			center.GetZ() + dir.GetZ() * distance };
		const Matrix44f translate{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ -eye.GetX(), -eye.GetY(), -eye.GetZ() }) };
		const Matrix44f worldToView{ Matrix44f::FromRotationX(pitch) * Matrix44f::FromRotationY(-yaw) * translate };
		// 物体はビュー距離 [r, 3r]。near/far に余裕を持たせる。
		const Matrix44f proj{ Matrix44f::OrthographicReverseRh(radius, radius, radius * 0.5f, radius * 3.5f) };
		return proj * worldToView;
	}

	FoliageFeature::FoliageFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
		MaterialShaderCache* const materialShaders, MaterialSystem* const materials)
		: _device{ device }
		, _uploads{ uploads }
		, _materialShaders{ materialShaders }
		, _materials{ materials }
		, _shaders{ shaders }
		, _psoCache{ psoCache }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.FoliageScatterGen", "CsFoliageScatterGen");
		desc.debugName = u8"FoliageScatterGen";
		_generatePipeline = psoCache.GetOrCreate(desc);

		if (_materialShaders != nullptr && _materials != nullptr)
		{
			rhi::ComputePipelineDesc copyDesc{};
			copyDesc.computeShader = shaders.GetBytecode("Passes.ImpostorBake", "CsImpostorBakeCopy");
			copyDesc.debugName = u8"FoliageImpostorBakeCopy";
			_bakeCopyPipeline = psoCache.GetOrCreate(copyDesc);
			// インポスタのエンジン組み込みマテリアル(MaterialShaderCache のキー空間に固定ハッシュで登録)。
			// マスクは cull None(twoSided)= ビルボードの巻き順に依らず描く。
			_impostorMaskPipeline = _materialShaders->GetOrCreate("zen-impostor-mask",
				shaders.GetBytecode("Passes.ImpostorResolve", "PsImpostorMask"), MaterialVertexPath::VisBufferMask,
				Span<const std::byte>{}, false, true);
			_impostorResolvePipeline = _materialShaders->GetOrCreate("zen-impostor-resolve",
				shaders.GetBytecode("Passes.ImpostorResolve", "CsImpostorResolve"), MaterialVertexPath::VisBufferResolve);
			_impostorLegacyPipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
			_quad = StaticMeshRenderResource::Create(_device, _uploads, MakeImpostorQuadMesh(), u8"FoliageImpostorQuad");
		}
	}

	void FoliageFeature::InvalidateWorldData(const uint32_t tableSrv)
	{
		if (tableSrv == TerrainWorldDataGpu{}.tableSrv)
		{
			return;
		}
		for (Scatter& scatter : _scatters)
		{
			if (scatter.live && scatter.desc.worldData.tableSrv == tableSrv)
			{
				scatter.desc.worldData = TerrainWorldDataGpu{};
			}
		}
	}

	FoliageFeature::~FoliageFeature()
	{
		for (Scatter& scatter : _scatters)
		{
			DestroyScatterBuffers(scatter);
		}
		for (ImpostorAtlas& atlas : _atlases)
		{
			if (atlas.albedo.IsValid()) { _device.DestroyTexture(atlas.albedo); }
			if (atlas.normal.IsValid()) { _device.DestroyTexture(atlas.normal); }
		}
		_bakeResolve.reset();
		_bakeRaster.reset();
		_bakeCull.reset();
		_bakeScene.reset();
		_bakeMeshes.reset();
		_quad.Destroy(_device);
	}

	uint32_t FoliageFeature::AcquireAtlas(const StaticMeshRenderResource& mesh,
		const std::vector<MeshMaterialBinding>& slots, const GpuInstanceRangeTemplate& meshRecord)
	{
		for (uint32_t i = 0; i < _atlases.size(); ++i)
		{
			if (_atlases[i].mesh == &mesh && _atlases[i].refCount > 0)
			{
				++_atlases[i].refCount;
				return i;
			}
		}
		uint32_t index{ 0xFFFFFFFFu };
		for (uint32_t i = 0; i < _atlases.size(); ++i)
		{
			if (_atlases[i].refCount == 0)
			{
				index = i;
				break;
			}
		}
		if (index == 0xFFFFFFFFu)
		{
			index = static_cast<uint32_t>(_atlases.size());
			_atlases.emplace_back();
		}
		ImpostorAtlas& atlas{ _atlases[index] };
		atlas = ImpostorAtlas{};
		atlas.mesh = &mesh;
		atlas.slotMaterials = slots;
		atlas.refCount = 1;
		std::memcpy(atlas.boundsCenter, meshRecord.boundsCenterRadius, sizeof(atlas.boundsCenter));
		atlas.boundsRadius = (std::max)(meshRecord.boundsCenterRadius[3], 1.0e-3f);

		const uint32_t size{ kFoliageImpostorViewsPerAxis * kFoliageImpostorTileSize };
		rhi::TextureCreateDesc albedoDesc{};
		albedoDesc.width = size;
		albedoDesc.height = size;
		albedoDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		albedoDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess;
		albedoDesc.debugName = u8"FoliageImpostorAlbedo";
		atlas.albedo = _device.CreateTexture(albedoDesc);
		rhi::TextureCreateDesc normalDesc{ albedoDesc };
		normalDesc.format = rhi::TextureFormat::R16G16_Float;
		normalDesc.debugName = u8"FoliageImpostorNormal";
		atlas.normal = _device.CreateTexture(normalDesc);

		// ImpostorParams(Passes/ImpostorResolve.slang と同レイアウト 16B)。
		struct ImpostorParamsBlock final
		{
			uint32_t albedoSrv;
			uint32_t normalSrv;
			uint32_t viewsPerAxis;
			float roughness;
		};
		const ImpostorParamsBlock block{ _device.GetSrvIndex(atlas.albedo), _device.GetSrvIndex(atlas.normal),
			kFoliageImpostorViewsPerAxis, 0.85f };
		atlas.paramOffset = _materials->RegisterBlock(
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(&block), sizeof(block) });
		return index;
	}

	void FoliageFeature::ReleaseAtlas(const uint32_t index)
	{
		if (index >= _atlases.size() || _atlases[index].refCount == 0)
		{
			return;
		}
		ImpostorAtlas& atlas{ _atlases[index] };
		if (--atlas.refCount > 0)
		{
			return;
		}
		if (atlas.bakeActive && _bakeMeshes && _bakeScene)
		{
			_bakeMeshes->ReleaseMesh(atlas.bakeMesh);
			_bakeScene->Update(*_bakeMeshes);
		}
		if (atlas.albedo.IsValid()) { _device.DestroyTexture(atlas.albedo); }
		if (atlas.normal.IsValid()) { _device.DestroyTexture(atlas.normal); }
		atlas = ImpostorAtlas{};
	}

	FoliageScatterHandle FoliageFeature::Acquire(MeshletScene& scene, const FoliageScatterDesc& desc)
	{
		if (desc.mesh == nullptr || !desc.mesh->HasMeshlets())
		{
			return FoliageScatterHandle{};
		}
		const ScatterLayout layout{ ComputeScatterLayout(desc) };
		const FoliageScatterGrid& grid{ layout.grid };
		const uint32_t cellCount{ layout.cellCount };
		const bool placedMode{ layout.sourceMode == 2 };
		const bool sourceMode{ layout.sourceMode == 1 || layout.sourceMode == 2 };
		const bool viabilityMode{ layout.sourceMode == 3 };
		if (cellCount == 0)
		{
			return FoliageScatterHandle{};
		}

		// MeshletScene のスロット範囲(1 セル = 1 スロット)。レコードの共通欄は CPU が確定し、生成 CS が毎フレーム書く。
		GpuInstanceRangeTemplate record{};
		const GpuInstanceRange range{ scene.AcquireGpuInstanceRange(*desc.mesh,
			Span<const MeshMaterialBinding>{ desc.slotMaterials.data(), desc.slotMaterials.size() },
			cellCount, desc.pickingId, record) };
		if (!range.IsValid())
		{
			return FoliageScatterHandle{};
		}

		uint32_t index{ 0xFFFFFFFFu };
		for (uint32_t i = 0; i < _scatters.size(); ++i)
		{
			if (!_scatters[i].live)
			{
				index = i;
				break;
			}
		}
		if (index == 0xFFFFFFFFu)
		{
			index = static_cast<uint32_t>(_scatters.size());
			_scatters.emplace_back();
		}
		Scatter& scatter{ _scatters[index] };
		scatter = Scatter{};
		scatter.live = true;
		scatter.baseSlot = range.baseSlot;
		scatter.cellCount = cellCount;
		scatter.cellsPerSide = grid.cellsPerSide;
		scatter.firstCellX = grid.firstCellX;
		scatter.firstCellZ = grid.firstCellZ;
		scatter.cellSize = grid.cellSize;
		scatter.desc = desc;
		scatter.flagsExtra = (EncodeWindScale(desc.windStrengthScale) << 16) | (EncodeWindScale(desc.windSpeedScale) << 24);
		scatter.record = record;
		scatter.range = range;

		// インポスタ(M6): 同じセル数の第 2 範囲を unit quad で予約。レコード欄は quad 由来だが、境界球は木のもの
		// (カリング/LOD は木の大きさで判定)、フラグに Impostor を足す。アトラスはメッシュ単位で共有。
		if (desc.impostorDistance > 0.0f && _quad.HasMeshlets() && _materials != nullptr)
		{
			MeshMaterialBinding binding{};
			binding.pipeline = _impostorLegacyPipeline;
			binding.resolvePipeline = _impostorResolvePipeline;
			binding.visBufferMaskPipeline = _impostorMaskPipeline;
			binding.masked = true;
			binding.twoSided = true;
			const uint32_t atlasIndex{ AcquireAtlas(*desc.mesh, desc.slotMaterials, record) };
			binding.paramOffset = _atlases[atlasIndex].paramOffset;
			GpuInstanceRangeTemplate impostorRecord{};
			const GpuInstanceRange impostorRange{ scene.AcquireGpuInstanceRange(_quad,
				Span<const MeshMaterialBinding>{ &binding, 1 }, cellCount, desc.pickingId, impostorRecord) };
			if (impostorRange.IsValid())
			{
				std::memcpy(impostorRecord.boundsCenterRadius, record.boundsCenterRadius, sizeof(record.boundsCenterRadius));
				impostorRecord.baseFlags |= kMeshletInstanceFlagImpostor;
				scatter.atlasIndex = atlasIndex;
				scatter.impostorRecord = impostorRecord;
				scatter.impostorRange = impostorRange;
			}
			else
			{
				ReleaseAtlas(atlasIndex);
			}
		}

		// 元バッファ(Upload 常駐 = 生成 CS が毎フレーム読む。編集で差し替え = 再 Acquire)。
		const auto makeUpload{ [this](const void* data, const uint64_t bytes, const char8_t* name) -> rhi::BufferHandle {
			rhi::BufferDesc bufferDesc{};
			bufferDesc.sizeInBytes = bytes;
			bufferDesc.usage = rhi::BufferUsage::ShaderResource;
			bufferDesc.memory = rhi::MemoryAccess::Upload;
			bufferDesc.debugName = name;
			const rhi::BufferHandle buffer{ _device.CreateBuffer(bufferDesc) };
			std::memcpy(_device.GetMappedAddress(buffer), data, static_cast<size_t>(bytes));
			return buffer;
		} };
		if (placedMode)
		{
			// 焼き込み配置: 16B レコード + 32B セクタ表 + u32 セクタ index。
			scatter.sourceMode = 2;
			scatter.sourceBuffer = makeUpload(desc.placedRecords.data(), static_cast<uint64_t>(cellCount) * sizeof(PlacedInstanceProduct), u8"FoliagePlacedRecords");
			scatter.sourceSrv = _device.GetSrvIndex(scatter.sourceBuffer);
			scatter.placedSectorBuffer = makeUpload(desc.placedSectors.data(), desc.placedSectors.size() * sizeof(FoliagePlacedSectorGpu), u8"FoliagePlacedSectors");
			scatter.placedSectorSrv = _device.GetSrvIndex(scatter.placedSectorBuffer);
			scatter.placedIndexBuffer = makeUpload(desc.placedSectorIndex.data(), static_cast<uint64_t>(cellCount) * sizeof(uint32_t), u8"FoliagePlacedSectorIndex");
			scatter.placedIndexSrv = _device.GetSrvIndex(scatter.placedIndexBuffer);
			scatter.placedSectorCount = static_cast<uint32_t>(desc.placedSectors.size());
		}
		else if (sourceMode)
		{
			scatter.sourceMode = 1;
			scatter.sourceBuffer = makeUpload(desc.instanceData.data(), static_cast<uint64_t>(cellCount) * 5u * sizeof(float), u8"FoliagePaintedInstances");
			scatter.sourceSrv = _device.GetSrvIndex(scatter.sourceBuffer);
		}
		else if (viabilityMode)
		{
			scatter.sourceMode = 3;
			scatter.programCount = static_cast<uint32_t>(desc.viabilityProgram.size());
			scatter.programBuffer = makeUpload(desc.viabilityProgram.data(), desc.viabilityProgram.size() * sizeof(PlacementInstrGpu), u8"FoliageViabilityProgram");
			scatter.programSrv = _device.GetSrvIndex(scatter.programBuffer);
			scatter.curveCount = static_cast<uint32_t>(desc.viabilityCurvePoints.size());
			if (!desc.viabilityCurvePoints.empty())
			{
				scatter.curveBuffer = makeUpload(desc.viabilityCurvePoints.data(), desc.viabilityCurvePoints.size() * sizeof(int32_t), u8"FoliageViabilityCurves");
				scatter.curveSrv = _device.GetSrvIndex(scatter.curveBuffer);
			}
		}
		scatter.desc.instanceData.clear();
		scatter.desc.instanceData.shrink_to_fit();
		scatter.desc.placedRecords.clear();
		scatter.desc.placedRecords.shrink_to_fit();
		scatter.desc.placedSectors.clear();
		scatter.desc.placedSectors.shrink_to_fit();
		scatter.desc.placedSectorIndex.clear();
		scatter.desc.placedSectorIndex.shrink_to_fit();
		scatter.desc.viabilityProgram.clear();
		scatter.desc.viabilityProgram.shrink_to_fit();
		scatter.desc.viabilityCurvePoints.clear();
		scatter.desc.viabilityCurvePoints.shrink_to_fit();
		++_liveCount;
		return FoliageScatterHandle{ index };
	}

	bool FoliageFeature::TryUpdateInPlace(const FoliageScatterHandle handle, const FoliageScatterDesc& desc, const bool sourceUnchanged)
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live || desc.mesh == nullptr)
		{
			return false;
		}
		Scatter& scatter{ _scatters[handle.index] };
		// 範囲の形(スロット数・スロットテーブル・レコード共通欄)を決める入力が同じか。
		if (desc.mesh != scatter.desc.mesh || desc.pickingId != scatter.desc.pickingId
			|| !SameSlotMaterials(desc.slotMaterials, scatter.desc.slotMaterials))
		{
			return false;
		}
		// メッシュの GPU 実体が同一か(同じアドレスに再生成された別実体をレコード共通欄の SRV で弾く)。
		if (_device.GetSrvIndex(desc.mesh->VertexBuffer()) != scatter.record.vertexBufferSrv
			|| _device.GetSrvIndex(desc.mesh->MeshletBuffer()) != scatter.record.meshletBufferSrv
			|| desc.mesh->MeshletCount() != scatter.record.totalMeshletCount)
		{
			return false;
		}
		const bool wantsImpostor{ desc.impostorDistance > 0.0f && _quad.HasMeshlets() && _materials != nullptr };
		if (wantsImpostor != (scatter.atlasIndex != 0xFFFFFFFFu))
		{
			return false;
		}

		ScatterLayout layout{};
		if (sourceUnchanged)
		{
			// 元データ列は読まない: モード/セル数は既存のまま。格子(ハッシュ/viability)は中心から引き直す。
			layout.sourceMode = scatter.sourceMode;
			layout.cellCount = scatter.cellCount;
			if (scatter.sourceMode == 0 || scatter.sourceMode == 3)
			{
				FoliageScatterDesc gridDesc{};
				gridDesc.center = desc.center;
				gridDesc.radius = desc.radius;
				gridDesc.density = desc.density;
				gridDesc.seed = desc.seed;
				gridDesc.maxInstances = desc.maxInstances;
				gridDesc.generationRadius = desc.generationRadius;
				gridDesc.footprintCellSize = desc.footprintCellSize;
				if (scatter.sourceMode == 3)
				{
					gridDesc.viabilityProgram.resize(1); // モード判定だけに使う(内容は読まない)
				}
				layout = ComputeScatterLayout(gridDesc);
			}
		}
		else
		{
			layout = ComputeScatterLayout(desc);
		}
		if (layout.sourceMode != scatter.sourceMode || layout.cellCount != scatter.cellCount || layout.cellCount == 0)
		{
			return false;
		}

		if (!sourceUnchanged)
		{
			const size_t cells{ scatter.cellCount };
			switch (scatter.sourceMode)
			{
			case 1:
				if (!SameUploadContents(_device, scatter.sourceBuffer, desc.instanceData.data(), cells * 5u * sizeof(float)))
				{
					return false;
				}
				break;
			case 2:
				if (desc.placedSectors.size() != scatter.placedSectorCount
					|| !SameUploadContents(_device, scatter.sourceBuffer, desc.placedRecords.data(), cells * sizeof(PlacedInstanceProduct))
					|| !SameUploadContents(_device, scatter.placedSectorBuffer, desc.placedSectors.data(), desc.placedSectors.size() * sizeof(FoliagePlacedSectorGpu))
					|| !SameUploadContents(_device, scatter.placedIndexBuffer, desc.placedSectorIndex.data(), cells * sizeof(uint32_t)))
				{
					return false;
				}
				break;
			case 3:
				if (desc.viabilityProgram.size() != scatter.programCount || desc.viabilityCurvePoints.size() != scatter.curveCount
					|| !SameUploadContents(_device, scatter.programBuffer, desc.viabilityProgram.data(), desc.viabilityProgram.size() * sizeof(PlacementInstrGpu))
					|| !SameUploadContents(_device, scatter.curveBuffer, desc.viabilityCurvePoints.data(), desc.viabilityCurvePoints.size() * sizeof(int32_t)))
				{
					return false;
				}
				break;
			default:
				break;
			}
		}

		// 成立: 毎フレーム定数だけを差し替える(元データ列は Acquire と同じく保持しない)。
		scatter.desc.center = desc.center;
		scatter.desc.radius = desc.radius;
		scatter.desc.density = desc.density;
		scatter.desc.seed = desc.seed;
		scatter.desc.minScale = desc.minScale;
		scatter.desc.maxScale = desc.maxScale;
		scatter.desc.randomYaw = desc.randomYaw;
		scatter.desc.slopeLimitDegrees = desc.slopeLimitDegrees;
		scatter.desc.sinkDepth = desc.sinkDepth;
		scatter.desc.maxInstances = desc.maxInstances;
		scatter.desc.worldData = desc.worldData;
		scatter.desc.cullDistance = desc.cullDistance;
		scatter.desc.fadeWidth = desc.fadeWidth;
		scatter.desc.generationRadius = desc.generationRadius;
		scatter.desc.densitySrv = desc.densitySrv;
		scatter.desc.densityWidth = desc.densityWidth;
		scatter.desc.densityHeight = desc.densityHeight;
		scatter.desc.windStrengthScale = desc.windStrengthScale;
		scatter.desc.windSpeedScale = desc.windSpeedScale;
		scatter.desc.impostorDistance = desc.impostorDistance;
		scatter.desc.impostorFadeWidth = desc.impostorFadeWidth;
		scatter.desc.placedOrigin = desc.placedOrigin;
		scatter.desc.placedSectorSize = desc.placedSectorSize;
		scatter.desc.heightOffsetFixed = desc.heightOffsetFixed;
		scatter.desc.heightScaleFixed = desc.heightScaleFixed;
		scatter.desc.footprintCellSize = desc.footprintCellSize;
		scatter.desc.acceptProbability = desc.acceptProbability;
		scatter.desc.speciesLo = desc.speciesLo;
		scatter.desc.speciesHi = desc.speciesHi;
		scatter.desc.alignToNormal = desc.alignToNormal;
		scatter.desc.slopeLimitTan = desc.slopeLimitTan;
		scatter.desc.sizeByViabilityMin = desc.sizeByViabilityMin;
		scatter.desc.sizeByViabilityMax = desc.sizeByViabilityMax;
		scatter.desc.biomeId = desc.biomeId;
		scatter.desc.biomeSlot = desc.biomeSlot;
		scatter.desc.useOccupancy = desc.useOccupancy;
		scatter.cellsPerSide = layout.grid.cellsPerSide;
		scatter.firstCellX = layout.grid.firstCellX;
		scatter.firstCellZ = layout.grid.firstCellZ;
		scatter.cellSize = layout.grid.cellSize;
		scatter.flagsExtra = (EncodeWindScale(desc.windStrengthScale) << 16) | (EncodeWindScale(desc.windSpeedScale) << 24);
		return true;
	}

	void FoliageFeature::DestroyScatterBuffers(Scatter& scatter)
	{
		const auto destroy{ [this](rhi::BufferHandle& buffer) {
			if (buffer.IsValid())
			{
				_device.DestroyBuffer(buffer);
			}
			buffer = rhi::BufferHandle{};
		} };
		destroy(scatter.sourceBuffer);
		destroy(scatter.placedSectorBuffer);
		destroy(scatter.placedIndexBuffer);
		destroy(scatter.programBuffer);
		destroy(scatter.curveBuffer);
	}

	void FoliageFeature::Release(MeshletScene& scene, const FoliageScatterHandle handle)
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live)
		{
			return;
		}
		Scatter& scatter{ _scatters[handle.index] };
		scene.ReleaseGpuInstanceRange(scatter.range);
		if (scatter.impostorRange.IsValid())
		{
			scene.ReleaseGpuInstanceRange(scatter.impostorRange);
		}
		if (scatter.atlasIndex != 0xFFFFFFFFu)
		{
			ReleaseAtlas(scatter.atlasIndex);
		}
		DestroyScatterBuffers(scatter);
		const bool wasSelected{ scatter.selected };
		scatter = Scatter{};
		--_liveCount;
		if (wasSelected)
		{
			RebuildSelectedIds();
		}
	}

	void FoliageFeature::ReleaseAll(MeshletScene& scene)
	{
		for (uint32_t i = 0; i < _scatters.size(); ++i)
		{
			Release(scene, FoliageScatterHandle{ i });
		}
	}

	void FoliageFeature::SetSelected(const FoliageScatterHandle handle, const bool selected)
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live)
		{
			return;
		}
		if (_scatters[handle.index].selected != selected)
		{
			_scatters[handle.index].selected = selected;
			RebuildSelectedIds();
		}
	}

	void FoliageFeature::ClearSelection()
	{
		for (Scatter& scatter : _scatters)
		{
			scatter.selected = false;
		}
		_selectedPickingIds.clear();
	}

	void FoliageFeature::RebuildSelectedIds()
	{
		_selectedPickingIds.clear();
		for (const Scatter& scatter : _scatters)
		{
			if (scatter.live && scatter.selected && scatter.desc.pickingId != 0)
			{
				_selectedPickingIds.push_back(scatter.desc.pickingId);
			}
		}
	}

	uint32_t FoliageFeature::CellCount(const FoliageScatterHandle handle) const noexcept
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live)
		{
			return 0;
		}
		return _scatters[handle.index].cellCount;
	}

	uint32_t FoliageFeature::ImpostorBaseSlot(const FoliageScatterHandle handle) const noexcept
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live
			|| !_scatters[handle.index].impostorRange.IsValid())
		{
			return 0xFFFFFFFFu;
		}
		return _scatters[handle.index].impostorRange.baseSlot;
	}

	bool FoliageFeature::ImpostorReady(const FoliageScatterHandle handle) const noexcept
	{
		if (!handle.IsValid() || handle.index >= _scatters.size() || !_scatters[handle.index].live)
		{
			return false;
		}
		const uint32_t atlasIndex{ _scatters[handle.index].atlasIndex };
		if (atlasIndex == 0xFFFFFFFFu || atlasIndex >= _atlases.size())
		{
			return false;
		}
		return _atlases[atlasIndex].bakedViews >= kFoliageImpostorViewsPerAxis * kFoliageImpostorViewsPerAxis;
	}

	void FoliageFeature::EnsureBakePasses()
	{
		if (_bakeScene)
		{
			return;
		}
		_bakeMeshes = std::make_unique<MeshFeature>(_device);
		_bakeScene = std::make_unique<MeshletScene>(_device);
		_bakeCull = std::make_unique<MeshletCullPass>(_device, _shaders, _psoCache);
		_bakeRaster = std::make_unique<VisBufferPass>(_device, _shaders, _psoCache);
		_bakeResolve = std::make_unique<VisBufferResolvePass>(_device, _shaders, _psoCache);
	}

	void FoliageFeature::AddBakePasses(RenderGraph& graph)
	{
		constexpr uint32_t kViewCount{ kFoliageImpostorViewsPerAxis * kFoliageImpostorViewsPerAxis };
		// 同時に焼くのは 1 アトラス(焼き用シーンは 1 本のメッシュだけを持つ)。
		ImpostorAtlas* atlas{ nullptr };
		for (ImpostorAtlas& candidate : _atlases)
		{
			if (candidate.refCount > 0 && candidate.bakedViews < kViewCount)
			{
				atlas = &candidate;
				break;
			}
		}
		if (atlas == nullptr || !_bakeCopyPipeline.IsValid())
		{
			return;
		}
		EnsureBakePasses();
		if (!atlas->bakeActive)
		{
			atlas->bakeMesh = _bakeMeshes->AcquireMesh(*atlas->mesh, atlas->slotMaterials, Matrix44f::Identity);
			_bakeScene->Update(*_bakeMeshes);
			atlas->bakeActive = true;
		}
		_bakeScene->SetImpostorView(Vector3f{ 0.0f, 0.0f, 0.0f }, 0);
		_bakeScene->FlushUploads(graph);

		// アトラスは graph 管理外(bindless で PS が読む)。書く間だけ import し、終わりは SrvPixel へ戻す。
		const rhi::PipelineAccess current{ atlas->written ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined };
		const RGTextureHandle albedoHandle{ graph.ImportTexture(u8"FoliageImpostorAlbedo", atlas->albedo,
			_device.GetTextureDesc(atlas->albedo), current, rhi::PipelineAccess::SrvPixel) };
		const RGTextureHandle normalHandle{ graph.ImportTexture(u8"FoliageImpostorNormal", atlas->normal,
			_device.GetTextureDesc(atlas->normal), current, rhi::PipelineAccess::SrvPixel) };

		const Vector3f center{ atlas->boundsCenter[0], atlas->boundsCenter[1], atlas->boundsCenter[2] };
		const float radius{ atlas->boundsRadius };
		const MaterialBufferRef materialSrv{ _materials->GraphRef(graph) };
		const uint32_t tile{ kFoliageImpostorTileSize };
		const uint32_t last{ (std::min)(kViewCount, atlas->bakedViews + kBakeViewsPerFrame) };
		struct CopyData final
		{
			RGTextureSRV baseColor{};
			RGTextureSRV normal{};
			RGTextureSRV visBuffer{};
			RGTextureUAV albedo{};
			RGTextureUAV normalAtlas{};
		};
		for (uint32_t k = atlas->bakedViews; k < last; ++k)
		{
			const uint32_t cellX{ k % kFoliageImpostorViewsPerAxis };
			const uint32_t cellY{ k / kFoliageImpostorViewsPerAxis };
			const Vector3f dir{ FoliageImpostorCellDirection(cellX, cellY, kFoliageImpostorViewsPerAxis) };
			const Matrix44f viewProj{ FoliageImpostorViewProj(center, radius, dir) };
			const Vector3f eye{ center.GetX() + dir.GetX() * radius * 2.0f, center.GetY() + dir.GetY() * radius * 2.0f,
				center.GetZ() + dir.GetZ() * radius * 2.0f };

			MeshletCullViewParams view{};
			BuildMeshletFrustumPlanes(viewProj, view.frustumPlanes);
			view.cameraPos = eye;
			view.lodScale = static_cast<float>(tile) * 0.5f / radius; // px / world
			view.lodPixelThreshold = 0.0f;                             // 常に LOD0(最詳細を焼く)
			view.orthoLod = true;
			view.viewForward = Vector3f{ -dir.GetX(), -dir.GetY(), -dir.GetZ() };
			view.coneCullEnabled = false;
			view.occlusionEnabled = false;
			const MeshletCullOutputs cull{ _bakeCull->AddPasses(graph, *_bakeScene, view) };
			const VisBufferOutput vis{ _bakeRaster->AddPass(graph, tile, tile, *_bakeScene, cull, viewProj, false, materialSrv, 0.0f) };
			const GBufferOutput gbuffer{ _bakeResolve->AddPass(graph, tile, tile, *_bakeScene, cull, vis, viewProj, eye, materialSrv, 0.0f) };

			ImpostorBakeCopyConstants constants{};
			constants.tileX = cellX * tile;
			constants.tileY = cellY * tile;
			constants.tileSize = tile;
			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _bakeCopyPipeline };
			(void)graph.AddComputePass<CopyData>(u8"FoliageImpostorBakeCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor), rhi::PipelineAccess::SrvCompute);
					data.normal = builder.Read(graph.CreateSRV(gbuffer.normal), rhi::PipelineAccess::SrvCompute);
					data.visBuffer = builder.Read(graph.CreateSRV(vis.visBuffer), rhi::PipelineAccess::SrvCompute);
					data.albedo = builder.Write(graph.CreateUAV(albedoHandle), rhi::PipelineAccess::UavCompute);
					data.normalAtlas = builder.Write(graph.CreateUAV(normalHandle), rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline, constants, tile](
					const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx) mutable
				{
					constants.baseColorSrv = registry.GetSrvIndex(data.baseColor);
					constants.normalSrv = registry.GetSrvIndex(data.normal);
					constants.visBufferSrv = registry.GetSrvIndex(data.visBuffer);
					constants.albedoUav = registry.GetUavIndex(data.albedo);
					constants.normalUav = registry.GetUavIndex(data.normalAtlas);
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((tile + 7u) / 8u, (tile + 7u) / 8u, 1);
				});
		}
		atlas->bakedViews = last;
		atlas->written = true;
		if (atlas->bakedViews >= kViewCount)
		{
			_bakeMeshes->ReleaseMesh(atlas->bakeMesh);
			_bakeScene->Update(*_bakeMeshes);
			atlas->bakeMesh = MeshHandle{};
			atlas->bakeActive = false;
		}
	}

	void FoliageFeature::AddGeneratePasses(RenderGraph& graph, MeshletScene& scene, const Vector3f& cameraPos)
	{
		if (_liveCount == 0 || !_generatePipeline.IsValid())
		{
			return;
		}
		AddBakePasses(graph);

		struct GenerateData final
		{
			RGBufferWriteAccess instances{};
			RGBufferWriteAccess prev{};
		};
		constexpr uint32_t kViewCount{ kFoliageImpostorViewsPerAxis * kFoliageImpostorViewsPerAxis };
		for (Scatter& scatter : _scatters)
		{
			if (!scatter.live)
			{
				continue;
			}
			// カメラ追従格子(generationRadius > 0): 格子原点をカメラ中心へ毎フレーム更新(セル座標はワールド格子
			// なので同じセルの木は同じ場所 = 局所安定)。静的散布は Acquire 時の格子のまま。
			if (scatter.sourceSrv == 0xFFFFFFFFu && scatter.desc.generationRadius > 0.0f)
			{
				FoliageScatterParams params{};
				params.center = scatter.desc.center;
				params.radius = scatter.desc.radius;
				params.density = scatter.sourceMode == 3
					? 100.0f / (std::max)(scatter.desc.footprintCellSize * scatter.desc.footprintCellSize, 0.01f)
					: scatter.desc.density;
				params.seed = scatter.desc.seed;
				params.maxInstances = scatter.desc.maxInstances;
				params.generationRadius = scatter.desc.generationRadius;
				params.generationCenter = cameraPos;
				const FoliageScatterGrid grid{ ComputeFoliageScatterGrid(params) };
				// 予約セル数は Acquire 時と同じ(格子の一辺は生成円で決まり中心に依らない)。
				scatter.firstCellX = grid.firstCellX;
				scatter.firstCellZ = grid.firstCellZ;
			}

			FoliageScatterGenConstants constants{};
			constants.baseSlot = scatter.baseSlot;
			constants.cellCount = scatter.cellCount;
			constants.center = scatter.desc.center;
			constants.radius = scatter.desc.radius;
			constants.cellSize = scatter.cellSize;
			constants.cellsPerSide = (std::max)(scatter.cellsPerSide, 1u);
			constants.firstCellX = scatter.firstCellX;
			constants.firstCellZ = scatter.firstCellZ;
			constants.seed = scatter.desc.seed;
			constants.minScale = scatter.desc.minScale;
			constants.maxScale = scatter.desc.maxScale;
			constants.randomYaw = scatter.desc.randomYaw ? 1u : 0u;
			constants.slopeCos = std::cos(std::clamp(scatter.desc.slopeLimitDegrees, 0.0f, 90.0f) * 0.017453292f);
			constants.sinkDepth = scatter.desc.sinkDepth;
			// 接地 = 地形 WorldData(ZnShaders.Terrain.WorldData。CB は平坦フィールドで運ぶ)。
			const TerrainWorldDataGpu& wd{ scatter.desc.worldData };
			constants.useHeight = wd.IsValid() ? 1u : 0u;
			constants.worldDataTableSrv = wd.tableSrv;
			constants.worldDataSectorsX = wd.sectorsX;
			constants.worldDataSectorsZ = wd.sectorsZ;
			constants.worldDataLodCount = wd.lodCount;
			constants.worldDataNodeCount = wd.nodeCount;
			constants.worldDataOriginX = wd.originX;
			constants.worldDataOriginZ = wd.originZ;
			constants.worldDataSectorSize = wd.sectorSizeMeters;
			constants.worldDataSpacing = wd.sampleSpacing;
			constants.worldDataHeightOffset = wd.heightOffset;
			constants.worldDataHeightScale = wd.heightScale;
			constants.cameraPos = cameraPos;
			constants.cullDistance = scatter.desc.cullDistance;
			constants.fadeWidth = scatter.desc.fadeWidth;
			constants.generationRadius = scatter.desc.generationRadius;
			constants.flagsExtra = scatter.flagsExtra;
			constants.sourceSrv = scatter.sourceSrv;
			constants.sourceMode = scatter.sourceMode;
			constants.placedSectorSrv = scatter.placedSectorSrv;
			constants.placedIndexSrv = scatter.placedIndexSrv;
			constants.placedOriginX = scatter.desc.placedOrigin.GetX();
			constants.placedOriginY = scatter.desc.placedOrigin.GetY();
			constants.placedOriginZ = scatter.desc.placedOrigin.GetZ();
			constants.placedSectorSize = scatter.desc.placedSectorSize;
			// Runtime tier(viability 命令列)
			constants.programSrv = scatter.programSrv;
			constants.programCount = scatter.programCount;
			constants.curveSrv = scatter.curveSrv;
			constants.curveCount = scatter.curveCount;
			constants.heightOffsetFixed = scatter.desc.heightOffsetFixed;
			constants.heightScaleFixed = scatter.desc.heightScaleFixed;
			constants.acceptProbability = scatter.desc.acceptProbability;
			constants.speciesLo = scatter.desc.speciesLo;
			constants.speciesHi = scatter.desc.speciesHi;
			constants.alignToNormal = scatter.desc.alignToNormal;
			constants.slopeLimitTan = scatter.desc.slopeLimitTan;
			constants.sizeByViabilityMin = scatter.desc.sizeByViabilityMin;
			constants.sizeByViabilityMax = scatter.desc.sizeByViabilityMax;
			constants.biomeId = scatter.desc.biomeId;
			constants.biomeSlot = scatter.desc.biomeSlot;
			constants.useOccupancy = scatter.desc.useOccupancy ? 1u : 0u;
			constants.terrainOriginX = scatter.desc.worldData.originX;
			constants.terrainOriginZ = scatter.desc.worldData.originZ;
			constants.densitySrv = scatter.desc.densitySrv;
			constants.densityWidth = scatter.desc.densityWidth;
			constants.densityHeight = scatter.desc.densityHeight;
			const GpuInstanceRangeTemplate& record{ scatter.record };
			std::memcpy(&constants.boundsCenterRadius, record.boundsCenterRadius, sizeof(record.boundsCenterRadius));
			constants.cullInfoOffsetBytes = record.cullInfoOffsetBytes;
			constants.totalMeshletCount = record.totalMeshletCount;
			constants.vertexBufferSrv = record.vertexBufferSrv;
			constants.meshletBufferSrv = record.meshletBufferSrv;
			constants.lodCount = record.lodCount;
			constants.baseFlags = record.baseFlags;
			constants.lodsOffsetBytes = record.lodsOffsetBytes;
			constants.verticesOffsetBytes = record.verticesOffsetBytes;
			constants.trianglesOffsetBytes = record.trianglesOffsetBytes;
			constants.slotTableOffset = record.slotTableOffset;
			constants.pickingId = scatter.desc.pickingId;

			// インポスタ: アトラスが焼き上がるまではメッシュだけで描く(useImpostor=0 でも第 2 範囲は生成 CS が
			// ゼロで埋め続ける = 空きスロットのまま)。
			const bool impostorReady{ scatter.impostorRange.IsValid() && scatter.atlasIndex < _atlases.size()
				&& _atlases[scatter.atlasIndex].bakedViews >= kViewCount };
			constants.useImpostor = impostorReady ? 1u : 0u;
			if (scatter.impostorRange.IsValid())
			{
				const GpuInstanceRangeTemplate& impostor{ scatter.impostorRecord };
				constants.impostorBaseSlot = scatter.impostorRange.baseSlot;
				constants.impostorDistance = scatter.desc.impostorDistance;
				constants.impostorFadeWidth = scatter.desc.impostorFadeWidth;
				std::memcpy(&constants.impostorBoundsCenterRadius, impostor.boundsCenterRadius, sizeof(impostor.boundsCenterRadius));
				constants.impostorCullInfoOffsetBytes = impostor.cullInfoOffsetBytes;
				constants.impostorTotalMeshletCount = impostor.totalMeshletCount;
				constants.impostorVertexBufferSrv = impostor.vertexBufferSrv;
				constants.impostorMeshletBufferSrv = impostor.meshletBufferSrv;
				constants.impostorLodCount = impostor.lodCount;
				constants.impostorBaseFlags = impostor.baseFlags;
				constants.impostorLodsOffsetBytes = impostor.lodsOffsetBytes;
				constants.impostorVerticesOffsetBytes = impostor.verticesOffsetBytes;
				constants.impostorTrianglesOffsetBytes = impostor.trianglesOffsetBytes;
				constants.impostorSlotTableOffset = impostor.slotTableOffset;
			}
			// 焼き上がるまでは第 2 範囲をゼロで埋める(useImpostor=1 のときと同じスロットを触る)。
			const bool zeroImpostor{ scatter.impostorRange.IsValid() && !impostorReady };

			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _generatePipeline };
			const uint32_t groups{ (scatter.cellCount + 63u) / 64u };
			(void)graph.AddComputePass<GenerateData>(u8"FoliageScatterGen",
				[&](ComputePassBuilder& builder, GenerateData& data)
				{
					data.instances = builder.Write(scene.InstancesHandle(graph), rhi::PipelineAccess::UavCompute);
					data.prev = builder.Write(scene.PrevTransformsHandle(graph), rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline, constants, groups, zeroImpostor](
					const RenderGraphRegistry& registry, const GenerateData& data, rhi::CommandContext& ctx) mutable
				{
					constants.instancesUav = registry.GetUavIndex(data.instances);
					constants.prevUav = registry.GetUavIndex(data.prev);
					constants.zeroImpostor = zeroImpostor ? 1u : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(groups, 1, 1);
				});
		}
	}
}
