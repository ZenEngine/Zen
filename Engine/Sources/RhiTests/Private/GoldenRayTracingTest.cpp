#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/Rhi.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <vector>

// @thirdparty Begin - agfx
// レイトレース(BLAS/TLAS + インライン RayQuery)の golden 照合テストは agfx の src/agfx/agfx_tests/tests/
// test_rt_trace_triangle.cpp / test_rt_ray_attributes.cpp / test_rt_scratch_and_opacity.cpp / test_rt_tlas_instances.cpp /
// test_rt_as_operations.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
//
// ジオメトリ・カメラ・色の式はテストの記述と golden の画素から復元したもの(Shaders/RayQueryGolden.slang)。
// 画像はすべて 64x64 RGBA8。カメラは正射影で原点 z = -1 から +Z へ撃つので、z = 0 の三角形は t = 1(G = 128)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };

		// RayQueryGolden.slang の cbuffer RayGoldenPush と一致。
		struct RayGoldenPush final
		{
			uint32_t tlasIndex{ 0 };
			uint32_t outputUavIndex{ 0 };
			uint32_t pad[2]{};
		};
		static_assert(sizeof(RayGoldenPush) == 16);

		// 三角形 1 枚(z = 0、面積 1.0 = 1024 画素)。頂点順はバリセントリックの golden で確定(v1 = 左下、v2 = 右下)。
		constexpr float kTriangleVertices[]{
			 0.0f,  0.75f, 0.0f,
			-0.8f, -0.5f,  0.0f,
			 0.8f, -0.5f,  0.0f,
		};

		// refit の代わりに再ビルドするテストの「移動後」の三角形(z = 0.8 → t = 1.8 → G = 0.9)。
		constexpr float kMovedTriangleVertices[]{
			 0.35f,  0.30f, 0.8f,
			-0.2f,  -0.35f, 0.8f,
			 0.85f, -0.35f, 0.8f,
		};

		// 1 ジオメトリに 3 プリミティブ(PrimitiveIndex = インデックス順)。z が違うので重なりは手前が勝つ。
		constexpr float kMultiTriangleVertices[]{
			-0.9f,  0.6f, 0.2f,   -0.9f, -0.6f, 0.2f,   -0.1f, -0.6f, 0.2f, // prim 0
			 0.0f,  0.7f, 0.6f,   -0.4f, -0.3f, 0.6f,    0.4f, -0.3f, 0.6f, // prim 1
			 0.2f,  0.5f, 1.0f,    0.2f, -0.7f, 1.0f,    0.9f, -0.7f, 1.0f, // prim 2
		};

		constexpr uint32_t kTriangleIndices[]{ 0, 1, 2 };
		constexpr uint32_t kMultiTriangleIndices[]{ 0, 1, 2, 3, 4, 5, 6, 7, 8 };

		using Rgba8 = GoldenRhiTest::Rgba8;
		constexpr Rgba8 kBlack{ 0, 0, 0, 255 };

		/** 平行移動だけのインスタンス。 */
		[[nodiscard]] rhi::TlasInstance MakeInstance(rhi::AccelStructHandle blas, float x, float y, float z, uint32_t instanceId)
		{
			rhi::TlasInstance instance{};
			instance.transform[3] = x;
			instance.transform[7] = y;
			instance.transform[11] = z;
			instance.instanceId = instanceId;
			instance.blas = blas;
			return instance;
		}

		[[nodiscard]] bool Near(const uint8_t* pixel, const Rgba8& expected, uint8_t tolerance)
		{
			const uint8_t e[4]{ expected.r, expected.g, expected.b, expected.a };
			for (uint32_t c{ 0 }; c < 4; ++c)
			{
				const int32_t d{ static_cast<int32_t>(pixel[c]) - static_cast<int32_t>(e[c]) };
				if (d > tolerance || -d > tolerance)
				{
					return false;
				}
			}
			return true;
		}

		/** expected と許容差以内の画素数。 */
		[[nodiscard]] uint32_t CountPixels(const TestImage& image, const Rgba8& expected, uint8_t tolerance = 1)
		{
			uint32_t count{ 0 };
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					count += Near(image.PixelAt(x, y), expected, tolerance) ? 1u : 0u;
				}
			}
			return count;
		}

		/** 全画素が palette のどれかに一致し、palette の各色が 1 画素以上あるか。 */
		[[nodiscard]] ::testing::AssertionResult PixelsInPalette(const TestImage& image, std::initializer_list<Rgba8> palette,
			uint8_t tolerance = 1)
		{
			std::vector<uint32_t> counts(palette.size(), 0u);
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const uint8_t* p{ image.PixelAt(x, y) };
					bool found{ false };
					size_t index{ 0 };
					for (const Rgba8& color : palette)
					{
						if (Near(p, color, tolerance))
						{
							++counts[index];
							found = true;
							break;
						}
						++index;
					}
					if (!found)
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") = (" << static_cast<uint32_t>(p[0]) << ","
							<< static_cast<uint32_t>(p[1]) << "," << static_cast<uint32_t>(p[2]) << "," << static_cast<uint32_t>(p[3])
							<< ") が想定の色のどれでもない";
					}
				}
			}
			size_t index{ 0 };
			for (const Rgba8& color : palette)
			{
				if (counts[index] == 0)
				{
					return ::testing::AssertionFailure() << "色 (" << static_cast<uint32_t>(color.r) << "," << static_cast<uint32_t>(color.g) << ","
						<< static_cast<uint32_t>(color.b) << "," << static_cast<uint32_t>(color.a) << ") の画素が無い";
				}
				++index;
			}
			return ::testing::AssertionSuccess();
		}

		/** 全画素の channel が values のどれかに一致し、values の各値が 1 画素以上あるか。 */
		[[nodiscard]] ::testing::AssertionResult ChannelValuesAre(const TestImage& image, uint32_t channel, std::initializer_list<uint8_t> values,
			uint8_t tolerance = 1)
		{
			std::vector<uint32_t> counts(values.size(), 0u);
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const int32_t v{ image.PixelAt(x, y)[channel] };
					bool found{ false };
					size_t index{ 0 };
					for (const uint8_t value : values)
					{
						const int32_t d{ v - static_cast<int32_t>(value) };
						if (d <= tolerance && -d <= tolerance)
						{
							++counts[index];
							found = true;
							break;
						}
						++index;
					}
					if (!found)
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") のチャンネル " << channel << " = " << v << " が想定外";
					}
				}
			}
			size_t index{ 0 };
			for (const uint8_t value : values)
			{
				if (counts[index] == 0)
				{
					return ::testing::AssertionFailure() << "チャンネル " << channel << " = " << static_cast<uint32_t>(value) << " の画素が無い";
				}
				++index;
			}
			return ::testing::AssertionSuccess();
		}
	}

	/**
	* レイトレースの golden 照合テスト。BLAS/TLAS を作ってインライン RayQuery の CS で 64x64 へ撃ち、golden と比べる。
	* レイトレース非対応のハードウェアでは既存の RhiTest.RayQueryHitsTriangle と同じく理由付きで SKIP する
	* (レイトレースは機能フロアに含めない。CreateBlas/CreateTlas が無効ハンドルを返すため撃てない)。
	*/
	class GoldenRayTracingTest : public GoldenRhiTest
	{
	public:
		void SetUp() override
		{
			GoldenRhiTest::SetUp();
			if (IsSkipped() || HasFatalFailure())
			{
				return;
			}
			if (!Device().SupportsRayTracing())
			{
				GTEST_SKIP() << "DXR Tier 1.1(インライン RayQuery)非対応のためスキップ";
			}
		}

		void TearDown() override
		{
			// SubmitAndWait は毎回 CPU 待ちするので、ここでは GPU は使い終わっている。
			for (const rhi::AccelStructHandle handle : _accelStructs)
			{
				Device().DestroyAccelStruct(handle);
			}
			for (const rhi::BufferHandle buffer : _buffers)
			{
				Device().DestroyBuffer(buffer);
			}
			_accelStructs.clear();
			_buffers.clear();
			GoldenRhiTest::TearDown();
		}

	protected:
		/** CPU から書ける頂点/インデックスバッファ(破棄は TearDown)。 */
		[[nodiscard]] rhi::BufferHandle CreateGeometryBuffer(const void* data, uint64_t sizeInBytes, const char8_t* name)
		{
			const rhi::BufferHandle buffer{ CreateUploadBuffer(data, sizeInBytes, rhi::BufferUsage::None, name) };
			_buffers.push_back(buffer);
			return buffer;
		}

		/** 1 ジオメトリの BLAS(32bit インデックス・float3 位置)。ビルドは Trace の blasesToBuild で行う。 */
		[[nodiscard]] rhi::AccelStructHandle CreateBlas(rhi::BufferHandle vertexBuffer, uint32_t vertexCount, rhi::BufferHandle indexBuffer,
			uint32_t indexCount, bool opaque, const char8_t* name, bool allowUpdate = false, bool allowCompaction = false)
		{
			rhi::BlasTriangleGeometry geometry{};
			geometry.vertexBuffer = vertexBuffer;
			geometry.vertexCount = vertexCount;
			geometry.vertexStrideBytes = 12;
			geometry.indexBuffer = indexBuffer;
			geometry.indexCount = indexCount;
			geometry.opaque = opaque;
			const rhi::AccelStructHandle blas{ Device().CreateBlas({ .geometries = &geometry, .geometryCount = 1,
				.allowUpdate = allowUpdate, .allowCompaction = allowCompaction, .debugName = name }) };
			if (blas.IsValid())
			{
				_accelStructs.push_back(blas);
			}
			return blas;
		}

		/** 三角形 1 枚の BLAS。 */
		[[nodiscard]] rhi::AccelStructHandle CreateTriangleBlas(bool opaque = true)
		{
			const rhi::BufferHandle vertices{ CreateGeometryBuffer(kTriangleVertices, sizeof(kTriangleVertices), u8"RtGoldenTriangleVb") };
			const rhi::BufferHandle indices{ CreateGeometryBuffer(kTriangleIndices, sizeof(kTriangleIndices), u8"RtGoldenTriangleIb") };
			return CreateBlas(vertices, 3, indices, 3, opaque, u8"RtGoldenTriangleBlas");
		}

		/** 1 ジオメトリ 3 プリミティブの BLAS。 */
		[[nodiscard]] rhi::AccelStructHandle CreateMultiTriangleBlas()
		{
			const rhi::BufferHandle vertices{ CreateGeometryBuffer(kMultiTriangleVertices, sizeof(kMultiTriangleVertices), u8"RtGoldenMultiVb") };
			const rhi::BufferHandle indices{ CreateGeometryBuffer(kMultiTriangleIndices, sizeof(kMultiTriangleIndices), u8"RtGoldenMultiIb") };
			return CreateBlas(vertices, 9, indices, 9, true, u8"RtGoldenMultiBlas");
		}

		/**
		* blasesToBuild をビルド(blasToUpdate があれば updateSources の頂点で更新)→ instances で TLAS をビルド →
		* shader で 64x64 へ撃って読み戻す。TLAS はこの呼び出しごとに作る(破棄は TearDown)。
		*/
		[[nodiscard]] TestImage Trace(zen::Span<const rhi::AccelStructHandle> blasesToBuild, zen::Span<const rhi::TlasInstance> instances,
			zen::Span<const std::byte> shader, rhi::AccelStructHandle blasToUpdate = {}, zen::Span<const rhi::BlasVertexSource> updateSources = {})
		{
			const rhi::AccelStructHandle tlas{ Device().CreateTlas({ .maxInstances = static_cast<uint32_t>(instances.size()),
				.debugName = u8"RtGoldenTlas" }) };
			if (!tlas.IsValid())
			{
				ADD_FAILURE() << "TLAS を生成できない";
				return {};
			}
			_accelStructs.push_back(tlas);
			if (Device().GetSrvIndex(tlas) == rhi::InvalidBindlessIndex)
			{
				ADD_FAILURE() << "TLAS の SRV が無い";
				return {};
			}

			rhi::TextureCreateDesc outputDesc{};
			outputDesc.width = kSize;
			outputDesc.height = kSize;
			outputDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			outputDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
			outputDesc.debugName = u8"RtGoldenOutput";
			const rhi::TextureHandle output{ Device().CreateTexture(outputDesc) };
			const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = shader, .debugName = u8"RtGoldenPSO" }) };

			const RayGoldenPush push{ .tlasIndex = Device().GetSrvIndex(tlas), .outputUavIndex = Device().GetUavIndex(output) };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					for (const rhi::AccelStructHandle blas : blasesToBuild)
					{
						ctx.BuildBlas(blas);
					}
					if (blasToUpdate.IsValid())
					{
						ctx.UpdateBlas(blasToUpdate, updateSources);
					}
					if (!blasesToBuild.empty() || blasToUpdate.IsValid())
					{
						ctx.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructBuild);
					}
					ctx.BuildTlas(tlas, instances);
					ctx.Barrier(rhi::PipelineAccess::AccelStructBuild, rhi::PipelineAccess::AccelStructRead);
					ctx.TextureLayoutBarrier({ .texture = output, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(kSize / 8, kSize / 8, 1);
					ctx.TextureLayoutBarrier({ .texture = output, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackRgba8(output) };
			Device().DestroyPipeline(pso);
			Device().DestroyTexture(output);
			return image;
		}

		/** TearDown で破棄する加速構造に加える。 */
		void TrackAccelStruct(rhi::AccelStructHandle handle) { _accelStructs.push_back(handle); }

	private:
		std::vector<rhi::BufferHandle> _buffers{};
		std::vector<rhi::AccelStructHandle> _accelStructs{};
	};

	// 三角形 1 枚・単一インスタンス(恒等)。三角形 1024 画素が (255, 128, 0)(t = 1)、他は黒。
	TEST_F(GoldenRayTracingTest, TraceTriangleOneGeometry)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 255, 128, 0, 255 }), 1024u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 128, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_trace_triangle_one_geometry.png"));
	}

	// 1 ジオメトリに 3 プリミティブ(インデックスの並びとプリミティブ順)。z = 0.2 / 0.6 / 1.0 → G = 153 / 204 / 255。
	TEST_F(GoldenRayTracingTest, TraceTriangleMultipleGeometry)
	{
		const rhi::AccelStructHandle blas{ CreateMultiTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 153, 0, 255 }, { 255, 204, 0, 255 }, { 255, 255, 0, 255 } }));
		// 見える画素数(prim 1 が prim 2 の一部を隠す)。
		EXPECT_EQ(CountPixels(image, { 255, 153, 0, 255 }), 494u);
		EXPECT_EQ(CountPixels(image, { 255, 204, 0, 255 }), 416u);
		EXPECT_EQ(CountPixels(image, { 255, 255, 0, 255 }), 376u);
		EXPECT_TRUE(MatchesGolden(image, "rt_trace_triangle_multiple_geometry.png"));
	}

	// バリセントリック: R = v1 の重み(左下で 1)、G = v2 の重み(右下で 1)、B = 0。
	TEST_F(GoldenRayTracingTest, RayBarycentrics)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenAttributes)) };
		ASSERT_EQ(image.width, kSize);

		// 重みの和は 1 以下(各成分の丸めで最大 +1)。B は PrimitiveIndex + InstanceID = 0。
		uint32_t wrong{ 0 };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const uint8_t* p{ image.PixelAt(x, y) };
				const uint32_t sum{ static_cast<uint32_t>(p[0]) + static_cast<uint32_t>(p[1]) };
				wrong += (sum > 256u || p[2] != 0 || p[3] != 255) ? 1u : 0u;
			}
		}
		EXPECT_EQ(wrong, 0u) << "バリセントリックの和が 1 を超える、または B/A が想定外";
		EXPECT_TRUE(MatchesGolden(image, "rt_ray_barycentrics.png"));
	}

	// PrimitiveIndex: 1 ジオメトリ 3 プリミティブで B = prim / 8 → 0 / 32 / 64(ジオメトリを分けると 0 から振り直されて崩れる)。
	TEST_F(GoldenRayTracingTest, RayPrimitiveId)
	{
		const rhi::AccelStructHandle blas{ CreateMultiTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenAttributes)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_TRUE(ChannelValuesAre(image, 2, { 0, 32, 64 }));
		EXPECT_TRUE(MatchesGolden(image, "rt_ray_primitive_id.png"));
	}

	// InstanceID: 同じ BLAS を ID 3 / 5 / 6 で 3 つ置く → B = 96 / 159 / 191。重なりは z の小さい方。
	TEST_F(GoldenRayTracingTest, RayUserId)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{
			MakeInstance(blas, -0.5f, 0.3f, 0.2f, 3),
			MakeInstance(blas, 0.0f, -0.2f, 0.8f, 5),
			MakeInstance(blas, 0.5f, 0.3f, 1.4f, 6) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenAttributes)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_TRUE(ChannelValuesAre(image, 2, { 0, 96, 159, 191 }));
		EXPECT_TRUE(MatchesGolden(image, "rt_ray_user_id.png"));
	}

	// 非不透明ジオメトリは RayQuery の候補ループに CANDIDATE_NON_OPAQUE_TRIANGLE として現れ、確定しなければ青
	// (赤 = 不透明フラグが無視された、黒 = ジオメトリが消えた)。元のテストと同じくインスタンス側も非不透明(ForceNonOpaque)。
	TEST_F(GoldenRayTracingTest, RayNonOpaqueCandidate)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas(false) };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		rhi::TlasInstance instance{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		instance.flags = rhi::TlasInstanceFlags::ForceNonOpaque;
		const rhi::TlasInstance instances[]{ instance };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenOpacity)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 0, 0, 255, 255 }), 1024u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 0, 0, 255, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_ray_non_opaque.png"));
	}

	// 不透明ジオメトリは候補ループに来ずに自動で確定する → 棄却するシェーダでも赤(trace_triangle と同じ画像)。
	TEST_F(GoldenRayTracingTest, OpacityOpaqueGeometry)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas(true) };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenOpacity)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 255, 128, 0, 255 }), 1024u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 128, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_opacity_opaque.png"));
	}

	// インスタンスの ForceOpaque はジオメトリの非不透明を上書きする: 候補ループに来ずに確定 → 赤(青ならフラグが効いていない)。
	TEST_F(GoldenRayTracingTest, OpacityInstanceOverridesGeometry)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas(false) };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		rhi::TlasInstance instance{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		instance.flags = rhi::TlasInstanceFlags::ForceOpaque;
		const rhi::TlasInstance instances[]{ instance };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenOpacity)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 255, 128, 0, 255 }), 1024u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 128, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_opacity_instance_overrides_geometry.png"));
	}

	// インスタンスの ForceNonOpaque は不透明ジオメトリも候補にする: 棄却するシェーダで青(赤ならフラグが効いていない)。
	TEST_F(GoldenRayTracingTest, OpacityTlasNonOpaque)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas(true) };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		rhi::TlasInstance instance{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		instance.flags = rhi::TlasInstanceFlags::ForceNonOpaque;
		const rhi::TlasInstance instances[]{ instance };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenOpacity)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 0, 0, 255, 255 }), 1024u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 0, 0, 255, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_opacity_tlas_non_opaque.png"));
	}

	// インスタンス変換が効く: (-0.3, 0.2, 0.5) へ動かす → t = 1.5 → G = 191。上端・左端で切れて 1034 画素。
	TEST_F(GoldenRayTracingTest, TlasOneInstance)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, -0.3f, 0.2f, 0.5f, 0) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_EQ(CountPixels(image, { 255, 191, 0, 255 }), 1034u);
		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 191, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_tlas_one_instance.png"));
	}

	// インスタンスごとに自分の変換が使われる(z = 0.2 / 0.8 / 1.4 → G = 153 / 229.5 / 飽和 255)。
	// 中央のインスタンスは t * 0.5 = 0.9 = 229.5 で UNORM 変換の丸め境界にちょうど乗り、t の最下位ビットの揺れで
	// 229 / 230 が混ざる(golden 自身も混在)。そのため既定の 1 LSB 許容が必要。
	TEST_F(GoldenRayTracingTest, TlasMultipleInstances)
	{
		const rhi::AccelStructHandle blas{ CreateTriangleBlas() };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{
			MakeInstance(blas, -0.5f, 0.3f, 0.2f, 0),
			MakeInstance(blas, 0.0f, -0.2f, 0.8f, 1),
			MakeInstance(blas, 0.5f, 0.3f, 1.4f, 2) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 153, 0, 255 }, { 255, 230, 0, 255 }, { 255, 255, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_tlas_multiple_instances.png", { .channelTolerance = 1 }));
	}

	// 2 つの BLAS を交互に 2 回ずつインスタンス化する(BLAS の取り違え・重複排除があると形が入れ替わる)。
	// 多三角形の BLAS を z = 0.6 に置くと prim 0 が t * 0.5 = 0.9 の丸め境界に乗るので 1 LSB 許容が必要(上と同じ理由)。
	TEST_F(GoldenRayTracingTest, TlasBlasReuse)
	{
		const rhi::AccelStructHandle triangle{ CreateTriangleBlas() };
		const rhi::AccelStructHandle multi{ CreateMultiTriangleBlas() };
		ASSERT_TRUE(triangle.IsValid());
		ASSERT_TRUE(multi.IsValid());
		const rhi::AccelStructHandle blases[]{ triangle, multi };
		const rhi::TlasInstance instances[]{
			MakeInstance(triangle, -0.45f, 0.35f, 0.2f, 0),
			MakeInstance(multi, 0.45f, 0.35f, 0.6f, 1),
			MakeInstance(triangle, 0.45f, -0.45f, 1.0f, 2),
			MakeInstance(multi, -0.45f, -0.45f, 1.4f, 3) };
		const TestImage image{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(image.width, kSize);

		EXPECT_TRUE(PixelsInPalette(image, { kBlack, { 255, 153, 0, 255 }, { 255, 230, 0, 255 }, { 255, 255, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(image, "rt_tlas_blas_reuse.png", { .channelTolerance = 1 }));
	}

	// 頂点を書き換えて同じ BLAS ハンドルで BuildBlas をもう一度呼ぶ(フルリビルド)と、新しい形で撃てる
	// (refit は UpdateBlasRefitsVertices。こちらは更新を許さない BLAS の作り直し経路)。
	// 移動後は z = 0.8 → t * 0.5 = 0.9 = 229.5 で全画素が丸め境界に乗る(golden も 229 / 230 が混在)ので 1 LSB 許容が必要。
	TEST_F(GoldenRayTracingTest, RebuildBlasAfterVertexUpdate)
	{
		const rhi::BufferHandle vertices{ CreateGeometryBuffer(kTriangleVertices, sizeof(kTriangleVertices), u8"RtGoldenRebuildVb") };
		const rhi::BufferHandle indices{ CreateGeometryBuffer(kTriangleIndices, sizeof(kTriangleIndices), u8"RtGoldenRebuildIb") };
		const rhi::AccelStructHandle blas{ CreateBlas(vertices, 3, indices, 3, true, u8"RtGoldenRebuildBlas") };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };

		// 1 回目のビルド: 元の三角形が見える(書き換え前の形が確かに入っていたことの確認)。
		const TestImage before{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(before.width, kSize);
		EXPECT_EQ(CountPixels(before, { 255, 128, 0, 255 }), 1024u);
		EXPECT_TRUE(MatchesGolden(before, "rt_trace_triangle_one_geometry.png"));

		// GPU は使い終わっている(SubmitAndWait が CPU 待ち)ので Upload の頂点バッファをそのまま上書きして再ビルドする。
		std::memcpy(Device().GetMappedAddress(vertices), kMovedTriangleVertices, sizeof(kMovedTriangleVertices));
		const TestImage after{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(after.width, kSize);

		EXPECT_EQ(CountPixels(after, { 255, 128, 0, 255 }), 0u) << "再ビルド後も元の三角形が残っている";
		EXPECT_EQ(CountPixels(after, { 255, 230, 0, 255 }), 344u);
		EXPECT_TRUE(PixelsInPalette(after, { kBlack, { 255, 230, 0, 255 } }));
		EXPECT_TRUE(MatchesGolden(after, "rt_as_updated_blas.png", { .channelTolerance = 1 }));
	}

	// allowUpdate の BLAS を UpdateBlas で refit すると新しい形で撃てる(元のテストと同じ手順)。
	// 頂点バッファの差し替え(BlasVertexSource)で、別のバッファの頂点へ更新 → 元のバッファへ戻す更新も確かめる
	// (スキン済み頂点の ping-pong と同じ使い方)。移動後は t * 0.5 = 0.9 = 229.5 で丸め境界に乗るので 1 LSB 許容。
	TEST_F(GoldenRayTracingTest, UpdateBlasRefitsVertices)
	{
		const rhi::BufferHandle original{ CreateGeometryBuffer(kTriangleVertices, sizeof(kTriangleVertices), u8"RtGoldenUpdateVbA") };
		const rhi::BufferHandle moved{ CreateGeometryBuffer(kMovedTriangleVertices, sizeof(kMovedTriangleVertices), u8"RtGoldenUpdateVbB") };
		const rhi::BufferHandle indices{ CreateGeometryBuffer(kTriangleIndices, sizeof(kTriangleIndices), u8"RtGoldenUpdateIb") };
		const rhi::AccelStructHandle blas{ CreateBlas(original, 3, indices, 3, true, u8"RtGoldenUpdateBlas", /*allowUpdate=*/true) };
		ASSERT_TRUE(blas.IsValid());
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance instances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };

		const TestImage built{ Trace(blases, instances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(built.width, kSize);
		EXPECT_TRUE(MatchesGolden(built, "rt_trace_triangle_one_geometry.png"));

		// 別バッファ(移動後の頂点)へ refit。
		const rhi::BlasVertexSource toMoved[]{ { .vertexBuffer = moved } };
		const TestImage updated{ Trace({}, instances, AsBytes(shaders::g_CsRayGoldenTrace), blas, toMoved) };
		ASSERT_EQ(updated.width, kSize);
		EXPECT_EQ(CountPixels(updated, { 255, 128, 0, 255 }), 0u) << "更新後も元の三角形が残っている";
		EXPECT_EQ(CountPixels(updated, { 255, 230, 0, 255 }), 344u);
		EXPECT_TRUE(MatchesGolden(updated, "rt_as_updated_blas.png", { .channelTolerance = 1 }));

		// 元のバッファへ戻す refit(差し替えが呼び出しごとで、生成時の指定を壊していない)。
		const rhi::BlasVertexSource toOriginal[]{ { .vertexBuffer = original } };
		const TestImage restored{ Trace({}, instances, AsBytes(shaders::g_CsRayGoldenTrace), blas, toOriginal) };
		ASSERT_EQ(restored.width, kSize);
		EXPECT_TRUE(MatchesGolden(restored, "rt_trace_triangle_one_geometry.png"));
	}

	// コンパクション: allowCompaction の BLAS はビルド後に圧縮後サイズが分かり、詰め直した BLAS で撃っても同じ画になる
	// (元のテストと同じく三角形 1 枚の golden)。圧縮後は元の本体以下の大きさ。
	TEST_F(GoldenRayTracingTest, CompactedBlasTracesSame)
	{
		const rhi::BufferHandle vertices{ CreateGeometryBuffer(kTriangleVertices, sizeof(kTriangleVertices), u8"RtGoldenCompactVb") };
		const rhi::BufferHandle indices{ CreateGeometryBuffer(kTriangleIndices, sizeof(kTriangleIndices), u8"RtGoldenCompactIb") };
		const rhi::AccelStructHandle blas{ CreateBlas(vertices, 3, indices, 3, true, u8"RtGoldenCompactSource",
			/*allowUpdate=*/false, /*allowCompaction=*/true) };
		ASSERT_TRUE(blas.IsValid());
		EXPECT_EQ(Device().GetBlasCompactedSize(blas), 0u) << "ビルド前に圧縮後サイズが分かっている";
		const rhi::AccelStructHandle blases[]{ blas };
		const rhi::TlasInstance sourceInstances[]{ MakeInstance(blas, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage built{ Trace(blases, sourceInstances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(built.width, kSize);
		EXPECT_TRUE(MatchesGolden(built, "rt_trace_triangle_one_geometry.png"));

		// Trace は GPU の完了を待つので、圧縮後サイズは確定している。
		const uint64_t compactedSize{ Device().GetBlasCompactedSize(blas) };
		ASSERT_GT(compactedSize, 0u);
		EXPECT_LE(compactedSize, Device().GetAccelStructSizeBytes(blas));

		const rhi::AccelStructHandle compacted{ Device().CreateCompactedBlas(blas, u8"RtGoldenCompacted") };
		ASSERT_TRUE(compacted.IsValid());
		TrackAccelStruct(compacted);
		EXPECT_EQ(Device().GetAccelStructSizeBytes(compacted), compactedSize);
		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBlasCompacted(compacted, blas);
			});

		const rhi::TlasInstance compactedInstances[]{ MakeInstance(compacted, 0.0f, 0.0f, 0.0f, 0) };
		const TestImage traced{ Trace({}, compactedInstances, AsBytes(shaders::g_CsRayGoldenTrace)) };
		ASSERT_EQ(traced.width, kSize);
		EXPECT_EQ(CountPixels(traced, { 255, 128, 0, 255 }), 1024u);
		EXPECT_TRUE(MatchesGolden(traced, "rt_trace_triangle_one_geometry.png"));
	}
}
// @thirdparty End - agfx
