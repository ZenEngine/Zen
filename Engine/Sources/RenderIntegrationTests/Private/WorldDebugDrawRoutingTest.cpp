#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Debug/WorldDebugDraw.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <memory>

// デバッグ描画の行き先(Docs/Design/DebugDraw.md): World から積んだ線はその World の描画シーンのキューにだけ載る
// (別 World = 別シーンのビューへ漏れない)。描画の添付が外れた World では捨てる。公開は RenderSystem が全シーンぶん回す。
namespace zen::test
{
	namespace
	{
		std::unique_ptr<rhi::Device> MakeDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}

		/** 1 つの RenderSystem に World 2 つ(ゲームとプレビューの役)を、それぞれ描画の添付付きで載せる。 */
		struct Harness final
		{
			explicit Harness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
			{
				RegisterEngineResourceTypes(resources);
				game = std::make_unique<WorldRenderAttachment>(gameWorld, system, resources);
				preview = std::make_unique<WorldRenderAttachment>(previewWorld, system, resources);
			}

			~Harness()
			{
				DrainUploads();
				preview.reset();
				game.reset();
			}

			/** scene 生成(海洋テクスチャ/アイコンアトラス)が積んだ転送を、scene が生きている間に流す(GpuUploadManager の契約)。 */
			void DrainUploads()
			{
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			World gameWorld{};
			World previewWorld{};
			ResourceManager resources{};
			RenderSystem system;
			std::unique_ptr<WorldRenderAttachment> game;
			std::unique_ptr<WorldRenderAttachment> preview;
		};

		const LinearColor kRed{ 1.0f, 0.0f, 0.0f, 1.0f };
	}

	TEST(WorldDebugDrawRouting, LinesLandOnlyInTheirWorldsSceneAndPublishPerScene)
	{
		std::unique_ptr<rhi::Device> device{ MakeDevice() };
		if (device == nullptr)
		{
			GTEST_SKIP() << "RHI デバイスが作れない環境";
		}
		Harness h{ std::move(device) };
		DebugDrawQueue& gameLines{ h.game->Scene().DebugLines() };
		DebugDrawQueue& previewLines{ h.preview->Scene().DebugLines() };
		ASSERT_EQ(h.gameWorld.DebugDrawSink(), &gameLines);
		ASSERT_EQ(h.previewWorld.DebugDrawSink(), &previewLines);

		DebugDraw::Line(h.gameWorld, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 0.0f, 0.0f }, kRed);
		DebugDraw::Box(h.gameWorld, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, kRed,
			/*duration*/ 1.0f);
		EXPECT_EQ(gameLines.Segments().Num(), 1u + 12u);
		EXPECT_EQ(previewLines.Segments().Num(), 0u); // 別 World のシーンには載らない

		// プレビュー側にも区別できる数(矢印 5 本・one-shot / 球 72 本・2 秒)を積む = 公開が全シーンぶんかを数で見分ける。
		DebugDraw::Arrow(h.previewWorld, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, kRed);
		DebugDraw::Sphere(h.previewWorld, Vector3f{ 0.0f, 0.0f, 0.0f }, 1.0f, kRed, /*duration*/ 2.0f);
		EXPECT_EQ(previewLines.Segments().Num(), 5u + 72u);
		EXPECT_EQ(gameLines.Segments().Num(), 1u + 12u);

		// 公開は全シーンぶん: one-shot は消費され、秒指定は減衰して積みかけ側へ戻る。
		h.system.PublishDebugDraw(0.25f);
		EXPECT_EQ(gameLines.PublishedSegments().Num(), 1u + 12u);
		EXPECT_EQ(gameLines.Segments().Num(), 12u);
		EXPECT_EQ(previewLines.PublishedSegments().Num(), 5u + 72u);
		EXPECT_EQ(previewLines.Segments().Num(), 72u);
		h.system.PublishDebugDraw(1.0f); // ゲームの箱(1 秒)は期限切れ = 今回の公開が最後。プレビューの球(2 秒)は残る
		EXPECT_EQ(gameLines.PublishedSegments().Num(), 12u);
		EXPECT_EQ(gameLines.Segments().Num(), 0u);
		EXPECT_EQ(previewLines.PublishedSegments().Num(), 72u);
		EXPECT_EQ(previewLines.Segments().Num(), 72u);
	}

	TEST(WorldDebugDrawRouting, WorldWithoutRenderAttachmentDropsLines)
	{
		std::unique_ptr<rhi::Device> device{ MakeDevice() };
		if (device == nullptr)
		{
			GTEST_SKIP() << "RHI デバイスが作れない環境";
		}
		Harness h{ std::move(device) };
		h.DrainUploads();
		h.preview.reset(); // 描画の添付が外れた = 受け口も外れる
		EXPECT_EQ(h.previewWorld.DebugDrawSink(), nullptr);
		DebugDraw::Sphere(h.previewWorld, Vector3f{ 0.0f, 0.0f, 0.0f }, 1.0f, kRed); // 何もしない(落ちない)
		EXPECT_EQ(h.game->Scene().DebugLines().Segments().Num(), 0u); // 他の World へ回らない

		World headless{}; // 描画を持たない World(サーバー・描画無しのテスト)
		EXPECT_EQ(headless.DebugDrawSink(), nullptr);
		DebugDraw::Arrow(headless, Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 0.0f, 1.0f, 0.0f }, kRed);
		EXPECT_EQ(h.game->Scene().DebugLines().Segments().Num(), 0u);
	}
}
