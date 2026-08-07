#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstring>
#include <memory>

// BLAS キャッシュ寿命を実 GPU で検証する。所有者は RenderMeshSystem(全シーン共有)で、
// 参照が消えた mesh render resource の BLAS は tick 猶予(kBlasRetireTicks)後の
// BeginBlasUpdate で回収され、VRAM リークにならないこと(猶予は複数シーンの同時収集対策)。
namespace zen::test
{
	namespace
	{
		class RayTracingSceneTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				if (!_device->SupportsRayTracing())
				{
					GTEST_SKIP() << "レイトレース非対応デバイスのためスキップします。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_uploads = std::make_unique<GpuUploadManager>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_uploads.reset(); // device より先に破棄する(GpuUploadManager の規約)
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; } // WARNING は最適化ヒントなので無視
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] GpuUploadManager& Uploads() { return *_uploads; }

			/** 三角形 1 枚のメッシュ render resource(BLAS の最小ジオメトリ)。 */
			[[nodiscard]] StaticMeshRenderResource CreateTriangleMesh()
			{
				const float vertices[9]{ 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f };
				const uint16_t indices[3]{ 0, 1, 2 };
				const SubMesh subMesh{ .indexCount = 3, .firstIndex = 0, .baseVertex = 0, .materialSlot = 0 };
				return StaticMeshRenderResource::Create(*_device, *_uploads,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(vertices), sizeof(vertices) }, 12,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(indices), sizeof(indices) },
					rhi::IndexFormat::Uint16, Span<const SubMesh>{ &subMesh, 1 }, u8"RtSweepTriangle");
			}

			/** 1 フレーム分: アップロード → Update(収集+sweep) → ビルドパス実行(積まれた場合)。 */
			void RunFrame(RayTracingScene& rayTracing, const MeshFeature& meshes)
			{
				_uploads->Flush();
				RenderGraph graph{ *_device, *_pool };
				rayTracing.Update(graph, meshes);
				if (rayTracing.IsReady())
				{
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
			}

			/** 参照が消えた BLAS の回収を確定させる(tick 猶予ぶんのフレームを回す)。 */
			void RunRetireGrace(RayTracingScene& rayTracing, const MeshFeature& meshes)
			{
				for (uint64_t i{ 0 }; i < RenderMeshSystem::kBlasRetireTicks; ++i)
				{
					RunFrame(rayTracing, meshes);
				}
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<GpuUploadManager> _uploads{};
		};
	}

	// 参照が消えた BLAS は tick 猶予後の Update で回収される(release / hot-reload 差し替え / 全 release)。
	TEST_F(RayTracingSceneTest, SweepsUnreferencedBlas)
	{
		MeshFeature meshes{ Device() };
		RenderMeshSystem meshSystem{ Device(), Uploads() };
		RayTracingScene rayTracing{ Device(), meshSystem };

		StaticMeshRenderResource meshA{ CreateTriangleMesh() };
		StaticMeshRenderResource meshB{ CreateTriangleMesh() };
		const MeshHandle handleA{ meshes.AcquireMesh(meshA, {}, Matrix44f::Identity) };
		const MeshHandle handleB{ meshes.AcquireMesh(meshB, {}, Matrix44f::Identity) };
		RunFrame(rayTracing, meshes);
		EXPECT_TRUE(rayTracing.IsReady());
		EXPECT_EQ(rayTracing.BlasCount(), 2u);

		// release: B の BLAS は tick 猶予後に回収される(直後はまだ生きている=複数シーン対策)。
		meshes.ReleaseMesh(handleB);
		RunFrame(rayTracing, meshes);
		EXPECT_EQ(rayTracing.BlasCount(), 2u);
		RunRetireGrace(rayTracing, meshes);
		EXPECT_EQ(rayTracing.BlasCount(), 1u);

		// hot-reload 相当(新実体へ差し替え): 旧実体の BLAS も猶予後に回収され、溜まらない。
		StaticMeshRenderResource meshA2{ CreateTriangleMesh() };
		meshes.SetMesh(handleA, meshA2, {});
		RunRetireGrace(rayTracing, meshes);
		EXPECT_EQ(rayTracing.BlasCount(), 1u);

		// 全 release: インスタンス 0 のフレームでも sweep は走り、キャッシュは空になる。
		meshes.ReleaseMesh(handleA);
		RunRetireGrace(rayTracing, meshes);
		EXPECT_FALSE(rayTracing.IsReady());
		EXPECT_EQ(rayTracing.BlasCount(), 0u);

		// 再取得: 作り直してまた使える(sweep が壊していない)。
		const MeshHandle handleA3{ meshes.AcquireMesh(meshA2, {}, Matrix44f::Identity) };
		RunFrame(rayTracing, meshes);
		EXPECT_TRUE(rayTracing.IsReady());
		EXPECT_EQ(rayTracing.BlasCount(), 1u);
		meshes.ReleaseMesh(handleA3);

		Device().WaitIdle();
		meshA.Destroy(Device());
		meshA2.Destroy(Device());
		meshB.Destroy(Device());
	}
}
