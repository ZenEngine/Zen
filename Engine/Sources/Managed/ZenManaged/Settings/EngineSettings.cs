using System.ComponentModel.DataAnnotations;
using System.Globalization;

namespace ZenManaged;

/// <summary>画面モード。排他フルスクリーンはサポートしない(全画面 = Borderless)。</summary>
public enum WindowMode
{
    /// <summary>枠付きの窓(大きさは Width × Height)。</summary>
    Windowed,
    /// <summary>枠なしで画面いっぱい(モニターの解像度)。</summary>
    Borderless,
}

/// <summary>アンチエイリアシング(r.AA)。</summary>
public enum AntiAliasing
{
    Off,
    Taa,
    Fxaa,
}

/// <summary>画面の空間の遮蔽(r.SSAO.Quality)。</summary>
public enum AmbientOcclusionQuality
{
    Off,
    Low,
    Medium,
    High,
    Ultra,
}

/// <summary>
/// 画面の設定(エンジンが定義する。Docs/Design/UserSettings.md §3.1)。画面モードと窓の大きさは起動時に窓を作る前に読む。
/// </summary>
public sealed record DisplaySettings : UserSettingsSection
{
    /// 画面モード: Windowed(枠付きの窓)/ Borderless(枠なしで画面いっぱい。排他フルスクリーンは無い)
    public WindowMode Mode { get; init; } = WindowMode.Windowed;

    /// 窓の幅(Windowed のとき。Borderless ではモニターの解像度)
    [Range(320, 16384)]
    public int Width { get; init; } = 1280;

    /// 窓の高さ(Windowed のとき)
    [Range(240, 16384)]
    public int Height { get; init; } = 720;

    /// 垂直同期を待つ(false ならティアリングを許し、ペーシングは FrameRateLimit が担う)
    public bool VSync { get; init; }

    /// フレームレートの上限(0 = 無制限)
    [Range(0, 1000)]
    public int FrameRateLimit { get; init; } = 120;
}

/// <summary>画質の設定(エンジンが定義する)。それぞれ CVar へ反映する。</summary>
public sealed record GraphicsSettings : UserSettingsSection
{
    /// 内部解像度の比(1 = 等倍。下げると軽くなる)
    [Range(0.5, 1.0)]
    public float RenderScale { get; init; } = 1.0f;

    /// アンチエイリアシング: Off / Taa / Fxaa
    public AntiAliasing AntiAliasing { get; init; } = AntiAliasing.Taa;

    /// 太陽の影
    public bool Shadows { get; init; } = true;

    /// 画面の空間の遮蔽(Off / Low / Medium / High / Ultra)
    public AmbientOcclusionQuality AmbientOcclusion { get; init; } = AmbientOcclusionQuality.Medium;

    /// 画面の空間の反射
    public bool ScreenSpaceReflections { get; init; } = true;

    /// ブルーム
    public bool Bloom { get; init; } = true;

    /// 被写界深度
    public bool DepthOfField { get; init; } = true;

    /// モーションブラー
    public bool MotionBlur { get; init; } = true;
}

/// <summary>
/// エンジンの設定の反映役(ScriptHost が起動時に登録する)。CVar へは設定元 UserSettings で書くので、コマンドライン・
/// コンソールで固定された CVar は変わらない(Set は Locked を返す)。
/// </summary>
internal static class EngineSettingsAppliers
{
    private static bool _registered;

    /// <summary>エディタに埋め込まれているとき・ヘッドレスでは反映しない(エディタの表示をプレイヤーの設定で変えない)。</summary>
    internal static bool ApplyToEngine { get; set; }

    /// <summary>テスト用: CVar の出口(既定はネイティブ)。</summary>
    internal static Func<string, string, int> SetCVarSink = NativeSetCVar;

    /// <summary>テスト用: CVar の設定元の問い合わせ(既定はネイティブ。-1 = 無い / 0 Constructor / 1 Config / 2 UserSettings / 3 CommandLine / 4 Console)。</summary>
    internal static Func<string, int> GetCVarSetBySink = NativeGetCVarSetBy;

    /// <summary>テスト用: 実行中の窓の変更の出口(既定はネイティブ)。</summary>
    internal static Func<WindowMode, int, int, bool> SetWindowModeSink = NativeSetWindowMode;

    private const int SetByUserSettings = 2;

    /// <summary>メインの窓の大きさの CVar(C++ EngineLoop)。ユーザー設定より強い設定元で立っていれば、窓の大きさ・画面モードはそちらが決める。</summary>
    private const string WindowSizeCVar = "r.SetRes";

    /// <summary>窓の大きさが r.SetRes(コマンドライン / コンソール)で固定されているか。</summary>
    private static bool WindowSizeLocked => GetCVarSetBySink(WindowSizeCVar) > SetByUserSettings;

