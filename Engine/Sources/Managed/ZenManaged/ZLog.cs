namespace ZenManaged;

/// <summary>エンジンのログへ出す(Component 以外のコード・エンジンの管理モジュール用。Component の中では Log / LogWarning / LogError)。</summary>
public static class ZLog
{
    public static void Info(string message) => Native.LogInfo(message);

    public static void Warning(string message) => Native.LogWarning(message);

    public static void Error(string message) => Native.LogError(message);
}
