// 植生散布の GPU 生成(Foliage.md M7 第 2 版): MeshletScene のスロット範囲予約と、生成 compute が書いた 128B
// レコードが CPU 参照実装(RenderCore GenerateFoliageScatter)と一致することを実 GPU で固定する。
#include "VisBuffer/MeshletScene.h"
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRenderCore/FoliageScatterGen.h>
#include <ZnPlacementCook/PlacementGeometry.h> // PackSmallestThree / FixedQuatFromYaw(焼き込み配置レコードの参照)
#include <ZnPlacementCook/PlacementProduct.h>
#include <ZnPlacementCook/PlacementViability.h> // Runtime tier の命令列
#include <ZnRenderer/PlacementViabilityGpu.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

namespace zen
{
	namespace
	{
		// FoliageScatterGen.slang の種の式(ZnShaders.Core.Sampling の PcgHash でワールド位置を混ぜる)。
		[[nodiscard]] uint32_t ScatterSeedFromPosition(const float x, const float y, const float z)
		{
			const auto pcg = [](const uint32_t v)
			{
				const uint32_t state{ v * 747796405u + 2891336453u };
				const uint32_t word{ ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u };
				return (word >> 22u) ^ word;
			};
			return pcg(std::bit_cast<uint32_t>(x) ^ pcg(std::bit_cast<uint32_t>(z) ^ pcg(std::bit_cast<uint32_t>(y))));
		}

