namespace ZenManaged.Testing;

/// <summary>
/// ホスト無しでユーザー設定を動かすテスト専用の口(Docs/Design/UserSettings.md)。保存先はメモリ、CVar・窓はここに記録する。
/// ゲームコードからは使わない。
/// </summary>
public static class UserSettingsTestHost
{
    private static InMemorySettingsStorage _storage = new(null);

    public static List<string> Warnings { get; } = new();

    public static List<string> Errors { get; } = new();

    /// <summary>反映役が書いた CVar(名前 → 値)。</summary>
    public static Dictionary<string, string> CVars { get; } = new(StringComparer.Ordinal);

    /// <summary>コマンドラインで固定されたことにする CVar。</summary>
    public static HashSet<string> LockedCVars { get; } = new(StringComparer.Ordinal);

    /// <summary>実行中の窓の変更の記録。</summary>
    public static List<(WindowMode Mode, int Width, int Height)> WindowChanges { get; } = new();

    /// <summary>設定を空にして、<paramref name="toml"/> を保存済みのファイルとして読み込む。</summary>
    public static void Reset(string? toml = null, bool applyToEngine = false)
    {
        ZnTaskTestHost.Reset();
        Warnings.Clear();
        Errors.Clear();
        CVars.Clear();
        LockedCVars.Clear();
        WindowChanges.Clear();
        UserSettings.WarningSink = static message => Warnings.Add(message);
        UserSettings.ErrorSink = static message => Errors.Add(message);
        EngineSettingsAppliers.SetCVarSink = static (name, value) =>
        {
            if (LockedCVars.Contains(name))
            {
                return 0;
            }
            CVars[name] = value;
            return 1;
        };
        EngineSettingsAppliers.GetCVarSetBySink = static name => LockedCVars.Contains(name) ? 3 : 2;
        EngineSettingsAppliers.SetWindowModeSink = static (mode, width, height) =>
        {
            WindowChanges.Add((mode, width, height));
            return true;
        };
        EngineSettingsAppliers.ApplyToEngine = applyToEngine;
        EngineSettingsAppliers.Register();
        EngineSettingsAppliers.ResetWindowForTests();
        UserSettings.ResetForTests();
        _storage = new InMemorySettingsStorage(toml);
        UserSettings.Initialize(_storage);
        UserSettings.ApplyEngineSettings();
    }

    /// <summary>フレームの頭(変更の通知と、遅らせた保存の開始)。</summary>
    public static void Frame() => UserSettings.PumpFrame();

    /// <summary>保留中の保存を同期で書き切る(終了時と同じ)。</summary>
    public static void Flush() => UserSettings.FlushNow();

    /// <summary>保存されたファイルの中身。</summary>
    public static string? StoredText => _storage.Text;

    /// <summary>退避された壊れたファイルの中身。</summary>
    public static string? BackupText => _storage.BackupText;

    public static int WriteCount => _storage.WriteCount;

    public static bool FailWrites
    {
        get => _storage.FailWrites;
        set => _storage.FailWrites = value;
    }

    public static bool IsDirty => UserSettings.IsDirty;

    /// <summary>窓ができたことにする(以後の画面の設定の変更は実行中の窓へ反映される)。</summary>
    public static void MarkWindowCreated() => EngineSettingsAppliers.MarkWindowCreated();
}
