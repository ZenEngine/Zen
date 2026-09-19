using System.Runtime.InteropServices;
using ZenEditor.Core.Assets;

namespace ZenEditor.Placement.Recipe
{
    /// <summary>Zen-PlacementBakeHost.dll(C ABI)への P/Invoke と DLL 解決(Zen-MeshCookHost と同じ作法)。</summary>
    public static class NativePlacementBake
    {
        private const string Dll = "Zen-PlacementBakeHost.dll";

        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        /// <summary>
        /// 焼き。戻り値 0 = 成功 / 1 引数 / 2 レシピ / 3 地形 / 4 台帳 / 5 前回 product / 6 書込。
        /// assetGuid16 = 出力アセットの AssetId(Low u64, High u64 LE)。fullBake != 0 で前回結果を無視。
        /// region*(セクタ、両端含む。max &lt; min = 領域なし)= 領域焼き: 前回 product がある時だけ有効。領域内の dirty
        /// (fullBake != 0 なら領域内全部)+ 依存する相 B 近傍だけを焼き、領域外の dirty は次回へ残す。
        /// rootPatchesPath(null 可)= 根元パッチ raw(u32 count + {f32 x, f32 z, f32 radius, f32 height, u32 layerIndex}×count。
        /// <see cref="PlacementBakeSideEffects.ParseRootPatches"/>)。
        /// </summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenBakePlacement(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string recipePath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string terrainCookedPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string? ledgerPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string? previousProductPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string? occupancyPath,
            byte[] assetGuid16,
            uint seed,
            int fullBake,
            out uint outBakedSectors,
            out uint outInstanceCount,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string? rootPatchesPath,
            int regionMinX,
            int regionMinZ,
            int regionMaxX,
            int regionMaxZ);

        /// <summary>
        /// 焼き product のセクタ統計 raw(<see cref="Heatmap.PlacementSectorStats"/> が読む。個体数・固定数・essential 数・型別数)。
        /// 戻り値 0 = 成功 / 1 引数 / 5 product 読込失敗 / 6 書込。
        /// </summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenWritePlacementSectorStats(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string productPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputRawPath);

        /// <summary>
        /// viability ヒートマップ(u32 w, u32 h, u16[w×h] raw)。texelsPerSector = 1 セクタ(128 m)あたりのテクセル数(32 = 4 m)。
        /// outOrigin3 = 地形原点(float×3)。戻り値 0 = 成功 / 1 引数 / 2 レシピ(index 範囲外含む)/ 3 地形 / 6 書込。
        /// </summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenPlacementHeatmap(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string recipePath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string terrainCookedPath,
            uint layerIndex,
            uint texelsPerSector,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputRawPath,
            float[] outOrigin3,
            out uint outSectorsX,
            out uint outSectorsZ);

        /// <summary>
        /// 焼き product('PLCD')のセクタごとの個体数。counts の容量が足りなければ寸法だけ返す(2 回呼ぶ)。
        /// 戻り値 0 = 成功 / 1 引数 / 5 product 読込失敗。
        /// </summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenReadPlacementSectorCounts(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string productPath,
            out uint outSectorsX,
            out uint outSectorsZ,
            uint[]? counts,
            uint capacity,
            float[]? outOrigin3);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
            {
                error = $"{Dll} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, or place it under <engine>/binaries/tools.";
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

        public static string DescribeCode(int code) => code switch
        {
            0 => "ok",
            1 => "code 1: 引数不正",
            2 => "code 2: レシピ('PLRC')の読込失敗",
            3 => "code 3: cooked 地形の読込失敗(WorldData ノード)",
            4 => "code 4: 台帳('PLOV')の読込失敗",
            5 => "code 5: 前回 product の読込失敗(--full で全体再焼き)",
            6 => "code 6: 出力の書込失敗",
            _ => $"code {code}",
        };

        /// <summary>AssetId → 16B(Low u64, High u64 LE)。native の Guid と同じバイト順。</summary>
        public static byte[] GuidBytes(ZenEditor.Primitives.AssetId id)
        {
            var bytes = new byte[16];
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes.AsSpan(0, 8), id.Low);
            System.Buffers.Binary.BinaryPrimitives.WriteUInt64LittleEndian(bytes.AsSpan(8, 8), id.High);
            return bytes;
        }
    }
}