		// インスタンスレコードは maxScale を持たない(シェーダが列の長さから出す)。同じ式で比べる。
		[[nodiscard]] float RecordMaxScale(const MeshletInstanceGpu& record)
		{
			float result{ 0.0f };
			for (int32_t column = 0; column < 3; ++column)
			{
				const float* c{ &record.model[column * 4] };
				result = (std::max)(result, std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]));
			}
			return result;
		}

		[[nodiscard]] Fixed F150() noexcept { return kFixedOne + kFixedHalf; }
	[[nodiscard]] Fixed F075() noexcept { return kFixedHalf + kFixedHalf / 2; }

	RenderMeshData MakeQuadMesh()
		{
			RenderMeshData mesh{};
			const float positions[4][3]{ { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.0f }, { 0.5f, 0.5f, 0.0f }, { -0.5f, 0.5f, 0.0f } };
			for (const float(&p)[3] : positions)
			{
				StaticMeshVertex v{};
				v.position[0] = p[0]; v.position[1] = p[1]; v.position[2] = p[2];
				v.normal[2] = -1.0f;
				v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
				mesh.vertices.push_back(v);
			}
			mesh.indices = { 0, 2, 1, 0, 3, 2 };
			mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, 6, 0 });
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, 0.0f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.0f };
			return mesh;
		}

		class FoliageGpuScatterTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_psoCache = std::make_unique<PsoCache>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_resource.Destroy(*_device);
				_materialShaders.reset();
				_psoCache.reset();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshMaterialBinding MakeDefaultBinding()
			{
				MeshMaterialBinding binding{};
				binding.pipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::Standard);
				binding.resolvePipeline = _materialShaders->DefaultPipeline(MaterialVertexPath::VisBufferResolve);
				binding.paramOffset = 0;
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			StaticMeshRenderResource _resource{};
		};
	}

	TEST_F(FoliageGpuScatterTest, GpuRangeMatchesCpuReferenceAndReleasesCleanly)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliageScatterQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		// CPU インスタンスを 1 つ先に置く(範囲は末尾へ追記される = baseSlot が 1 になることも固定)。
		MeshFeature meshes{ *_device };
		const MeshHandle cpuHandle{ meshes.AcquireMesh(_resource, { MakeDefaultBinding() }, Matrix44f::Identity) };
		MeshletScene scene{ *_device };
		scene.Update(meshes);
		ASSERT_EQ(scene.InstanceCount(), 1u);

		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache };
		FoliageScatterDesc desc{};
		desc.mesh = &_resource;
		desc.slotMaterials = { MakeDefaultBinding() };
		desc.center = Vector3f{ 12.5f, 3.0f, -7.25f };
		desc.radius = 9.0f;
		desc.density = 5.0f;
		desc.seed = 42;
		desc.minScale = 0.7f;
		desc.maxScale = 1.4f;
		desc.randomYaw = true;
		desc.sinkDepth = 0.1f;
		desc.pickingId = 77;
		const FoliageScatterHandle handle{ foliage.Acquire(scene, desc) };
		ASSERT_TRUE(handle.IsValid());
		const uint32_t cellCount{ foliage.CellCount(handle) };
		ASSERT_GT(cellCount, 0u);
		EXPECT_EQ(scene.InstanceCount(), 1u + cellCount);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 1u + cellCount); // quad = 1 meshlet/instance

		// CPU 参照(同じ格子・同じハッシュ)。
		FoliageScatterParams params{};
		params.center = desc.center; params.radius = desc.radius; params.density = desc.density; params.seed = desc.seed;
		params.minScale = desc.minScale; params.maxScale = desc.maxScale; params.randomYaw = desc.randomYaw;
		params.sinkDepth = desc.sinkDepth; params.maxInstances = desc.maxInstances;
		std::vector<FoliageScatterInstance> expected{};
		std::vector<uint32_t> expectedCells{};
		GenerateFoliageScatter(params, nullptr, expected, &expectedCells);
		ASSERT_FALSE(expected.empty());
		ASSERT_LT(expected.size(), cellCount); // 円外のセルは棄却される(全部採用ではない)

		// グラフ: Flush(ゼロ)→ 生成 CS → 範囲を readback。
		const uint64_t readbackBytes{ static_cast<uint64_t>(cellCount) * sizeof(MeshletInstanceGpu) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"FoliageScatterReadback" }) };
		RenderGraph graph{ *_device, *_pool };
		scene.FlushUploads(graph);
		foliage.AddGeneratePasses(graph, scene, Vector3f{ 0.0f, 0.0f, 0.0f }); // cullDistance 0 = カメラ無関係
		struct ReadbackData final
		{
			RGBufferReadAccess instances{};
		};
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliageScatterReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		const uint32_t baseSlot{ 1 };
		graph.AddComputePass<ReadbackData>(u8"FoliageScatterReadbackCopy",
			[&](ComputePassBuilder& builder, ReadbackData& data)
			{
				data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, readbackBytes, baseSlot](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), static_cast<uint64_t>(baseSlot) * sizeof(MeshletInstanceGpu), readbackBytes);
			});
		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		std::vector<MeshletInstanceGpu> records(cellCount);
		std::memcpy(records.data(), _device->GetMappedAddress(readback), readbackBytes);

		// 採用セル = CPU 参照と同じ位置・スケール・ヨー。棄却セル = 全ゼロ(meshIndex==0)。
		std::vector<bool> accepted(cellCount, false);
		for (size_t i = 0; i < expected.size(); ++i)
		{
			const uint32_t cell{ expectedCells[i] };
			ASSERT_LT(cell, cellCount);
			accepted[cell] = true;
			const MeshletInstanceGpu& record{ records[cell] };
			EXPECT_NE(record.meshIndex, 0u) << "cell " << cell;
			EXPECT_EQ(record.pickingId, 77u);
			EXPECT_EQ(record.slotTableOffset, records[expectedCells[0]].slotTableOffset);
			EXPECT_NEAR(record.model[12], expected[i].position.GetX(), 1e-4f) << "cell " << cell;
			EXPECT_NEAR(record.model[13], expected[i].position.GetY(), 1e-4f) << "cell " << cell;
			EXPECT_NEAR(record.model[14], expected[i].position.GetZ(), 1e-4f) << "cell " << cell;
			EXPECT_NEAR(RecordMaxScale(record), expected[i].scale, 1e-5f) << "cell " << cell;
			// 列 0 = (c·s, 0, -s·s)。ヨーは列から復元して比較。
			const float yaw{ std::atan2(-record.model[2], record.model[0]) };
			float expectedYaw{ std::fmod(expected[i].yawRadians, 6.28318530718f) };
			if (expectedYaw > 3.14159265f) { expectedYaw -= 6.28318530718f; }
			EXPECT_NEAR(yaw, expectedYaw, 1e-3f) << "cell " << cell;
			EXPECT_NEAR(record.model[5], expected[i].scale, 1e-5f);
			// Per-Instance Random の種(MaterialObjectContext.md O3)= 書いたワールド位置のハッシュ(列 0 の w の生ビット)。
			EXPECT_EQ(std::bit_cast<uint32_t>(record.model[3]), ScatterSeedFromPosition(record.model[12], record.model[13], record.model[14]))
				<< "cell " << cell;
		}
		for (uint32_t cell = 0; cell < cellCount; ++cell)
		{
			if (!accepted[cell])
			{
				EXPECT_EQ(records[cell].meshIndex, 0u) << "棄却セル " << cell << " が空きでない";
				EXPECT_EQ(records[cell].flags, 0u);
			}
		}

		// 解放: 容量と生存数が戻る。CPU インスタンスは無傷。
		foliage.Release(scene, handle);
		EXPECT_EQ(foliage.ScatterCount(), 0u);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 1u);
		meshes.ReleaseMesh(cpuHandle);
		_device->DestroyBuffer(readback);
	}


	TEST_F(FoliageGpuScatterTest, PaintedSourceAndCullDistanceWriteExpectedRecords)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliagePaintedQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		MeshletScene scene{ *_device };
		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache };
		FoliageScatterDesc desc{};
		desc.mesh = &_resource;
		desc.slotMaterials = { MakeDefaultBinding() };
		desc.pickingId = 5;
		desc.cullDistance = 50.0f;   // カメラ(原点)から 50m 超は置かない
		desc.fadeWidth = 20.0f;      // 30..50m でディザ
		desc.windStrengthScale = 0.5f;
		desc.windSpeedScale = 2.0f;
		desc.maxInstances = 0;
		// {x,y,z,yaw,scale}: 近(10m)・フェード帯(40m)・遠(80m = 棄却)・スケール 0(棄却)。
		desc.instanceData = {
			10.0f, 1.0f, 0.0f, 0.5f, 1.25f,
			0.0f, 2.0f, 40.0f, 1.0f, 0.75f,
			80.0f, 3.0f, 0.0f, 0.0f, 1.0f,
			5.0f, 0.0f, 5.0f, 0.0f, 0.0f,
		};
		const FoliageScatterHandle handle{ foliage.Acquire(scene, desc) };
		ASSERT_TRUE(handle.IsValid());
		ASSERT_EQ(foliage.CellCount(handle), 4u);
		ASSERT_EQ(scene.InstanceCount(), 4u);

		const uint64_t readbackBytes{ 4u * sizeof(MeshletInstanceGpu) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"FoliagePaintedReadback" }) };
		RenderGraph graph{ *_device, *_pool };
		scene.FlushUploads(graph);
		foliage.AddGeneratePasses(graph, scene, Vector3f{ 0.0f, 0.0f, 0.0f });
		struct ReadbackData final { RGBufferReadAccess instances{}; };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliagePaintedReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		graph.AddComputePass<ReadbackData>(u8"FoliagePaintedReadbackCopy",
			[&](ComputePassBuilder& builder, ReadbackData& data)
			{
				data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, readbackBytes](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), 0, readbackBytes);
			});
		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		MeshletInstanceGpu records[4]{};
		std::memcpy(records, _device->GetMappedAddress(readback), readbackBytes);

		// 0: 近 = 不透明(fade 0)、位置/スケール/ヨーがそのまま、風スケール bit(0.5→32, 2.0→128)。
		EXPECT_NE(records[0].meshIndex, 0u);
		EXPECT_NEAR(records[0].model[12], 10.0f, 1e-6f);
		EXPECT_NEAR(records[0].model[13], 1.0f, 1e-6f);
		EXPECT_NEAR(RecordMaxScale(records[0]), 1.25f, 1e-6f);
		EXPECT_NEAR(std::atan2(-records[0].model[2], records[0].model[0]), 0.5f, 1e-4f);
		EXPECT_EQ((records[0].flags >> 8) & 0xFFu, 0u) << "近距離はフェードなし";
		EXPECT_EQ((records[0].flags >> 16) & 0xFFu, 32u) << "風の強さ 0.5 → 32/64";
		EXPECT_EQ((records[0].flags >> 24) & 0xFFu, 128u) << "風の速さ 2.0 → 128/64";
		EXPECT_EQ(records[0].pickingId, 5u);
		// 1: フェード帯(40m: t = (50-40)/20 = 0.5 → 1..255 の中間)。
		EXPECT_NE(records[1].meshIndex, 0u);
		const uint32_t fade{ (records[1].flags >> 8) & 0xFFu };
		EXPECT_GT(fade, 100u);
		EXPECT_LT(fade, 160u);
		// 2: 遠 = 棄却(全ゼロ)。3: スケール 0 = 棄却。
		EXPECT_EQ(records[2].meshIndex, 0u);
		EXPECT_EQ(records[2].flags, 0u);
		EXPECT_EQ(records[3].meshIndex, 0u);

		// 選択: pickingId の集合として見える。
		foliage.SetSelected(handle, true);
		ASSERT_EQ(foliage.SelectedPickingIds().size(), 1u);
		EXPECT_EQ(foliage.SelectedPickingIds()[0], 5u);
		foliage.ClearSelection();
		EXPECT_TRUE(foliage.SelectedPickingIds().empty());

		foliage.Release(scene, handle);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 0u);
		_device->DestroyBuffer(readback);
	}

	// 焼き込み配置モード(ProceduralLandscape.md §6.4/§6.6): 16B PlacedInstanceProduct + セクタ表から位置(量子化)・
	// 回転(smallest-three)・スケール(f16)を CS が復元して 128B レコードを書く。CPU 側の Unpack/Decode と一致することを固定する。
	TEST_F(FoliageGpuScatterTest, PlacedRecordsDecodeQuantizedPositionRotationAndScale)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliagePlacedQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		MeshletScene scene{ *_device };
		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache };
		FoliageScatterDesc desc{};
		desc.mesh = &_resource;
		desc.slotMaterials = { MakeDefaultBinding() };
		desc.pickingId = 9;
		desc.cullDistance = 0.0f;
		desc.placedOrigin = Vector3f{ 100.0f, 5.0f, -20.0f };
		desc.placedSectorSize = 128.0f;
		// セクタ (1, 0): base (128, 0)、minY 10、rangeY 40。
		FoliagePlacedSectorGpu sector{};
		sector.baseX = 128.0f;
		sector.baseZ = 0.0f;
		sector.minY = 10.0f;
		sector.rangeY = 40.0f;
		sector.firstInstance = 0;
		sector.count = 3;
		desc.placedSectors.push_back(sector);
		// 0: セクタ中央・y 中間・スケール 1.5・ヨー 90°(smallest-three)。1: 角・スケール 0.75・恒等回転。2: スケール 0 = 棄却。
		const uint32_t yaw90{ PackSmallestThree(FixedQuatFromYaw(kFixedHalfPi)) };
		const uint32_t identity{ PackSmallestThree(FixedQuat{}) };
		PlacedInstanceProduct a{};
		a.px = 32768; a.py = 32768; a.pz = 16384; a.scaleHalf = FixedToHalfBits(F150()); a.rotation = yaw90; a.flags = 0;
		PlacedInstanceProduct b{};
		b.px = 0; b.py = 0; b.pz = 65535; b.scaleHalf = FixedToHalfBits(F075()); b.rotation = identity;
		PlacedInstanceProduct c{};
		c.px = 1000; c.py = 1000; c.pz = 1000; c.scaleHalf = 0; c.rotation = identity;
		desc.placedRecords = { a, b, c };
		desc.placedSectorIndex = { 0, 0, 0 };
		const FoliageScatterHandle handle{ foliage.Acquire(scene, desc) };
		ASSERT_TRUE(handle.IsValid());
		ASSERT_EQ(foliage.CellCount(handle), 3u);

		const uint64_t readbackBytes{ 3u * sizeof(MeshletInstanceGpu) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"FoliagePlacedReadback" }) };
		RenderGraph graph{ *_device, *_pool };
		scene.FlushUploads(graph);
		foliage.AddGeneratePasses(graph, scene, Vector3f{ 0.0f, 0.0f, 0.0f });
		struct ReadbackData final { RGBufferReadAccess instances{}; };
		const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliagePlacedReadback", readback,
			rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
			rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
		graph.AddComputePass<ReadbackData>(u8"FoliagePlacedReadbackCopy",
			[&](ComputePassBuilder& builder, ReadbackData& data)
			{
				data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
				(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
			},
			[readback, readbackBytes](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), 0, readbackBytes);
			});
		graph.Compile();
		const rhi::SyncPoint syncPoint{ graph.Execute() };
		_device->WaitCpu(syncPoint);

		MeshletInstanceGpu records[3]{};
		std::memcpy(records, _device->GetMappedAddress(readback), readbackBytes);
		// 0: 位置 = origin + base + 量子化(32768/65535 × 128 = 64.0)、y = 5 + 10 + 0.5 × 40 = 35、z = −20 + 0 + 32。
		EXPECT_NE(records[0].meshIndex, 0u);
		EXPECT_NEAR(records[0].model[12], 100.0f + 128.0f + 64.0f, 2e-3f);
		EXPECT_NEAR(records[0].model[13], 35.0f, 2e-3f);
		EXPECT_NEAR(records[0].model[14], -20.0f + 32.0f, 2e-3f);
		EXPECT_NEAR(RecordMaxScale(records[0]), 1.5f, 2e-3f);
		// ヨー 90°: 列 0 = (cos, 0, −sin) × s = (0, 0, −1.5)、列 2 = (sin, 0, cos) × s = (1.5, 0, 0)。
		EXPECT_NEAR(records[0].model[0], 0.0f, 6e-3f);
		EXPECT_NEAR(records[0].model[2], -1.5f, 6e-3f);
		EXPECT_NEAR(records[0].model[8], 1.5f, 6e-3f);
		EXPECT_NEAR(records[0].model[10], 0.0f, 6e-3f);
		EXPECT_NEAR(records[0].model[5], 1.5f, 6e-3f);
		EXPECT_EQ(records[0].pickingId, 9u);
		// 1: 角(px 0 / pz 65535)・恒等回転・スケール 0.75。
		EXPECT_NE(records[1].meshIndex, 0u);
		EXPECT_NEAR(records[1].model[12], 100.0f + 128.0f, 2e-3f);
		EXPECT_NEAR(records[1].model[13], 15.0f, 2e-3f);
		EXPECT_NEAR(records[1].model[14], -20.0f + 128.0f, 2e-3f);
		EXPECT_NEAR(records[1].model[0], 0.75f, 6e-3f);
		EXPECT_NEAR(records[1].model[5], 0.75f, 6e-3f);
		EXPECT_NEAR(records[1].model[10], 0.75f, 6e-3f);
		EXPECT_NEAR(records[1].model[2], 0.0f, 6e-3f);
		// 2: スケール 0 = 棄却(全ゼロ)。
		EXPECT_EQ(records[2].meshIndex, 0u);
		EXPECT_EQ(records[2].flags, 0u);

		foliage.Release(scene, handle);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 0u);
		_device->DestroyBuffer(readback);
	}

	// Runtime tier(ProceduralLandscape.md §7): viability 命令列 × footprint 格子 × 種区間。WorldData 無し(平面)で
	// 命令列 = Const v → Output とすると採用率 = acceptProbability × v、種区間 [lo,hi) は互いに素な分割になる。
	TEST_F(FoliageGpuScatterTest, ViabilityModeAcceptsByProgramAndSpeciesInterval)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliageViabilityQuad");
		ASSERT_TRUE(_resource.HasMeshlets());
		_uploads->Flush();

		MeshletScene scene{ *_device };
		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache };
		const auto makeDesc{ [&](const float viability, const float lo, const float hi) {
			FoliageScatterDesc desc{};
			desc.mesh = &_resource;
			desc.slotMaterials = { MakeDefaultBinding() };
			desc.center = Vector3f{ 0.0f, 3.0f, 0.0f };
			desc.radius = 100.0f;
			desc.seed = 9;
			desc.generationRadius = 60.0f;
			desc.footprintCellSize = 4.0f;
			desc.acceptProbability = 0.8f;
			desc.speciesLo = lo;
			desc.speciesHi = hi;
			desc.minScale = 1.0f;
			desc.maxScale = 1.0f;
			PlacementViabilityProgram program{};
			PlacementInstr c{};
			c.op = PlacementOpCode::Const;
			c.p0 = static_cast<Fixed>(viability * 65536.0f);
			program.instrs.push_back(c);
			PlacementInstr out{};
			out.op = PlacementOpCode::Output;
			program.instrs.push_back(out);
			desc.viabilityProgram = PackPlacementProgram(program);
			desc.pickingId = 3;
			return desc;
		} };
		const auto countLive{ [&](const FoliageScatterHandle handle) -> uint32_t {
			const uint32_t cells{ foliage.CellCount(handle) };
			const uint64_t readbackBytes{ static_cast<uint64_t>(cells) * sizeof(MeshletInstanceGpu) };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"FoliageViabilityReadback" }) };
			RenderGraph graph{ *_device, *_pool };
			scene.FlushUploads(graph);
			foliage.AddGeneratePasses(graph, scene, Vector3f{ 0.0f, 0.0f, 0.0f });
			struct ReadbackData final { RGBufferReadAccess instances{}; };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliageViabilityReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			const uint32_t baseSlot{ scene.InstanceCount() - cells };
			graph.AddComputePass<ReadbackData>(u8"FoliageViabilityReadbackCopy",
				[&](ComputePassBuilder& builder, ReadbackData& data)
				{
					data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, readbackBytes, baseSlot](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), static_cast<uint64_t>(baseSlot) * sizeof(MeshletInstanceGpu), readbackBytes);
				});
			graph.Compile();
			const rhi::SyncPoint syncPoint{ graph.Execute() };
			_device->WaitCpu(syncPoint);
			std::vector<MeshletInstanceGpu> records(cells);
			std::memcpy(records.data(), _device->GetMappedAddress(readback), readbackBytes);
			uint32_t live{ 0 };
			for (const MeshletInstanceGpu& r : records)
			{
				live += r.meshIndex != 0 ? 1u : 0u;
			}
			_device->DestroyBuffer(readback);
			return live;
		} };

		// viability 1.0・全種: 生成円(半径 60、セル 4 m)の約 0.8 が採用される。
		const FoliageScatterHandle all{ foliage.Acquire(scene, makeDesc(1.0f, 0.0f, 1.0f)) };
		ASSERT_TRUE(all.IsValid());
		const uint32_t cells{ foliage.CellCount(all) };
		const uint32_t liveAll{ countLive(all) };
		EXPECT_GT(liveAll, 0u);
		EXPECT_LT(liveAll, cells);
		foliage.Release(scene, all);
		// viability 0.5: およそ半分。
		const FoliageScatterHandle half{ foliage.Acquire(scene, makeDesc(0.5f, 0.0f, 1.0f)) };
		const uint32_t liveHalf{ countLive(half) };
		EXPECT_GT(liveHalf, liveAll / 3);
		EXPECT_LT(liveHalf, liveAll * 2 / 3);
		foliage.Release(scene, half);
		// viability 0: 何も置かれない。
		const FoliageScatterHandle none{ foliage.Acquire(scene, makeDesc(0.0f, 0.0f, 1.0f)) };
		EXPECT_EQ(countLive(none), 0u);
		foliage.Release(scene, none);
		// 種区間 [0, 0.3) + [0.3, 1) = 全種と同じ集合(互いに素な分割)。
		const FoliageScatterHandle a{ foliage.Acquire(scene, makeDesc(1.0f, 0.0f, 0.3f)) };
		const uint32_t liveA{ countLive(a) };
		foliage.Release(scene, a);
		const FoliageScatterHandle b{ foliage.Acquire(scene, makeDesc(1.0f, 0.3f, 1.0f)) };
		const uint32_t liveB{ countLive(b) };
		foliage.Release(scene, b);
		EXPECT_EQ(liveA + liveB, liveAll);
		EXPECT_GT(liveA, 0u);
		EXPECT_GT(liveB, liveA);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 0u);
	}

	// M6: インポスタ範囲。アトラス(8×8 = 64 方向)は 1 フレーム 16 方向で 4 フレームかけて焼かれ、焼き上がる
	// までは第 2 範囲がゼロ、焼き上がった後は impostorDistance より遠いセルがメッシュ範囲→インポスタ範囲へ移る。
	TEST_F(FoliageGpuScatterTest, ImpostorRangeBakesAtlasAndSwitchesFarCells)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliageImpostorTree");
		ASSERT_TRUE(_resource.HasMeshlets());
		MaterialSystem materials{ *_device };
		// 既定マテリアル(paramOffset 0)を登録しておく(焼きの masked/resolve が共有バッファを読む)。
		(void)materials.Register(GpuMaterial{});
		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache, _materialShaders.get(), &materials };
		ASSERT_TRUE(foliage.ImpostorQuad().HasMeshlets());
		_uploads->Flush();

		MeshletScene scene{ *_device };
		FoliageScatterDesc desc{};
		desc.mesh = &_resource;
		desc.slotMaterials = { MakeDefaultBinding() };
		desc.center = Vector3f{ 0.0f, 0.0f, 0.0f };
		desc.radius = 6.0f;
		desc.density = 20.0f;
		desc.seed = 3;
		desc.randomYaw = false;
		desc.impostorDistance = 2.0f; // カメラ (0,0,-100) からは全セルが遠い = 焼き上がれば全部インポスタ
		desc.impostorFadeWidth = 1.0f;
		desc.pickingId = 9;
		const FoliageScatterHandle handle{ foliage.Acquire(scene, desc) };
		ASSERT_TRUE(handle.IsValid());
		const uint32_t cellCount{ foliage.CellCount(handle) };
		ASSERT_GT(cellCount, 0u);
		const uint32_t impostorBase{ foliage.ImpostorBaseSlot(handle) };
		ASSERT_NE(impostorBase, 0xFFFFFFFFu);
		EXPECT_EQ(impostorBase, cellCount) << "第 2 範囲はメッシュ範囲の直後";
		EXPECT_EQ(scene.InstanceCount(), 2u * cellCount);
		EXPECT_FALSE(foliage.ImpostorReady(handle));

		const uint64_t readbackBytes{ static_cast<uint64_t>(cellCount) * 2u * sizeof(MeshletInstanceGpu) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"FoliageImpostorReadback" }) };
		std::vector<MeshletInstanceGpu> records(cellCount * 2u);
		const Vector3f camera{ 0.0f, 0.0f, -100.0f };
		const auto runFrame{ [&]() {
			RenderGraph graph{ *_device, *_pool };
			materials.Flush(graph);
			scene.FlushUploads(graph);
			foliage.AddGeneratePasses(graph, scene, camera);
			struct ReadbackData final { RGBufferReadAccess instances{}; };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliageImpostorReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			graph.AddComputePass<ReadbackData>(u8"FoliageImpostorReadbackCopy",
				[&](ComputePassBuilder& builder, ReadbackData& data)
				{
					data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, readbackBytes](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), 0, readbackBytes);
				});
			graph.Compile();
			const rhi::SyncPoint syncPoint{ graph.Execute() };
			_device->WaitCpu(syncPoint);
			std::memcpy(records.data(), _device->GetMappedAddress(readback), readbackBytes);
		} };

		// フレーム 1: 焼き中 = メッシュ範囲に採用セル・インポスタ範囲は全ゼロ。
		runFrame();
		EXPECT_FALSE(foliage.ImpostorReady(handle));
		uint32_t meshLive{ 0 };
		for (uint32_t cell = 0; cell < cellCount; ++cell)
		{
			meshLive += records[cell].meshIndex != 0 ? 1u : 0u;
			EXPECT_EQ(records[cellCount + cell].meshIndex, 0u) << "焼き中にインポスタが出ている cell " << cell;
		}
		ASSERT_GT(meshLive, 0u);

		// 64 方向 / 16 = 4 フレームで焼き上がり、5 フレーム目の生成から切り替わる。
		for (int frame = 0; frame < 4; ++frame) { runFrame(); }
		ASSERT_TRUE(foliage.ImpostorReady(handle));
		runFrame();
		uint32_t impostorLive{ 0 };
		for (uint32_t cell = 0; cell < cellCount; ++cell)
		{
			EXPECT_EQ(records[cell].meshIndex, 0u) << "遠景セルがメッシュのまま cell " << cell;
			const MeshletInstanceGpu& record{ records[cellCount + cell] };
			if (record.meshIndex == 0) { continue; }
			++impostorLive;
			EXPECT_EQ(record.flags & 0x40u, 0x40u) << "Impostor フラグ";
			EXPECT_EQ(record.flags & 0x10u, 0x10u) << "Masked(quad はアルファテスト)";
			EXPECT_EQ(record.flags & 0x80u, 0u) << "完全遠景は反転ディザなし";
			// メッシュの値はメッシュレコードの表(範囲専用 = quad の頂点 + 木の境界球)。
			const MeshletMeshGpu& meshRecord{ scene.MeshRecord(record.meshIndex) };
			EXPECT_EQ(meshRecord.vertexBufferSrv, _device->GetSrvIndex(foliage.ImpostorQuad().VertexBuffer()));
			EXPECT_GT(meshRecord.boundsCenterRadius[3], 0.0f) << "境界球は木のもの";
			EXPECT_EQ(record.pickingId, 9u);
		}
		EXPECT_EQ(impostorLive, meshLive) << "採用セル数はメッシュ→インポスタで不変";

		foliage.Release(scene, handle);
		EXPECT_EQ(scene.VisibleMeshletCapacity(), 0u);
		_device->DestroyBuffer(readback);
	}

	/**
	* カメラ追従格子(generationRadius > 0)ではスロットが毎フレーム別のワールドセルに使い回される。生成円の外・棄却されたセルは
	* メッシュ側だけでなくインポスタ側のスロットも消す(消し忘れると前フレームのインポスタの木が幽霊として残る)。
	* カメラを動かした後、生きているレコード(メッシュ・インポスタとも)はすべて今の生成円の中にあること。
	*/
	TEST_F(FoliageGpuScatterTest, CameraFollowGridLeavesNoStaleImpostorRecords)
	{
		RenderMeshData meshData{ MakeQuadMesh() };
		BuildMeshlets(meshData);
		_resource = StaticMeshRenderResource::Create(*_device, *_uploads, meshData, u8"FoliageGhostTree");
		MaterialSystem materials{ *_device };
		(void)materials.Register(GpuMaterial{});
		FoliageFeature foliage{ *_device, *_uploads, *_shaders, *_psoCache, _materialShaders.get(), &materials };
		_uploads->Flush();

		MeshletScene scene{ *_device };
		FoliageScatterDesc desc{};
		desc.mesh = &_resource;
		desc.slotMaterials = { MakeDefaultBinding() };
		desc.center = Vector3f{ 0.0f, 0.0f, 0.0f };
		desc.radius = 100.0f;
		desc.density = 4.0f;
		desc.seed = 7;
		desc.randomYaw = false;
		desc.generationRadius = 6.0f;
		desc.impostorDistance = 1.0f; // 生成円のほとんどがインポスタ
		desc.impostorFadeWidth = 0.5f;
		const FoliageScatterHandle handle{ foliage.Acquire(scene, desc) };
		ASSERT_TRUE(handle.IsValid());
		const uint32_t cellCount{ foliage.CellCount(handle) };
		ASSERT_GT(cellCount, 0u);
		const uint32_t impostorBase{ foliage.ImpostorBaseSlot(handle) };
		ASSERT_NE(impostorBase, 0xFFFFFFFFu);

		const uint64_t readbackBytes{ static_cast<uint64_t>(cellCount) * 2u * sizeof(MeshletInstanceGpu) };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = readbackBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"FoliageGhostReadback" }) };
		std::vector<MeshletInstanceGpu> records(cellCount * 2u);
		const auto runFrame{ [&](const Vector3f& camera) {
			RenderGraph graph{ *_device, *_pool };
			materials.Flush(graph);
			scene.FlushUploads(graph);
			foliage.AddGeneratePasses(graph, scene, camera);
			struct ReadbackData final { RGBufferReadAccess instances{}; };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"FoliageGhostReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = readbackBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			graph.AddComputePass<ReadbackData>(u8"FoliageGhostReadbackCopy",
				[&](ComputePassBuilder& builder, ReadbackData& data)
				{
					data.instances = builder.Read(scene.InstancesHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, readbackBytes](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.instances), 0, readbackBytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			std::memcpy(records.data(), _device->GetMappedAddress(readback), readbackBytes);
		} };

		// 焼き上がり(インポスタ範囲が書かれ始める)まで同じ位置で回す。
		const Vector3f cameraA{ 0.0f, 0.0f, 0.0f };
		for (uint32_t frame = 0; frame < 6; ++frame) { runFrame(cameraA); }
		ASSERT_TRUE(foliage.ImpostorReady(handle));
		uint32_t impostorLiveA{ 0 };
		for (uint32_t cell = 0; cell < cellCount; ++cell)
		{
			impostorLiveA += records[cellCount + cell].meshIndex != 0 ? 1u : 0u;
		}
		ASSERT_GT(impostorLiveA, 0u) << "前提: インポスタが出ている";

		// カメラを生成円の半径ほど動かす = 多くのスロットが別のワールドセルへ移り、一部は円の外のセルになる。
		const Vector3f cameraB{ 4.5f, 0.0f, 2.5f };
		runFrame(cameraB);
		const float margin{ 1.0f }; // セル中心のジッタ・格子の量子化
		uint32_t live{ 0 };
		for (uint32_t i = 0; i < cellCount * 2u; ++i)
		{
			const MeshletInstanceGpu& record{ records[i] };
			if (record.meshIndex == 0) { continue; }
			++live;
			const float dx{ record.model[12] - cameraB.GetX() };
			const float dz{ record.model[14] - cameraB.GetZ() };
			EXPECT_LE(std::sqrt(dx * dx + dz * dz), desc.generationRadius + margin)
				<< (i < cellCount ? "mesh" : "impostor") << " slot " << i << " が今の生成円の外(前フレームの個体が残っている)";
		}
		EXPECT_GT(live, 0u);

		foliage.Release(scene, handle);
		_device->DestroyBuffer(readback);
	}

	// 焼き込みビュー: center が深度 (0,1) 内の画面中央、center + r·上 が画面上端(y=+1)に写る。
	TEST(FoliageImpostorMath, ViewProjFramesBoundingSphere)
	{
		const Vector3f center{ 3.0f, 1.0f, -2.0f };
		const float radius{ 2.0f };
		const Vector3f dir{ FoliageImpostorCellDirection(4, 4, 8) }; // セル中央付近 = ほぼ真上寄り
		EXPECT_GT(dir.GetY(), 0.0f);
		for (const Vector3f& d : { Vector3f{ 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }, dir, Vector3f{ 0.0f, 1.0f, 0.0f } })
		{
			const Matrix44f viewProj{ FoliageImpostorViewProj(center, radius, d) };
			const Vector4f c{ viewProj * Vector4f{ center.GetX(), center.GetY(), center.GetZ(), 1.0f } };
			EXPECT_NEAR(c.GetX(), 0.0f, 1e-4f);
			EXPECT_NEAR(c.GetY(), 0.0f, 1e-4f);
			EXPECT_GT(c.GetZ(), 0.0f);
			EXPECT_LT(c.GetZ(), 1.0f);
			// 視線に垂直な半径 r の点は画面の縁に写る。
			const Vector3f up{ std::fabs(d.GetY()) < 0.99f ? Vector3f{ 0.0f, 1.0f, 0.0f } : Vector3f{ 0.0f, 0.0f, 1.0f } };
			Vector3f side{ Vector3f::Cross(up, d) };
			side = side.NormalizedUnsafe();
			const Vector4f s{ viewProj * Vector4f{ center.GetX() + side.GetX() * radius, center.GetY() + side.GetY() * radius,
				center.GetZ() + side.GetZ() * radius, 1.0f } };
			EXPECT_NEAR(std::sqrt(s.GetX() * s.GetX() + s.GetY() * s.GetY()), 1.0f, 1e-3f);
			// カメラ側(center + r·d)は手前 = reverse-Z で深度が大きい。
			const Vector4f n{ viewProj * Vector4f{ center.GetX() + d.GetX() * radius, center.GetY() + d.GetY() * radius,
				center.GetZ() + d.GetZ() * radius, 1.0f } };
			EXPECT_GT(n.GetZ(), c.GetZ());
		}
	}
}
