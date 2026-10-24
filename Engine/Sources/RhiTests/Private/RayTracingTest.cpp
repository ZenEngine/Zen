// レイトレース加速構造(BLAS/TLAS)+ インライン RayQuery のスモークテスト。
// 三角形 1 枚の BLAS → 単一インスタンスの TLAS → CS の RayQuery でヒットを検証する。
// レイトレース非対応のハードウェアでは SKIP する(機能フロアには含めない)。
#include "RhiTestFixture.h"
#include "../Shaders/Generated/TestShaders.h"
#include <cstdint>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <cstring>

namespace zen::test
{
	namespace
	{
		struct RayQueryPush final
		{
			uint32_t tlasIndex;
			uint32_t outputUavIndex;
		};

		struct RayQueryResult final
		{
			uint32_t hit;        // 1 = COMMITTED_TRIANGLE_HIT
			float committedT;    // ヒット距離
			uint32_t instanceId; // ヒットしたインスタンスの InstanceID
		};
	}

	TEST_F(RhiTest, RayQueryHitsTriangle)
	{
		if (!Device().SupportsRayTracing())
		{
			GTEST_SKIP() << "DXR Tier 1.1(インライン RayQuery)非対応のためスキップ";
		}

		// z=0 平面に原点を覆う大きな三角形(シェーダのレイは (0,0,-1) から +Z、t=1 でヒットする)。
		const float vertices[9]{
			-10.0f, -10.0f, 0.0f,
			 30.0f, -10.0f, 0.0f,
			-10.0f,  30.0f, 0.0f,
		};
		const rhi::BufferHandle vertexBuffer{ Device().CreateBuffer({ .sizeInBytes = sizeof(vertices),
			.usage = rhi::BufferUsage::None, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RtTriangle" }) };
		std::memcpy(Device().GetMappedAddress(vertexBuffer), vertices, sizeof(vertices));

		// BLAS(インデックス無しの 1 ジオメトリ)。
		rhi::BlasTriangleGeometry geometry{};
		geometry.vertexBuffer = vertexBuffer;
		geometry.vertexCount = 3;
		geometry.vertexStrideBytes = 12;
		const rhi::AccelStructHandle blas{ Device().CreateBlas({ .geometries = &geometry, .geometryCount = 1,
			.debugName = u8"RtTestBlas" }) };
		ASSERT_TRUE(blas.IsValid());

		// TLAS(単一インスタンス・恒等変換)。
		const rhi::AccelStructHandle tlas{ Device().CreateTlas({ .maxInstances = 1, .debugName = u8"RtTestTlas" }) };
		ASSERT_TRUE(tlas.IsValid());
		ASSERT_NE(Device().GetSrvIndex(tlas), rhi::InvalidBindlessIndex);

		rhi::TlasInstance instance{};
		instance.instanceId = 7; // シェーダが CommittedInstanceID で読み返す
		instance.blas = blas;

		// 出力バッファ(hit / t / instanceId)+ リードバック。
		const rhi::BufferHandle output{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"RtOut" }) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = 16,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RtOutRb" }) };

		const rhi::PipelineHandle pso{ Device().CreateComputePipeline(
			{ .computeShader = AsBytes(shaders::g_CsRayQuery), .debugName = u8"CsRayQueryPSO" }) };

		RayQueryPush push{};
		push.tlasIndex = Device().GetSrvIndex(tlas);
		push.outputUavIndex = Device().GetUavIndex(output);

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
			{
				context.BuildBlas(blas);
				context.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructBuild);
				context.BuildTlas(tlas, zen::Span<const rhi::TlasInstance>{ &instance, 1 });
				context.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructRead);
				context.SetPipeline(pso);
				context.SetPushConstants(push);
				context.Dispatch(1, 1, 1);
				context.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				context.CopyBuffer(readback, 0, output, 0, 16);
			});

		RayQueryResult result{};
		std::memcpy(&result, Device().GetMappedAddress(readback), sizeof(result));
		EXPECT_EQ(result.hit, 1u);
		EXPECT_NEAR(result.committedT, 1.0f, 1.0e-4f);
		EXPECT_EQ(result.instanceId, 7u);

		// ビルド後に BLAS の scratch を返しても BLAS はそのまま使える(TLAS の再ビルド + RayQuery が同じ結果)。
		// 再ビルドしない静的メッシュの BLAS はこれで scratch(本体と同程度の VRAM)を持ち続けない。
		const auto scratchCount = [this]
			{
				return Device().CollectVideoMemoryBreakdown().Category(rhi::VideoMemoryCategory::AccelStructScratch).count;
			};
		const uint32_t scratchBefore{ scratchCount() };
		Device().ReleaseAccelStructScratch(blas);
		Device().ReleaseAccelStructScratch(blas); // 2 回目は何もしない
		EXPECT_EQ(scratchCount(), scratchBefore - 1);

		std::memset(Device().GetMappedAddress(readback), 0, sizeof(RayQueryResult));
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& context)
			{
				context.BuildTlas(tlas, zen::Span<const rhi::TlasInstance>{ &instance, 1 });
				context.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructRead);
				context.SetPipeline(pso);
				context.SetPushConstants(push);
				context.Dispatch(1, 1, 1);
				context.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				context.CopyBuffer(readback, 0, output, 0, 16);
			});
		std::memcpy(&result, Device().GetMappedAddress(readback), sizeof(result));
		EXPECT_EQ(result.hit, 1u) << "scratch を返した BLAS が使えない";
		EXPECT_EQ(result.instanceId, 7u);

		Device().DestroyPipeline(pso);
		Device().DestroyBuffer(readback);
		Device().DestroyBuffer(output);
		Device().DestroyAccelStruct(tlas);
		Device().DestroyAccelStruct(blas);
		Device().DestroyBuffer(vertexBuffer);
	}
}
