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

/// <summary>画面フェードの今の値(<see cref="Screen.GetFade"/>)。</summary>
public readonly record struct ScreenFade(float Alpha, ScreenFadePhase Phase);

/// <summary>
/// 画面フェード(暗転 / 暗転明け。VideoMemoryBudget.md §8.2 段階 5。ビューへの操作なので静的サービス)。ロード画面・暗転は必須ではない
/// (呼ばなければ何もしない)。<see cref="FadeIn"/> の waitForTextures = 暗転明けの見え方のテクスチャが揃う(か失敗・時間切れ)まで黒を保つ。
/// <paramref name="maxWaitSeconds"/> を過ぎたら必ず戻し始める(待ち続けない)。在らないビューへの操作は例外(<see cref="View.Exists"/>)。
/// </summary>
public static class Screen
{
    /// <summary>黒へフェードする(0 秒 = 即座に黒)。</summary>
    public static unsafe void FadeOut(float seconds = 0.5f, View view = default)
    {
        Native.Require(Native.Api.ScreenFadeOut != null, "ScreenFadeOut");
        if (Native.Api.ScreenFadeOut(view.Index, seconds) == 0)
        {
            throw view.Missing(nameof(FadeOut));
        }
    }

    /// <summary>黒から戻す。waitForTextures = 見え方のテクスチャを待つ(上限 maxWaitSeconds)。</summary>
    public static unsafe void FadeIn(float seconds = 0.5f, bool waitForTextures = true, float maxWaitSeconds = 3.0f,
        View view = default)
    {
        Native.Require(Native.Api.ScreenFadeIn != null, "ScreenFadeIn");
        if (Native.Api.ScreenFadeIn(view.Index, seconds, waitForTextures ? 1 : 0, maxWaitSeconds) == 0)
        {
            throw view.Missing(nameof(FadeIn));
        }
    }

    /// <summary>今のフェード量(0 = そのまま / 1 = 黒)と段階。</summary>
    public static unsafe ScreenFade GetFade(View view = default)
    {
        Native.Require(Native.Api.ScreenGetFade != null, "ScreenGetFade");
        float alpha = 0.0f;
        int phase = 0;
        if (Native.Api.ScreenGetFade(view.Index, &alpha, &phase) == 0)
        {
            throw view.Missing(nameof(GetFade));
        }
        return new ScreenFade(alpha, (ScreenFadePhase)phase);
    }
}
