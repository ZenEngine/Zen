// MeshFeature::CollectDrawPackets の走査の対象(Docs/Design/RenderBinding.md §2-4):
// view がメッシュレット経路を使う(GBuffer と影の両方をスキップ)なら、従来経路(CPU の packet)が要るインスタンスの集合だけを
// 見る = 静的な不透明インスタンスの数に費用が比例しない。集合は API の更新(Acquire / SetMesh / SetSelected / ClearSelection /
// Release)で維持され、分類の規則は NeedsLegacyPackets。レガシー描画の view とワイヤフレームは全件。
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnMeshCook/RenderMesh.h>           // RenderMeshData / BuildMeshlets(meshlet 付きの資産を作る)
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

namespace zen::test
{
	namespace
	{
		[[nodiscard]] Matrix44f Translation(const float x)
		{
			return Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ x, 0.0f, 0.0f });
		}

		/** PSO のハンドルの「有効」だけを作る(packet は実行しない = 中身は要らない)。 */
		[[nodiscard]] rhi::PipelineHandle FakePipeline(const uint32_t index)
		{
			rhi::PipelineHandle handle{};
			handle.index = index;
			handle.generation = 0;
			return handle;
		}

		class MeshFeatureCollectSubsetTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_uploads = std::make_unique<GpuUploadManager>(*_device);

				// meshlet 無しの資産(= 従来経路でしか描けない)。1 サブメッシュ。
				const float positions[6]{ -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f };
				const uint32_t indices[3]{ 0u, 1u, 0u };
				const SubMesh subMesh{ 3u, 0u, 0, 0u, 0.0f };
				_legacyMesh = StaticMeshRenderResource::Create(*_device, *_uploads,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(positions), sizeof(positions) }, 12u,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(indices), sizeof(indices) }, rhi::IndexFormat::Uint32,
					Span<const SubMesh>{ &subMesh, 1 }, u8"CollectSubsetLegacyMesh");

				// meshlet 付きの資産(クアッド 1 枚 = 1 サブメッシュ)。
				RenderMeshData quad{};
				const float corners[4][2]{ { -0.5f, -0.5f }, { 0.5f, -0.5f }, { -0.5f, 0.5f }, { 0.5f, 0.5f } };
				for (const auto& corner : corners)
				{
					StaticMeshVertex vertex{};
					vertex.position[0] = corner[0];
					vertex.position[1] = corner[1];
					vertex.position[2] = 0.5f;
					vertex.normal[2] = -1.0f;
					quad.vertices.push_back(vertex);
				}
				quad.indices = { 0, 2, 1, 1, 2, 3 };
				quad.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = 6, .materialSlot = 0 });
				quad.boundsMin = Vector3f{ -0.5f, -0.5f, 0.5f };
				quad.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
				BuildMeshlets(quad);
				_meshletMesh = StaticMeshRenderResource::Create(*_device, *_uploads, quad, u8"CollectSubsetMeshletQuad");
				ASSERT_TRUE(_meshletMesh.HasMeshlets());
				_uploads->Flush();
				_meshes = std::make_unique<MeshFeature>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_meshes.reset();
				_legacyMesh.Destroy(*_device);
				_meshletMesh.Destroy(*_device);
				_uploads->Flush();
				_device->WaitIdle();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** メッシュレット経路に乗る結線(GBuffer PSO + リゾルブ PSO が有効)。 */
			[[nodiscard]] static MeshMaterialBinding MeshletBinding()
			{
				MeshMaterialBinding binding{};
				binding.pipeline = FakePipeline(1u);
				binding.resolvePipeline = FakePipeline(2u);
				binding.rtDefaultMaterialLayout = true;
				return binding;
			}

			/** メッシュレット経路に乗る Masked の結線(マスクラスタ PSO あり・影のマスク PSO 無し = 影は従来経路の packet)。 */
			[[nodiscard]] static MeshMaterialBinding MaskedMeshletBinding()
			{
				MeshMaterialBinding binding{ MeshletBinding() };
				binding.masked = true;
				binding.visBufferMaskPipeline = FakePipeline(3u);
				binding.shadowPipeline = FakePipeline(4u);
				return binding;
			}

			[[nodiscard]] MeshHandle AcquireLegacy(const float x)
			{
				return _meshes->AcquireMesh(_legacyMesh, { MeshletBinding() }, Translation(x));
			}

			[[nodiscard]] MeshHandle AcquireMeshlet(const float x, MeshMaterialBinding binding = MeshletBinding())
			{
				return _meshes->AcquireMesh(_meshletMesh, { std::move(binding) }, Translation(x));
			}

			struct Collected final
			{
				size_t visited{ 0 };
				size_t gbuffer{ 0 };
				size_t shadow{ 0 };
				size_t selection{ 0 };
				size_t wireframe{ 0 };
			};

			/** 収集して、見たインスタンスの数と主なリストの packet 数を返す。 */
			[[nodiscard]] Collected Collect(const bool meshletView, const bool wireframe = false, const bool selection = false)
			{
				RenderView view{};
				view.SetDimensions(64, 64);
				DrawListMask mask{};
				mask.Set(DrawListTags::GBuffer);
				mask.Set(DrawListTags::ShadowDepth);
				if (wireframe)
				{
					mask.Set(DrawListTags::Wireframe);
				}
				if (selection)
				{
					mask.Set(DrawListTags::SelectionMask);
				}
				view.SetDrawListMask(mask);
				view.SetMeshletGBufferSkip(meshletView);
				view.SetMeshletShadowSkip(meshletView);
				_meshes->CollectDrawPackets(view);
				return Collected{
					.visited = _meshes->LastCollectVisitedCount(),
					.gbuffer = view.GetDrawPacketCount(DrawListTags::GBuffer),
					.shadow = view.GetDrawPacketCount(DrawListTags::ShadowDepth),
					.selection = view.GetDrawPacketCount(DrawListTags::SelectionMask),
					.wireframe = view.GetDrawPacketCount(DrawListTags::Wireframe),
				};
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			StaticMeshRenderResource _legacyMesh{};
			StaticMeshRenderResource _meshletMesh{};
			std::unique_ptr<MeshFeature> _meshes{};
		};
	}

	// メッシュレット経路の view では、従来経路の packet が要るインスタンスだけを見る。静的な不透明のメッシュレット対応は見ない。
	TEST_F(MeshFeatureCollectSubsetTest, MeshletViewVisitsOnlyInstancesNeedingLegacyPackets)
	{
		std::vector<MeshHandle> statics{};
		for (int32_t i{ 0 }; i < 8; ++i)
		{
			statics.push_back(AcquireMeshlet(static_cast<float>(i)));
		}
		const MeshHandle legacyA{ AcquireLegacy(100.0f) };
		const MeshHandle legacyB{ AcquireLegacy(101.0f) };
		const MeshHandle masked{ AcquireMeshlet(200.0f, MaskedMeshletBinding()) };
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 3u) << "meshlet 無し 2 + Masked 1";
		EXPECT_FALSE(MeshFeature::NeedsLegacyPackets(*_meshes->TryGetInstance(statics[0])));
		EXPECT_TRUE(MeshFeature::NeedsLegacyPackets(*_meshes->TryGetInstance(masked)));

		Collected meshletView{ Collect(/*meshletView*/ true) };
		EXPECT_EQ(meshletView.visited, 3u) << "静的な不透明のメッシュレット対応は走査しない";
		EXPECT_EQ(meshletView.gbuffer, 2u) << "GBuffer の packet は meshlet 無しの 2 つ(Masked は GPU 側が描く)";
		EXPECT_EQ(meshletView.shadow, 3u) << "影は meshlet 無しの 2 つ + 影のマスク PSO が無い Masked の 1 つ";

		const Collected legacyView{ Collect(/*meshletView*/ false) };
		EXPECT_EQ(legacyView.visited, 11u) << "レガシー描画の view は全件";
		EXPECT_EQ(legacyView.gbuffer, 11u);
		EXPECT_EQ(legacyView.shadow, 11u);

		const Collected wireframe{ Collect(/*meshletView*/ true, /*wireframe*/ true) };
		EXPECT_EQ(wireframe.visited, 11u) << "ワイヤフレームは全インスタンスを線で描く = 全件";
		EXPECT_EQ(wireframe.wireframe, 11u);

		// 選択中は集合に入る(SelectionMask の packet を CPU が出す)。解除で外れる。
		_meshes->SetSelected(statics[3], true);
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 4u);
		Collected selected{ Collect(/*meshletView*/ true, /*wireframe*/ false, /*selection*/ true) };
		EXPECT_EQ(selected.visited, 4u);
		EXPECT_EQ(selected.selection, 1u);
		EXPECT_EQ(selected.gbuffer, 2u) << "選択中でもメッシュレット対応の GBuffer は GPU 側";
		_meshes->ClearSelection();
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 3u);
		EXPECT_EQ(Collect(true).visited, 3u);

		// SetMesh で meshlet 無しの資産に変えると入り、戻すと外れる。
		_meshes->SetMesh(statics[5], _legacyMesh, { MeshletBinding() });
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 4u);
		EXPECT_EQ(Collect(true).gbuffer, 3u);
		_meshes->SetMesh(statics[5], _meshletMesh, { MeshletBinding() });
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 3u);

		// Release で外れる(集合は生きているハンドルだけ)。解放後の再取得で slot が再利用されても混ざらない。
		_meshes->ReleaseMesh(legacyA);
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 2u);
		const MeshHandle reused{ AcquireMeshlet(300.0f) };
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 2u) << "再取得したメッシュレット対応は入らない";
		meshletView = Collect(true);
		EXPECT_EQ(meshletView.visited, 2u);
		EXPECT_EQ(meshletView.gbuffer, 1u);
		for (const MeshHandle handle : statics)
		{
			_meshes->ReleaseMesh(handle);
		}
		_meshes->ReleaseMesh(legacyB);
		_meshes->ReleaseMesh(masked);
		_meshes->ReleaseMesh(reused);
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 0u);
		EXPECT_EQ(Collect(true).visited, 0u);
	}

	// 乱数の操作列(取得・資産の差し替え・選択・解放)の後、集合 = NeedsLegacyPackets が true の生きているインスタンス、
	// かつメッシュレット経路の view の packet 数 = 全件走査の view の packet 数(メッシュレット対応の分を除く)。
	TEST_F(MeshFeatureCollectSubsetTest, SetMatchesClassificationUnderRandomOperations)
	{
		std::mt19937 random{ 4201u };
		std::vector<MeshHandle> live{};
		for (int32_t step{ 0 }; step < 400; ++step)
		{
			const uint32_t action{ random() % 6u };
			if (live.empty() || action == 0)
			{
				const bool meshlet{ (random() % 3u) != 0u };
				const bool masked{ meshlet && (random() % 4u) == 0u };
				live.push_back(meshlet ? AcquireMeshlet(static_cast<float>(step), masked ? MaskedMeshletBinding() : MeshletBinding())
					: AcquireLegacy(static_cast<float>(step)));
				continue;
			}
			const size_t pick{ random() % live.size() };
			switch (action)
			{
			case 1:
				_meshes->SetMesh(live[pick], _legacyMesh, { MeshletBinding() });
				break;
			case 2:
				_meshes->SetMesh(live[pick], _meshletMesh, { MeshletBinding() });
				break;
			case 3:
				_meshes->SetSelected(live[pick], (random() % 2u) == 0u);
				break;
			case 4:
				_meshes->ReleaseMesh(live[pick]);
				live[pick] = live.back();
				live.pop_back();
				break;
			default:
				_meshes->ClearSelection();
				break;
			}
		}

		size_t expectedInSet{ 0 };
		size_t expectedLegacyPackets{ 0 };
		for (const MeshHandle handle : live)
		{
			const MeshInstance& instance{ *_meshes->TryGetInstance(handle) };
			const bool needs{ MeshFeature::NeedsLegacyPackets(instance) };
			expectedInSet += needs ? 1u : 0u;
			EXPECT_EQ(instance.legacyPos != MeshInstance::kNoLegacyPos, needs);
			if (!MeshletPathSupported(instance))
			{
				++expectedLegacyPackets; // GBuffer の packet を CPU が出すのは meshlet 経路で描けないものだけ(1 サブメッシュ)
			}
		}
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), expectedInSet);
		const Collected meshletView{ Collect(true, false, true) };
		EXPECT_EQ(meshletView.visited, expectedInSet);
		EXPECT_EQ(meshletView.gbuffer, expectedLegacyPackets);
		const Collected legacyView{ Collect(false, false, true) };
		EXPECT_EQ(legacyView.visited, live.size());
		EXPECT_EQ(legacyView.selection, meshletView.selection) << "選択のマスクはどちらの道でも同じ数";
		for (const MeshHandle handle : live)
		{
			_meshes->ReleaseMesh(handle);
		}
		EXPECT_EQ(_meshes->LegacyPacketInstanceCount(), 0u);
	}
}
