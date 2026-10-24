// 画面フェード(暗転 / 暗転明け。Docs/Design/VideoMemoryBudget.md §8.2 段階 5): 暗転明けはテクスチャの先読みのゲートを
// 待てるが、**待ち続けない**(ゲートの終端 = 揃った / 失敗 / 時間切れ / 打ち切り、または上限の秒数で必ず戻し始める)。
#include <gtest/gtest.h>

#include <ZnEngine/ViewPresentation.h>

#include <cstdint>

using namespace zen;

namespace
{
	/** texturesSettled を固定して frames 回進める。 */
	void Step(ScreenFade& fade, const int32_t frames, const bool settled, const float dt = 1.0f / 60.0f)
	{
		for (int32_t i{ 0 }; i < frames; ++i)
		{
			fade.Advance(dt, settled);
		}
	}
}

TEST(ScreenFade, FadeOutThenInWithoutWaiting)
{
	ScreenFade fade{};
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Clear);
	fade.FadeOut(0.5f);
	Step(fade, 40, false);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Black);
	EXPECT_FLOAT_EQ(fade.Alpha(), 1.0f);
	fade.FadeIn(0.5f, /*waitForTextures*/ false, 0.0f);
	EXPECT_FALSE(fade.TakeTextureWaitRequest());
	Step(fade, 40, false);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Clear);
	EXPECT_FLOAT_EQ(fade.Alpha(), 0.0f);
}

TEST(ScreenFade, WaitsForTexturesUntilGateSettles)
{
	ScreenFade fade{};
	fade.FadeOut(0.0f);
	fade.FadeIn(0.25f, /*waitForTextures*/ true, 10.0f);
	EXPECT_TRUE(fade.TakeTextureWaitRequest()) << "先読みを出す合図が無い";
	EXPECT_FALSE(fade.TakeTextureWaitRequest()) << "合図は 1 回だけ";
	Step(fade, 30, /*settled*/ false);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::WaitingForTextures);
	EXPECT_FLOAT_EQ(fade.Alpha(), 1.0f) << "待っている間に明るくなった";
	fade.Advance(1.0f / 60.0f, /*settled*/ true); // 揃った(または失敗・時間切れ・打ち切り = どれも終端)
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::FadingIn);
	Step(fade, 30, true);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Clear);
}

// ゲートが終端にならない(先読みが出せなかった・永遠に揃わない)場合も、上限の秒数で必ず戻し始める。
TEST(ScreenFade, NeverWaitsForeverWhenGateNeverSettles)
{
	ScreenFade fade{};
	fade.FadeOut(0.0f);
	fade.FadeIn(0.1f, /*waitForTextures*/ true, /*maxWaitSeconds*/ 0.5f);
	(void)fade.TakeTextureWaitRequest();
	Step(fade, 20, /*settled*/ false); // 0.33 秒
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::WaitingForTextures);
	Step(fade, 20, /*settled*/ false); // 0.66 秒 > 上限
	EXPECT_NE(fade.GetPhase(), ScreenFade::Phase::WaitingForTextures) << "上限を過ぎても待ち続けた";
	Step(fade, 20, false);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Clear);
}

// 打ち切り: 待ちをやめて戻し始める。待ちの途中で暗転し直したら待ちは捨てる。
TEST(ScreenFade, CancelAndRefadeDropTheWait)
{
	ScreenFade fade{};
	fade.FadeOut(0.0f);
	fade.FadeIn(0.1f, true, 10.0f);
	fade.CancelTextureWait();
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::FadingIn);
	EXPECT_FALSE(fade.TakeTextureWaitRequest()) << "打ち切った待ちの先読みを出させた";

	fade.FadeIn(0.1f, true, 10.0f);
	fade.FadeOut(0.0f);
	EXPECT_EQ(fade.GetPhase(), ScreenFade::Phase::Black);
	EXPECT_FALSE(fade.TakeTextureWaitRequest());
}
