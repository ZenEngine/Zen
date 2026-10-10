using System.Runtime.InteropServices;
using ZenEditor.Core.Assets;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>Zen-PrefabCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativePrefabCook
    {
        private const string Dll = "Zen-PrefabCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/Engine/…)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.CookToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookPrefab(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inputJsonPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputPayloadPath);

        /// <summary>
        /// cook 済みのレベルのエンティティ列を World Partition のセルへ分ける(Docs/Design/WorldPartition.md §14.2)。
        /// 設定 JSON(格子・静的ジオメトリの有無・メッシュの bounds)→ 常時常駐の列 / 目録('ZNWP')/ レポート JSON。
        /// 戻り値: 0=成功 / 1=引数不正 / 2=入力読込失敗 / 3=設定が不正 / 4=書込失敗 / 5=分割に失敗(理由はレポート)。
        /// </summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenPartitionLevel(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string cookedEntitiesPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string settingsJsonPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outEntitiesPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outPartitionPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outReportPath);

        /// <summary>直前の ZenCookPrefab の失敗理由(UTF-8)。戻り値 = 長さ。buffer が null か小さければ長さだけ返す。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenCookPrefabLastError(byte[]? buffer, int capacity);

        /// <summary>cook ツールがこのコンポーネント型を組めるか(1 = できる)。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookKnowsComponentType([MarshalAs(UnmanagedType.LPUTF8Str)] string typeName);

        /// <summary>直前の ZenCookPrefab が失敗した理由(未知の型名など)。無ければ空文字。</summary>
        public static string LastError()
        {
            int length = ZenCookPrefabLastError(null, 0);
            if (length <= 0)
            {
                return string.Empty;
            }
            var buffer = new byte[length + 1];
            int written = ZenCookPrefabLastError(buffer, buffer.Length);
            return System.Text.Encoding.UTF8.GetString(buffer, 0, System.Math.Min(written, length));
        }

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
                    EngineTools.MissingToolMessage(Dll);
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

    /// <summary>
    /// cook ツール(Zen-PrefabCookHost.dll)がどのコンポーネント型を組めるかの問い合わせ。エディタのスキーマにある型を
    /// cook ツールが知らないと、その型を含むレベル / Prefab の cook が「未知の型」で失敗する(テストと診断用)。
    /// </summary>
    public static class PrefabCookComponentTypes
    {
        /// <summary>cook ツールの DLL が使えるか(無ければ理由)。</summary>
        public static bool IsAvailable(out string? error) => NativePrefabCook.IsAvailable(out error);

        /// <summary>cook ツールがこの型名のコンポーネントを組めるか。</summary>
        public static bool IsKnown(string typeName) => NativePrefabCook.ZenCookKnowsComponentType(typeName) != 0;
    }
}
