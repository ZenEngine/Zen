using System.Runtime.InteropServices;
using ZenEditor.Core.Assets;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>Zen-PrefabCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativePrefabCook
    {
        private const string Dll = "Zen-PrefabCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/Engine/…)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookPrefab(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inputJsonPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputPayloadPath);

        // kernel32 の DLL 検索パス設定(P/Invoke)。**[DllImport] を外さないこと** — extern 宣言だけ残ると
        // コンパイルは警告(CS0626)で通るが、呼んだ瞬間に実行時例外になり prefab cook が全滅する
        // (cook-on-resolve が失敗 → RegisterAssetPath 未送信 → Prefab エディタのビューポートが空になる)。
        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
            {
                error =
                    $"{Dll} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.";
                return false;
            }
            if (!_searchPathPrepared)
            {
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }
    }
}
