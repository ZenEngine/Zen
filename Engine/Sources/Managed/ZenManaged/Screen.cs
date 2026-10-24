namespace ZenManaged;

/// <summary>画面フェードの段階(C++ zen::ScreenFade::Phase と値一致)。</summary>
public enum ScreenFadePhase
{
    Clear = 0,
    FadingOut,
    Black,
    WaitingForTextures,
    FadingIn,
}

/// <summary>
/// 画面フェード(暗転 / 暗転明け。VideoMemoryBudget.md §8.2 段階 5)。ロード画面・暗転は必須ではない(呼ばなければ何もしない)。
/// <see cref="FadeIn"/> の waitForTextures = 暗転明けの見え方のテクスチャが揃う(か失敗・時間切れ)まで黒を保つ。
/// <paramref name="maxWaitSeconds"/> を過ぎたら必ず戻し始める(待ち続けない)。
/// </summary>
public static class Screen
{
    /// <summary>黒へフェードする(0 秒 = 即座に黒)。未結線は false。</summary>
    public static unsafe bool FadeOut(float seconds = 0.5f, int view = Camera.MainView)
        => Native.Api.ScreenFadeOut != null && Native.Api.ScreenFadeOut(view, seconds) != 0;

    /// <summary>黒から戻す。waitForTextures = 見え方のテクスチャを待つ(上限 maxWaitSeconds)。</summary>
    public static unsafe bool FadeIn(float seconds = 0.5f, bool waitForTextures = true, float maxWaitSeconds = 3.0f,
        int view = Camera.MainView)
        => Native.Api.ScreenFadeIn != null && Native.Api.ScreenFadeIn(view, seconds, waitForTextures ? 1 : 0, maxWaitSeconds) != 0;

    /// <summary>今のフェード量(0 = そのまま / 1 = 黒)と段階。未結線は false。</summary>
    public static unsafe bool TryGetFade(out float alpha, out ScreenFadePhase phase, int view = Camera.MainView)
    {
        alpha = 0.0f;
        phase = ScreenFadePhase.Clear;
        if (Native.Api.ScreenGetFade == null)
        {
            return false;
        }
        float a = 0.0f;
        int p = 0;
        if (Native.Api.ScreenGetFade(view, &a, &p) == 0)
        {
            return false;
        }
        alpha = a;
        phase = (ScreenFadePhase)p;
        return true;
    }
}