    internal static void Register()
    {
        if (_registered)
        {
            return;
        }
        _registered = true;
        UserSettings.RegisterApplier<DisplaySettings>(ApplyDisplay);
        UserSettings.RegisterApplier<GraphicsSettings>(ApplyGraphics);
        // 窓の大きさ・画面モードは r.SetRes(コマンドライン / コンソール)で固定できる(自動検証が撮影寸法を固定する口)。
        UserSettings.RegisterLockCheck<DisplaySettings>(static (current, proposed) =>
            (current.VSync != proposed.VSync ? LockedCVar("r.vsync", nameof(DisplaySettings.VSync)) : null)
            ?? (current.FrameRateLimit != proposed.FrameRateLimit ? LockedCVar("r.MaxFPS", nameof(DisplaySettings.FrameRateLimit)) : null)
            ?? (current.Width != proposed.Width ? LockedCVar(WindowSizeCVar, nameof(DisplaySettings.Width)) : null)
            ?? (current.Height != proposed.Height ? LockedCVar(WindowSizeCVar, nameof(DisplaySettings.Height)) : null)
            ?? (current.Mode != proposed.Mode ? LockedCVar(WindowSizeCVar, nameof(DisplaySettings.Mode)) : null));
        UserSettings.RegisterLockCheck<GraphicsSettings>(static (current, proposed) =>
            (current.RenderScale != proposed.RenderScale ? LockedCVar("r.RenderScale", nameof(GraphicsSettings.RenderScale)) : null)
            ?? (current.AntiAliasing != proposed.AntiAliasing ? LockedCVar("r.AA", nameof(GraphicsSettings.AntiAliasing)) : null)
            ?? (current.Shadows != proposed.Shadows ? LockedCVar("r.Shadow", nameof(GraphicsSettings.Shadows)) : null)
            ?? (current.AmbientOcclusion != proposed.AmbientOcclusion ? LockedCVar("r.SSAO.Quality", nameof(GraphicsSettings.AmbientOcclusion)) : null)
            ?? (current.ScreenSpaceReflections != proposed.ScreenSpaceReflections ? LockedCVar("r.SSR", nameof(GraphicsSettings.ScreenSpaceReflections)) : null)
            ?? (current.Bloom != proposed.Bloom ? LockedCVar("r.Bloom", nameof(GraphicsSettings.Bloom)) : null)
            ?? (current.DepthOfField != proposed.DepthOfField ? LockedCVar("r.DOF", nameof(GraphicsSettings.DepthOfField)) : null)
            ?? (current.MotionBlur != proposed.MotionBlur ? LockedCVar("r.MotionBlur", nameof(GraphicsSettings.MotionBlur)) : null));
    }

    /// <summary>その CVar がユーザー設定より強い設定元(コマンドライン・コンソール)で固定されていれば項目名を返す。</summary>
    private static string? LockedCVar(string cvar, string field)
        => ApplyToEngine && GetCVarSetBySink(cvar) > SetByUserSettings ? field : null;

    private static void ApplyDisplay(DisplaySettings s)
    {
        if (!ApplyToEngine)
        {
            return;
        }
        SetCVar("r.vsync", s.VSync ? "1" : "0");
        SetCVar("r.MaxFPS", s.FrameRateLimit.ToString(CultureInfo.InvariantCulture));
        // r.SetRes で固定されているときは窓を動かさない(設定の読み直し settings.reload でも撮影寸法を崩さない)。
        if (_windowCreated && !WindowSizeLocked)
        {
            _ = SetWindowModeSink(s.Mode, s.Width, s.Height);
        }
    }

    private static void ApplyGraphics(GraphicsSettings s)
    {
        if (!ApplyToEngine)
        {
            return;
        }
        SetCVar("r.RenderScale", s.RenderScale.ToString("R", CultureInfo.InvariantCulture));
        SetCVar("r.AA", ((int)s.AntiAliasing).ToString(CultureInfo.InvariantCulture));
        SetCVar("r.Shadow", s.Shadows ? "1" : "0");
        SetCVar("r.SSAO.Quality", ((int)s.AmbientOcclusion).ToString(CultureInfo.InvariantCulture));
        SetCVar("r.SSR", s.ScreenSpaceReflections ? "1" : "0");
        SetCVar("r.Bloom", s.Bloom ? "1" : "0");
        SetCVar("r.DOF", s.DepthOfField ? "1" : "0");
        SetCVar("r.MotionBlur", s.MotionBlur ? "1" : "0");
    }

    private static void SetCVar(string name, string value)
    {
        int result = SetCVarSink(name, value);
        if (result < 0)
        {
            Native.LogWarning($"設定: CVar {name} がありません");
        }
    }

    // 起動時は窓をまだ作っていない(作り方は QueryBootSettings で渡す)。窓ができた後の変更だけ実行中に切り替える。
    private static bool _windowCreated;

    internal static void MarkWindowCreated() => _windowCreated = true;

    internal static void ResetWindowForTests() => _windowCreated = false;

    private static unsafe int NativeSetCVar(string name, string value)
    {
        if (Native.Api.SetCVar == null)
        {
            return -1;
        }
        byte[] nameBytes = Utf8Z(name);
        byte[] valueBytes = Utf8Z(value);
        fixed (byte* n = nameBytes)
        fixed (byte* v = valueBytes)
        {
            return Native.Api.SetCVar(n, v);
        }
    }

    private static unsafe int NativeGetCVarSetBy(string name)
    {
        if (Native.Api.GetCVarSetBy == null)
        {
            return -1;
        }
        byte[] nameBytes = Utf8Z(name);
        fixed (byte* n = nameBytes)
        {
            return Native.Api.GetCVarSetBy(n);
        }
    }

    private static unsafe bool NativeSetWindowMode(WindowMode mode, int width, int height)
        => Native.Api.SetWindowMode != null && Native.Api.SetWindowMode((int)mode, width, height) != 0;

    private static byte[] Utf8Z(string text)
    {
        byte[] bytes = new byte[System.Text.Encoding.UTF8.GetByteCount(text) + 1];
        System.Text.Encoding.UTF8.GetBytes(text, bytes);
        return bytes;
    }
}
