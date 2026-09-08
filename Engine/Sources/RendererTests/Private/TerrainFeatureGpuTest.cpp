#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainMorph.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include "Features/MeshVertexPack.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// TerrainFeature を実 GPU で回し、頂点生成 CS の出力(16B パック頂点)を読み戻して
// 解析ハイトマップ(Blender 出力・E:\analytic_heightmaps。真実 = 同梱 OBJ)と CPU 参照実装(TerrainMorph.h)に突き合わせる。
// - 近景(m=0): 位置 = OBJ の高さ、法線 = 高さ場の中央差分。
// - モーフ帯: 高さ・法線 = TerrainMorph.h の参照実装(CS が規則を正しく鏡写ししていること)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kW{ 513 };
		constexpr uint32_t kN{ kTerrainRenderSamplesPerNode };
		constexpr uint32_t kQ{ kTerrainRenderQuadsPerNode };
		constexpr float kSpacing{ 0.5f };
		constexpr float kHeightScale{ 100.0f };
		const char* const kDataDir{ "E:/analytic_heightmaps" };

		struct Shape final
		{
			std::vector<uint16_t> raw{};      // r16 [row*513+col]
			std::vector<float> objHeights{};  // OBJ の y
			[[nodiscard]] float HeightAt(int32_t col, int32_t row) const
			{
				col = std::clamp(col, 0, static_cast<int32_t>(kW) - 1);
				row = std::clamp(row, 0, static_cast<int32_t>(kW) - 1);
				return static_cast<float>(raw[static_cast<size_t>(row) * kW + col]) / 65535.0f * kHeightScale;
			}
		};

		bool LoadShape(const char* name, Shape& out)
		{
			const std::string base{ std::string{ kDataDir } + "/" + name + "_513" };
			std::ifstream r16{ base + ".r16", std::ios::binary };
			if (!r16) return false;
			out.raw.resize(static_cast<size_t>(kW) * kW);
			r16.read(reinterpret_cast<char*>(out.raw.data()), static_cast<std::streamsize>(out.raw.size() * 2));
			if (!r16) return false;
			std::ifstream obj{ base + ".obj" };
			if (!obj) return false;
			out.objHeights.assign(out.raw.size(), std::nanf(""));
			size_t count{ 0 };
			std::string line{};
			while (std::getline(obj, line))
			{
				if (line.size() < 2 || line[0] != 'v' || line[1] != ' ') continue;
				std::istringstream ss{ line.substr(2) };
				float x{}, y{}, z{};
				ss >> x >> y >> z;
				const long col{ std::lround(x / kSpacing) };
				const long row{ std::lround(z / kSpacing) };
				if (col < 0 || row < 0 || col >= static_cast<long>(kW) || row >= static_cast<long>(kW)) return false;
				out.objHeights[static_cast<size_t>(row) * kW + static_cast<size_t>(col)] = y;
				++count;
			}
			return count == out.raw.size();
		}

		/** 2×2 セクタ・2 段(ルート lod1 + 子 4)の TerrainRenderView 用データ。 */
		struct GpuTerrainData final
		{
			std::vector<uint16_t> nodeHeights[5]{};
			std::vector<TerrainNodeDesc> nodes{};
			TerrainRenderView view{};

			void Build(const Shape& shape)
			{
				nodes.clear();
				const auto fill{ [&](std::vector<uint16_t>& dst, uint32_t baseCol, uint32_t baseRow, uint32_t stride, TerrainNodeDesc& desc) {
					dst.resize(static_cast<size_t>(kN) * kN);
					uint16_t mn{ 0xFFFF }, mx{ 0 };
					for (uint32_t j = 0; j < kN; ++j)
						for (uint32_t i = 0; i < kN; ++i)
						{
							const uint16_t v{ shape.raw[(baseRow + j * stride) * kW + baseCol + i * stride] };
							dst[j * kN + i] = v;
							mn = (std::min)(mn, v);
							mx = (std::max)(mx, v);
						}
					desc.minHeight = static_cast<float>(mn) / 65535.0f * kHeightScale;
					desc.maxHeight = static_cast<float>(mx) / 65535.0f * kHeightScale;
					desc.heights = Span<const uint16_t>{ dst.data(), dst.size() };
				} };
				TerrainNodeDesc root{};
				root.lod = 1; root.gridX = 0; root.gridZ = 0; root.childBase = 1;
				fill(nodeHeights[0], 0, 0, 2, root);
				nodes.push_back(root);
				for (uint32_t k = 0; k < 4; ++k)
				{
					TerrainNodeDesc child{};
					child.lod = 0; child.gridX = static_cast<int32_t>(k & 1); child.gridZ = static_cast<int32_t>(k >> 1);
					fill(nodeHeights[1 + k], (k & 1) * kQ, (k >> 1) * kQ, 1, child);
					nodes.push_back(child);
				}
				view = TerrainRenderView{};
				view.sampleSpacing = kSpacing;
				view.heightOffset = 0.0f;
				view.heightScale = kHeightScale;
				view.sectorsX = 2; view.sectorsZ = 2;
				view.lodCount = 2; view.rootCount = 1;
				view.nodes = Span<const TerrainNodeDesc>{ nodes.data(), nodes.size() };
			}
		};

		class TerrainFeatureGpuTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				if (!std::filesystem::exists(std::string{ kDataDir } + "/saddle_513.r16"))
				{
					GTEST_SKIP() << kDataDir << " が無い";
				}
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_materials = std::make_unique<MaterialSystem>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
				_meshFeature = std::make_unique<MeshFeature>(*_device);
				_meshFeature->SetMaterialSystem(_materials.get());
				_terrain = std::make_unique<TerrainFeature>(*_device, *_uploads, *_shaders, *_psoCache, *_materialShaders, *_meshFeature);
			}

			void TearDown() override
			{
				if (!_device) return;
				_device->WaitIdle();
				_terrain.reset();
				if (_resource) { _resource->Destroy(*_device); _resource.reset(); }
				_meshFeature.reset();
				_materialShaders.reset();
				_materials.reset();
				_uploads.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) continue;
					ADD_FAILURE() << text;
				}
			}

			TerrainHandle Acquire(const Shape& shape, const float lodDistanceScale)
			{
				_data.Build(shape);
				_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, _data.view);
				EXPECT_NE(_resource, nullptr);
				_uploads->Flush();
				return _terrain->Acquire(*_resource, Matrix44f::Identity, 1, lodDistanceScale);
			}

			void RunFrame(const Vector3f& camera)
			{
				const uint64_t frame{ ++_frame }; // FrameGate は単調フレーム契約(同じ index は no-op)
				_terrain->UpdateLod(camera, frame);
				_uploads->Flush();
				RenderGraph graph{ *_device, *_pool };
				_materials->Flush(graph);
				_terrain->AddPasses(graph, frame);
				_uploads->Flush();
				graph.Compile();
				graph.Execute();
				_device->WaitIdle();
			}

			std::vector<std::byte> Readback(const rhi::BufferHandle source)
			{
				const uint64_t size{ _device->GetBufferDesc(source).sizeInBytes };
				rhi::BufferDesc desc{};
				desc.sizeInBytes = size;
				desc.usage = rhi::BufferUsage::CopyDst;
				desc.memory = rhi::MemoryAccess::Readback;
				desc.debugName = u8"TerrainVertexReadback";
				const rhi::BufferHandle readback{ _device->CreateBuffer(desc) };
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->Barrier(rhi::PipelineAccess::SrvNonPixel, rhi::PipelineAccess::CopySrc);
				context->CopyBuffer(readback, 0, source, 0, size);
				context->Barrier(rhi::PipelineAccess::CopySrc, rhi::PipelineAccess::SrvNonPixel);
				rhi::CommandContext* contexts[]{ context };
				const rhi::SyncPoint sync{ _device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
				_device->WaitCpu(sync);
				std::vector<std::byte> bytes(static_cast<size_t>(size));
				std::memcpy(bytes.data(), _device->GetMappedAddress(readback), bytes.size());
				_device->DestroyBuffer(readback);
				return bytes;
			}

			struct DecodedVertex final
			{
				int32_t x, z;
				float px, py, pz;
				float nx, ny, nz;
			};

			static DecodedVertex Decode(const std::byte* bytes, const TerrainActiveNode& node, const uint32_t vertexIndex)
			{
				const uint32_t patch{ vertexIndex / 81 };
				const uint32_t local{ vertexIndex % 81 };
				DecodedVertex v{};
				v.x = static_cast<int32_t>((patch % 32) * 8 + local % 9);
				v.z = static_cast<int32_t>((patch / 32) * 8 + local / 9);
				uint32_t words[4]{};
				std::memcpy(words, bytes + kPackedMeshVertexHeaderBytes + static_cast<size_t>(vertexIndex) * kPackedMeshVertexStride, 16);
				const int16_t sx{ static_cast<int16_t>(words[0] & 0xFFFFu) };
				const int16_t sy{ static_cast<int16_t>(words[0] >> 16) };
				const int16_t sz{ static_cast<int16_t>(words[1] & 0xFFFFu) };
				v.px = node.quantBias[0] + static_cast<float>(sx) * node.quantStep;
				v.py = node.quantBias[1] + static_cast<float>(sy) * node.quantStep;
				v.pz = node.quantBias[2] + static_cast<float>(sz) * node.quantStep;
				const int16_t packedNormal[2]{ static_cast<int16_t>(words[2] & 0xFFFFu), static_cast<int16_t>(words[2] >> 16) };
				float n[3]{};
				DecodeOctNormalSnorm16(packedNormal, n);
				v.nx = n[0]; v.ny = n[1]; v.nz = n[2];
				return v;
			}

			/** 高さ場全体の中央差分法線(stride サンプル。地形の端は片側)。GPU の NormalAtLevel と同じ規則。 */
			static std::array<float, 3> ReferenceNormal(const Shape& shape, const int32_t col, const int32_t row, const int32_t stride)
			{
				const int32_t last{ static_cast<int32_t>(kW) - 1 };
				const bool hasNegX{ col - stride >= 0 }, hasPosX{ col + stride <= last };
				const bool hasNegZ{ row - stride >= 0 }, hasPosZ{ row + stride <= last };
				const float hx0{ shape.HeightAt(hasNegX ? col - stride : col, row) };
				const float hx1{ shape.HeightAt(hasPosX ? col + stride : col, row) };
				const float hz0{ shape.HeightAt(col, hasNegZ ? row - stride : row) };
				const float hz1{ shape.HeightAt(col, hasPosZ ? row + stride : row) };
				const float dxSpan{ static_cast<float>((hasNegX ? stride : 0) + (hasPosX ? stride : 0)) * kSpacing };
				const float dzSpan{ static_cast<float>((hasNegZ ? stride : 0) + (hasPosZ ? stride : 0)) * kSpacing };
				const float dhdx{ (hx1 - hx0) / (std::max)(dxSpan, 1e-4f) };
				const float dhdz{ (hz1 - hz0) / (std::max)(dzSpan, 1e-4f) };
				const float len{ std::sqrt(dhdx * dhdx + 1.0f + dhdz * dhdz) };
				return { -dhdx / len, 1.0f / len, -dhdz / len };
			}

			static float AngleBetween(const float ax, const float ay, const float az, const std::array<float, 3>& b)
			{
				const float d{ std::clamp(ax * b[0] + ay * b[1] + az * b[2], -1.0f, 1.0f) };
				return std::acos(d);
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<MaterialSystem> _materials{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<MeshFeature> _meshFeature{};
			std::unique_ptr<TerrainFeature> _terrain{};
			std::unique_ptr<TerrainRenderResource> _resource{};
			GpuTerrainData _data{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(TerrainFeatureGpuTest, NearCameraVerticesMatchBlenderReference)
	{
		// 全 4 セクタが LOD0・m=0(scale 2: 分割 256m / モーフ開始 0.6×512=307m > 中心から最遠角 181m)。
		for (const char* name : { "saddle", "sine", "pyramid", "step", "slope", "plane" })
		{
			Shape shape{};
			ASSERT_TRUE(LoadShape(name, shape)) << name;
			const TerrainHandle handle{ Acquire(shape, 2.0f) };
			RunFrame(Vector3f{ 128.0f, 50.0f, 128.0f });
			const TerrainInstance* instance{ _terrain->GetInstance(handle) };
			ASSERT_NE(instance, nullptr);
			ASSERT_EQ(instance->active.size(), 4u) << name;

			float maxPosErr{ 0.0f }, maxXzErr{ 0.0f }, maxAngle{ 0.0f };
			size_t checked{ 0 };
			for (const TerrainActiveNode& active : instance->active)
			{
				const TerrainNodeRenderResource& node{ _resource->Nodes()[active.nodeIndex] };
				ASSERT_EQ(node.lod, 0u);
				EXPECT_EQ(active.edgeLodDelta, 0u);
				const std::vector<std::byte> bytes{ Readback(active.vertexBuffer) };
				for (uint32_t v = 0; v < kTerrainRenderVerticesPerNode; ++v)
				{
					const DecodedVertex d{ Decode(bytes.data(), active, v) };
					const int32_t col{ node.gridX * static_cast<int32_t>(kQ) + d.x };
					const int32_t row{ node.gridZ * static_cast<int32_t>(kQ) + d.z };
					maxXzErr = (std::max)({ maxXzErr, std::fabs(d.px - static_cast<float>(d.x) * kSpacing), std::fabs(d.pz - static_cast<float>(d.z) * kSpacing) });
					maxPosErr = (std::max)(maxPosErr, std::fabs(d.py - shape.objHeights[static_cast<size_t>(row) * kW + col]));
					maxAngle = (std::max)(maxAngle, AngleBetween(d.nx, d.ny, d.nz, ReferenceNormal(shape, col, row, 1)));
					++checked;
				}
			}
			// 量子化格子 = 2^-8(128m ノード)→ 半格子 ≈ 2mm、R16 半段 0.76mm。
			EXPECT_LT(maxXzErr, 3.0e-3f) << name;
			EXPECT_LT(maxPosErr, 4.0e-3f) << name << " 表示高さ vs OBJ";
			EXPECT_LT(maxAngle, 0.01f) << name << " 法線 vs 中央差分(rad)";
			std::printf("[analytic-gpu] %-8s vertices=%zu xz=%.2fmm y=%.2fmm normal=%.4frad\n", name, checked, maxXzErr * 1000.0f, maxPosErr * 1000.0f, maxAngle);
			_terrain->Release(handle);
			_device->WaitIdle();
			_resource->Destroy(*_device);
			_resource.reset();
		}
	}

	TEST_F(TerrainFeatureGpuTest, MorphBandMatchesCpuReference)
	{
		// カメラを地形の外(x=-100)に置く: ルートは分割(距離 100 < 512)、子は LOD0 のまま。
		// 子の点は距離 ≈ 100〜600m = 段 0 のモーフ帯 [307, 512) をまたぐ(混在)。GPU の高さ・法線が参照実装と一致すること。
		Shape shape{};
		ASSERT_TRUE(LoadShape("sine", shape));
		const TerrainHandle handle{ Acquire(shape, 2.0f) };
		const Vector3f camera{ -100.0f, 20.0f, 64.0f };
		RunFrame(camera);
		const TerrainInstance* instance{ _terrain->GetInstance(handle) };
		ASSERT_NE(instance, nullptr);
		ASSERT_EQ(instance->active.size(), 4u);

		float maxHeightErr{ 0.0f }, maxAngle{ 0.0f };
		size_t morphed{ 0 };
		for (const TerrainActiveNode& active : instance->active)
		{
			const TerrainNodeRenderResource& node{ _resource->Nodes()[active.nodeIndex] };
			TerrainMorphParams p{};
			p.levels = 1;
			p.lod = 0;
			p.splitDistance = 128.0f * 2.0f;
			p.edgeLodDelta = active.edgeLodDelta;
			p.cameraLocal = camera;
			p.spacing0 = kSpacing;
			p.sampleBaseLod0X = static_cast<uint32_t>(node.gridX) * kQ;
			p.sampleBaseLod0Z = static_cast<uint32_t>(node.gridZ) * kQ;
			const auto fetch{ [&](int32_t x, int32_t z) { return shape.HeightAt(node.gridX * static_cast<int32_t>(kQ) + x, node.gridZ * static_cast<int32_t>(kQ) + z); } };
			const auto normalAt{ [&](int32_t x, int32_t z, int32_t stride) { return ReferenceNormal(shape, node.gridX * static_cast<int32_t>(kQ) + x, node.gridZ * static_cast<int32_t>(kQ) + z, stride); } };
			const std::vector<std::byte> bytes{ Readback(active.vertexBuffer) };
			for (uint32_t v = 0; v < kTerrainRenderVerticesPerNode; ++v)
			{
				const DecodedVertex d{ Decode(bytes.data(), active, v) };
				float refHeight{};
				std::array<float, 3> refNormal{};
				EvaluateTerrainDisplayed(p, d.x, d.z, fetch, normalAt, refHeight, refNormal);
				maxHeightErr = (std::max)(maxHeightErr, std::fabs(d.py - refHeight));
				maxAngle = (std::max)(maxAngle, AngleBetween(d.nx, d.ny, d.nz, refNormal));
				if (std::fabs(refHeight - fetch(d.x, d.z)) > 1e-3f) ++morphed;
			}
		}
		EXPECT_GT(morphed, 0u) << "テストの前提: モーフが実際に起きている";
		EXPECT_LT(maxHeightErr, 6.0e-3f) << "GPU 表示高さ vs CPU 参照";
		EXPECT_LT(maxAngle, 0.01f) << "GPU 法線 vs CPU 参照(rad)";
		std::printf("[analytic-gpu] morph band: morphed=%zu y=%.2fmm normal=%.4frad\n", morphed, maxHeightErr * 1000.0f, maxAngle);
	}
}
