#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <memory>

// RenderPipeline の構造(GPU 実行なし。デバイスはパスの PSO 生成に要る):
//  - ゲーム view(editorOverlays = false)のパイプラインはピック要求を受け付けない。
//  - 分岐は view の表示モードから決まる。
//  - 外部のテンポラルアップスケーラ(唯一の差し込み口)の登録 / 解除 / 作り直し。
//  - 共通の値の置き場(RenderBlackboard): 作る前は無い・作った値は同じ実体を返す・型ごとに独立。
// GPU 実行(全パスの同居・Wireframe/DebugView 分岐・複数 viewport)は FullPipelineStabilityTest / RenderPipelineBranchTest が担う。
namespace zen::test
{
	namespace
	{
		std::unique_ptr<rhi::Device> MakeDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}

		/** ジッタと内部解像度比を固定値で返すだけの外部アップスケーラ(パスは積まない)。 */
		class FakeUpscaler final : public ITemporalUpscaler
		{
		public:
			static constexpr const char8_t* kName{ u8"Test.FakeUpscaler" };
			[[nodiscard]] const char8_t* Name() const noexcept override { return kName; }
			[[nodiscard]] TemporalViewSetup ResolveTemporalSetup(const TemporalViewSetupRequest&) const noexcept override
			{
				TemporalViewSetup setup{};
				setup.active = true;
				setup.renderScale = 0.5f;
				setup.pixelX = 0.25f;
				setup.pixelY = -0.25f;
				return setup;
			}
			[[nodiscard]] RGTextureHandle AddPasses(RenderFrame&) override { return {}; }
		};

		std::unique_ptr<ITemporalUpscaler> MakeFakeUpscaler(const RenderPipelineBuildContext&)
		{
			return std::make_unique<FakeUpscaler>();
		}

		std::unique_ptr<ITemporalUpscaler> MakeOtherUpscaler(const RenderPipelineBuildContext&)
		{
			return nullptr;
		}

