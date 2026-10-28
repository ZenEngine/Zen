namespace ZenManaged;

/// <summary>
/// エンジンのログへ出す唯一の口(GameplayScriptingModel.md §7.7)。部品・普通のクラスのどこからでも同じ形で呼ぶ。
/// 第 2 引数の文脈を渡すと「どの物のログか」が付く(部品なら型名と Entity、Entity ならその Entity)。本文の前に
/// <c>[型名 Entity]</c> が付き、ランタイムのログには Entity が欄として残る(エディタのログ窓から Entity を選ぶ口の土台)。
/// <code>
/// ZLog.Info("開いた", this);              // 部品の中: [Door 4294967297] 開いた
/// ZLog.Warning("鍵が無い", door.Entity);  // Entity を文脈に
/// ZLog.Error("設定が壊れている");          // 文脈なし
/// </code>
/// </summary>
public static class ZLog
{
    public static void Info(string message) => Native.Log(0, message);

    public static void Info(string message, Component context) => Write(0, message, context);

    public static void Info(string message, Entity context) => Native.Log(0, message, context.Id, null);

    public static void Warning(string message) => Native.Log(1, message);

    public static void Warning(string message, Component context) => Write(1, message, context);

    public static void Warning(string message, Entity context) => Native.Log(1, message, context.Id, null);

    public static void Error(string message) => Native.Log(2, message);

    public static void Error(string message, Component context) => Write(2, message, context);

    public static void Error(string message, Entity context) => Native.Log(2, message, context.Id, null);

    private static void Write(int level, string message, Component context)
    {
        ArgumentNullException.ThrowIfNull(context);
        Native.Log(level, message, context.Entity.Id, context.GetType().Name);
    }
}
