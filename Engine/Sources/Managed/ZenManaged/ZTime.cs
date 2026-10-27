namespace ZenManaged;

/// <summary>
/// フレーム時間(native が Update ごとに一括で渡す FrameContext のコピー読み=境界横断ゼロ)。
/// </summary>
public static class ZTime
{
    public static float DeltaSeconds { get; internal set; }
    public static float TotalSeconds { get; internal set; }
    public static ulong FrameNumber { get; internal set; }
    /// <summary>
    /// 完了した simulation tick 数(Docs/Design/GameVerificationLoop.md §3)。準備完了(門が開いた瞬間)が 0。
    /// 進めるフレームの Update 中は「いま Tick+1 番目を進めている」= 見えている状態は tick <see cref="Tick"/> の終わり。
    /// 止まったフレームでは更新しない。時計の無い World(編集中)は 0。
    /// </summary>
    public static ulong Tick { get; internal set; }
}