		struct ScopedUpscalerRegistration final
		{
			bool registered{ RegisterTemporalUpscaler(&MakeFakeUpscaler) };
			~ScopedUpscalerRegistration() { UnregisterTemporalUpscaler(&MakeFakeUpscaler); }
		};
	}

	TEST(RenderPipelineStructure, GameViewPipelineIgnoresPickRequests)
	{
		std::unique_ptr<rhi::Device> device{ MakeDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		// ゲーム view(editorOverlays = false)はピッキングを持たない。
		// SSR / ローカル露出を持たない構成でも生成できること(null の持ち物を踏まない)もここで通す。
		RenderPipeline pipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(),
			RenderPipelineDesc{ .editorOverlays = false, .showGizmo = false, .enableSsr = false, .enableLocalExposure = false } };
		EXPECT_FALSE(pipeline.Settings().editorOverlays);
		EXPECT_EQ(pipeline.TemporalUpscaler(), nullptr) << "登録が無ければ標準 TAA";
		EXPECT_FALSE(pipeline.SupportsPicking());

		// エディタ view はピッキングを持つ。
		RenderPipeline editorPipeline{ system.GetDevice(), system.GetShaderLibrary(), system.GetPsoCache(),
			RenderPipelineDesc{ .editorOverlays = true, .showGizmo = false, .enableSsr = false, .enableLocalExposure = false } };
		EXPECT_TRUE(editorPipeline.SupportsPicking());

		// ピックの要求は RenderSystem が預かり、フレームパケットの組み立てが viewport ごとに 1 回だけ取り出す(後勝ち)。
		// view の状態へ置くのは RenderViewport(ピッキングを持たないパイプラインへの要求はそこで捨てる = FramePacketTest)。
		const uint64_t viewportId{ 7 };
		uint32_t x{ 0 };
		uint32_t y{ 0 };
		EXPECT_FALSE(system.TakePickRequest(viewportId, x, y)) << "要求していない";
		system.RequestPick(viewportId, 3, 5);
		system.RequestPick(viewportId, 4, 6); // 後勝ち
		system.RequestPick(viewportId + 1, 9, 9); // 別の viewport 宛て
		ASSERT_TRUE(system.TakePickRequest(viewportId, x, y));
		EXPECT_EQ(x, 4u);
		EXPECT_EQ(y, 6u);
		EXPECT_FALSE(system.TakePickRequest(viewportId, x, y)) << "取り出した要求は残らない";
		ASSERT_TRUE(system.TakePickRequest(viewportId + 1, x, y));
		EXPECT_EQ(x, 9u);
		uint32_t pickingId{ 0 };
		EXPECT_FALSE(system.TryTakePickResult(viewportId, pickingId)) << "描いていないので結果はまだ無い";
	}

	TEST(RenderPipelineStructure, BranchFollowsViewMode)
	{
		EXPECT_EQ(RenderPipeline::SelectBranch(ViewMode::Lit), RenderBranch::Main);
		EXPECT_EQ(RenderPipeline::SelectBranch(ViewMode::Wireframe), RenderBranch::Wireframe);
		EXPECT_EQ(RenderPipeline::SelectBranch(ViewMode::BaseColor), RenderBranch::DebugView);
	}

	TEST(RenderPipelineStructure, TemporalUpscalerRegistrationIsSingleAndPipelinesFollowTheGeneration)
	{
		std::unique_ptr<rhi::Device> device{ MakeDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		constexpr uint64_t kViewportId{ 11 };
		RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(kViewportId) };
		ASSERT_EQ(pipeline.TemporalUpscaler(), nullptr);

		TemporalViewSetupRequest request{};
		request.outputWidth = 256;
		request.outputHeight = 144;
		request.requestedRenderScale = 1.0f;
		const RenderViewSettings settings{};
		{
			const uint64_t before{ TemporalUpscalerGeneration() };
			ScopedUpscalerRegistration registration{};
			ASSERT_TRUE(registration.registered);
			EXPECT_NE(TemporalUpscalerGeneration(), before) << "登録で世代が進む";
			EXPECT_FALSE(RegisterTemporalUpscaler(&MakeOtherUpscaler)) << "同時に登録できる外部アップスケーラは 1 つ";
			EXPECT_TRUE(RegisterTemporalUpscaler(&MakeFakeUpscaler)) << "同じ生成関数の再登録は冪等";

			// 既存パイプラインは次の取得で実体を作り直す(同じ RenderPipeline 実体のまま)。
			RenderPipeline& refreshed{ system.GetOrCreateViewportPipeline(kViewportId) };
			EXPECT_EQ(&refreshed, &pipeline);
			ASSERT_NE(refreshed.TemporalUpscaler(), nullptr);
			EXPECT_EQ(refreshed.TemporalUpscaler()->Name(), FakeUpscaler::kName);
			EXPECT_EQ(refreshed.TemporalUpscalerGenerationAtCreate(), TemporalUpscalerGeneration());

			// ジッタと内部解像度比は外部アップスケーラが決める(標準 TAA の答えではない)。
			const TemporalViewSetup setup{ refreshed.ResolveTemporalViewSetup(settings, request) };
			EXPECT_TRUE(setup.active);
			EXPECT_FLOAT_EQ(setup.renderScale, 0.5f);
			EXPECT_FLOAT_EQ(setup.pixelX, 0.25f);

			// 置き換え表示の分岐は等倍・ジッタ無し(アップスケーラへ聞かない)。
			RenderViewSettings wireframe{};
			wireframe.viewMode = ViewMode::Wireframe;
			const TemporalViewSetup replaced{ refreshed.ResolveTemporalViewSetup(wireframe, request) };
			EXPECT_FALSE(replaced.active);
			EXPECT_FLOAT_EQ(replaced.renderScale, 1.0f);
		}
		// 解除 → 明示の作り直し(プラグイン unload 前の手順)で実体が外れる。
		EXPECT_EQ(system.RefreshTemporalUpscalers(), 1u);
		EXPECT_EQ(pipeline.TemporalUpscaler(), nullptr);
		EXPECT_EQ(system.RefreshTemporalUpscalers(), 0u) << "世代が同じなら何もしない";
	}

	TEST(RenderPipelineStructure, BlackboardHoldsOneValuePerType)
	{
		std::unique_ptr<rhi::Device> device{ MakeDevice() };
		ASSERT_NE(device, nullptr);
		RenderGraphResourcePool pool{ *device };
		RenderGraph graph{ *device, pool };
		RenderBlackboard blackboard{ graph };

		// 作る前は無い(別の分岐で作る段が走らなかった、を TryGet で見分けられる)。
		EXPECT_EQ(blackboard.TryGet<FrameSceneColor>(), nullptr);
		EXPECT_EQ(blackboard.TryGet<FrameVelocity>(), nullptr);

		// 引数なしの Create は既定値(「まだ無い / Off」)。返る参照と Get / TryGet は同じ実体。
		FrameSceneColor& sceneColor{ blackboard.Create<FrameSceneColor>() };
		EXPECT_FALSE(sceneColor.color.IsValid());
		EXPECT_FALSE(sceneColor.pathTraced);
		sceneColor.pathTraced = true;
		EXPECT_EQ(&blackboard.Get<FrameSceneColor>(), &sceneColor);
		EXPECT_EQ(blackboard.TryGet<FrameSceneColor>(), &sceneColor);
		EXPECT_TRUE(blackboard.Get<FrameSceneColor>().pathTraced);

		// 値を渡して作れる。型ごとに独立(他の型は無いまま)。
		FrameSunTransmittance initial{};
		initial.camera = Vector3f{ 0.5f, 0.25f, 0.125f };
		const FrameSunTransmittance& sun{ blackboard.Create<FrameSunTransmittance>(initial) };
		EXPECT_EQ(sun.camera.GetX(), 0.5f);
		EXPECT_EQ(sun.camera.GetZ(), 0.125f);
		EXPECT_EQ(blackboard.TryGet<FrameVelocity>(), nullptr);
		EXPECT_EQ(&blackboard.Get<FrameSceneColor>(), &sceneColor);

		// キーは型の名前から決まり、型ごとに違う。
		EXPECT_NE(RenderBlackboard::Key<FrameSceneColor>(), RenderBlackboard::Key<FrameFinalOutput>());
		EXPECT_NE(RenderBlackboard::Key<FrameGBuffer>(), RenderBlackboard::Key<FrameVelocity>());
	}
}
