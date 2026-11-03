#include <ZnCore/Console/Console.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <gtest/gtest.h>
#include "TestGiScenes.h"
#include "VisBuffer/MeshletStats.h"

#include <cstdint>
#include <memory>

// マイクロポリゴンの描画量の表(stats.MicroPoly。Docs/Design/MeshletHierarchyCull.md §11)。
// コマンドの引数の解釈と、表が右上の矩形の中だけに描かれる(外の画素はバイト一致 = シーンの描画に影響しない)ことを見る。
namespace zen::test
{
	namespace
	{
		using View = MeshletStats::OverlayView;

		/** テストの終わりに表示を消す(他のテストへ漏らさない)。 */
		struct OverlayOffGuard final
		{
			~OverlayOffGuard() { (void)ConsoleRegistry::Get().Execute(u8"stats.MicroPoly off"); }
		};

		[[nodiscard]] View ExecuteAndRead(const char8_t* line)
		{
			(void)ConsoleRegistry::Get().Execute(StringView{ line });
			return MeshletStats::CurrentOverlayView();
		}
	}

	TEST(MicroPolyStats, CommandSelectsView)
	{
		const OverlayOffGuard guard{};
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly off"), View::Off);
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly"), View::Main);           // 引数なし = 主ビュー(NaniteStats と同じ)
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly shadow"), View::Shadow);  // 影の全カスケード
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly shadow 2"), View::Cascade2);
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly shadow 4"), View::Cascade2); // 範囲外の番号は変えない(警告だけ)
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly list"), View::Cascade2);     // 一覧はログだけ(表示は変えない)
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly nonsense"), View::Cascade2); // 知らない引数は変えない
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly MAIN"), View::Main);         // 大文字小文字は区別しない
		EXPECT_EQ(ExecuteAndRead(u8"stats.MicroPoly off"), View::Off);
	}

	TEST(MicroPolyStats, TableIsDrawnOnlyInsideItsRectangle)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(
			rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		const OverlayOffGuard guard{};
		RenderSystem system{ std::move(device) };
		RenderGraphResourcePool pool{ system.GetDevice() };
		ScopedCVars cvars{};
		SetGiTestCVars(cvars); // AA などを止める(同じ入力なら同じ画像)
		RenderScene scene{ system };
		GiBoxScene boxes{ system, scene };
		AddPartitionRoom(boxes, 0.6f, true);
		const PostProcessSnapshot postProcess{ MakeManualExposure(-2.0f) };

		// 512×256: 表は 1 倍の文字(高さ < 1000)。幅 (12 + 1 + 3 列 × 11 + 1) × 8 = 376、高さ (11 行 + 3) × 8 = 112、
		// 右端から 8 画素・上から 32 画素(MicroPolyStatsPass.cpp)。
		constexpr uint32_t kWidth{ 512 };
		constexpr uint32_t kHeight{ 256 };
		constexpr uint32_t kLeft{ kWidth - 376 - 8 };
		constexpr uint32_t kTop{ 32 };
		constexpr uint32_t kRight{ kLeft + 376 };
		constexpr uint32_t kBottom{ kTop + 112 };
		const auto capture = [&](const uint32_t viewId)
		{
			PipelineCaptureDesc desc{ MakeGiView(Vector3f{ -2.7f, 1.5f, 0.0f }, Quaternion::FromRotationY(-Math::Pi * 0.5f),
				Math::Pi * 70.0f / 180.0f, postProcess, viewId) };
			desc.width = kWidth;
			desc.height = kHeight;
			desc.viewToClip = Matrix44f::PerspectiveInfiniteReverseRh(Math::Pi * 70.0f / 180.0f,
				static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f);
			uint64_t frameCounter{ 0 };
			return CapturePipelineFrames(system, scene, pool, desc, 4, frameCounter);
		};

		(void)ConsoleRegistry::Get().Execute(u8"stats.MicroPoly off");
		const PipelineCapture off{ capture(1) };
		(void)ConsoleRegistry::Get().Execute(u8"stats.MicroPoly");
		const PipelineCapture on{ capture(2) };
		ASSERT_EQ(off.bgra.size(), on.bgra.size());
		ASSERT_EQ(off.width, kWidth);

		uint64_t changedInside{ 0 };
		uint64_t changedOutside{ 0 };
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				const size_t i{ (static_cast<size_t>(y) * kWidth + x) * 4 };
				const bool changed{ off.bgra[i] != on.bgra[i] || off.bgra[i + 1] != on.bgra[i + 1] || off.bgra[i + 2] != on.bgra[i + 2] };
				const bool inside{ x >= kLeft && x < kRight && y >= kTop && y < kBottom };
				(inside ? changedInside : changedOutside) += changed ? 1u : 0u;
			}
		}
		// 表の中は文字の画素が変わる(この部屋は暗く、半透明の黒の背景では値が変わらない画素が多い = 2026-11-03 実測 2,865 画素)。
		// 外は 1 画素も変わらない(計数のパスもシーンの描画に影響しない)。
		EXPECT_GT(changedInside, uint64_t{ 1000 }) << "表が描かれていない";
		EXPECT_EQ(changedOutside, 0u) << "表の外の画素が変わった";
		boxes.Release();
	}
}
