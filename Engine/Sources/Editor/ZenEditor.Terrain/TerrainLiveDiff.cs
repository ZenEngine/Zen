using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using ZenEditor.Core.Serialization;
using ZenEditor.Terrain;

namespace ZenEditor.Core.Assets
{
    /// <summary>WorldData の u8 層 1 枚の新しい全体場と、変わった矩形 [X0,X1)×[Z0,Z1)(ハロ込み)。</summary>
    public sealed record TerrainLiveFieldUpdate(int Slot, int Width, int Height, byte[] Field, int X0, int Z0, int X1, int Z1)
    {
        /// <summary>矩形に触れるセクタ(sz × sectorsX + sx。境界サンプルを共有する隣も含む)= ノード上書きの対象。</summary>
        public List<int> TouchedSectors(int sectorsX, int sectorsZ)
        {
            var list = new List<int>();
            for (int sz = 0; sz < sectorsZ; sz++)
            {
                int z0 = sz * TerrainPaintBrush.SectorQuads, z1 = z0 + TerrainPaintBrush.SectorQuads; // inclusive
                if (z1 < Z0 || z0 > Z1 - 1)
                {
                    continue;
                }
                for (int sx = 0; sx < sectorsX; sx++)
                {
                    int x0 = sx * TerrainPaintBrush.SectorQuads, x1 = x0 + TerrainPaintBrush.SectorQuads;
                    if (x1 < X0 || x0 > X1 - 1)
                    {
                        continue;
                    }
                    list.Add(sz * sectorsX + sx);
                }
            }
            return list;
        }
    }

    /// <summary>高さが変わったセクタ 1 つ(offsets = 257² float32・m・新 − 旧)。</summary>
    public sealed record TerrainLiveSectorOffsets(int SectorX, int SectorZ, float[] Offsets);

    public sealed class TerrainLiveDiffResult
    {
        public int ExitCode { get; init; }
        public List<TerrainLiveSectorOffsets> Sectors { get; } = new();
        public List<TerrainLiveFieldUpdate> Fields { get; } = new();
        public List<string> Log { get; } = new();
        public bool Success => ExitCode == 0;
        /// <summary>寸法・セクタ数が違う = 差分では出せない(全体 cook が要る)。</summary>
        public bool NeedsFullCook => ExitCode == 6;
    }

    /// <summary>
    /// セクタ差分ライブ反映(Docs/Design/ProceduralLandscape.md §13.10)。生成物レイヤー(スプライン)だけが違う 2 つのソース
    /// (旧 = ランタイムが今表示している生成物 / 新 = 今の中身)を cook と同じ合成コード(Zen-TerrainCookHost.dll)で合成し、
    /// 高さが変わったセクタの差(→ TerrainEditBaseAdjustMsg)と Road/Water 距離場の新しい場(→ TerrainWorldDataUploadMsg)を返す。
    /// 全体 cook(1025² で 1〜3 s・product 差し替え)を、触ったセクタの GPU 再合成(数十 ms)へ置き換える。
    /// 保存 → 再 cook の結果とバイト一致する契約(ランタイムの合成は cook と同じ純関数 = TerrainEditGpuTest)。
    /// </summary>
    public static class TerrainLiveDiff
    {
        public static bool IsAvailable(out string? error) => NativeTerrainCook.IsAvailable(out error);

        /// <summary>
        /// 今の中身をそのまま(<paramref name="splines"/> = null)、または生成物スプラインだけ差し替えて ZNAS にする(旧側の作成用)。
        /// **UI スレッドで**(アセットは UI スレッドで書き換わる。差し替えは書き出しの間だけで元に戻す)。
        /// </summary>
        public static byte[] Snapshot(TerrainAsset terrain, IReadOnlyList<TerrainSpline>? splines, AssetSerializer serializer) =>
            Snapshot(terrain, splines, null, serializer);

        /// <summary>生成物(スプライン / パッチ = 地形ボリューム)を差し替えたスナップショット(null = 今の中身)。</summary>
        public static byte[] Snapshot(TerrainAsset terrain, IReadOnlyList<TerrainSpline>? splines, IReadOnlyList<TerrainPatch>? patches, AssetSerializer serializer)
        {
            if (splines == null && patches == null)
            {
                return TerrainLiveCook.Snapshot(terrain, serializer);
            }
            List<TerrainSpline> currentSplines = terrain.Splines;
            List<TerrainPatch> currentPatches = terrain.Patches;
            if (splines != null)
            {
                terrain.Splines = new List<TerrainSpline>(splines);
            }
            if (patches != null)
            {
                terrain.Patches = new List<TerrainPatch>(patches);
            }
            try
            {
                return TerrainLiveCook.Snapshot(terrain, serializer);
            }
            finally
            {
                terrain.Splines = currentSplines;
                terrain.Patches = currentPatches;
            }
        }

        /// <summary>
        /// ペイントスロット <paramref name="slot"/> の Field の評価結果(成分ごとの面)。stopRow ≥ 0 = FieldRows の添字 stopRow の行の「下」まで /
        /// −1 = 全部(cook と同じ値)。DLL が無い / 失敗は null。
        /// </summary>
        public static byte[]? EvaluateField(string inPath, string fieldsPath, int slot, int stopRow, List<string> log) =>
            NativeTerrainCook.IsAvailable(out _) ? NativeTerrainCook.EvaluateField(inPath, fieldsPath, slot, stopRow, log) : null;

        /// <summary>
        /// 2 つのソース(.znasset のパス)の差を計算する(バックグラウンド可。同期・再入可能)。
        /// <paramref name="fieldsOnly"/> = Field(スロット 10..13)の差だけ(高さのブラシの後に、高さを参照する Field を追従させる用)。
        /// </summary>
        public static TerrainLiveDiffResult Run(string oldPath, string newPath, bool fieldsOnly = false)
        {
            if (!NativeTerrainCook.IsAvailable(out string? error))
            {
                var unavailable = new TerrainLiveDiffResult { ExitCode = -1 };
                unavailable.Log.Add(error ?? "Zen-TerrainCookHost.dll not found");
                return unavailable;
            }
            var sectors = new List<TerrainLiveSectorOffsets>();
            var fields = new List<TerrainLiveFieldUpdate>();
            var log = new List<string>();
            // Field の計画は旧・新それぞれのスナップショットから作る(表は今のプロジェクトの表)。
            TerrainAttributeTable table = TerrainAttributes.Current;
            int code = NativeTerrainCook.LiveDiff(oldPath, TerrainFieldPlan.WriteSideInput(oldPath, table),
                newPath, TerrainFieldPlan.WriteSideInput(newPath, table), fieldsOnly, sectors, fields, log);
            var result = new TerrainLiveDiffResult { ExitCode = code };
            result.Sectors.AddRange(sectors);
            result.Fields.AddRange(fields);
            result.Log.AddRange(log);
            return result;
        }
    }

    /// <summary>Zen-TerrainCookHost.dll の P/Invoke(TextureCooker.cs の NativeTextureCook と同型)。</summary>
    internal static class NativeTerrainCook
    {
        public const string Dll = "Zen-TerrainCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core 等)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void ZenTerrainLogFn(IntPtr user, int level, IntPtr utf8Line);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void ZenTerrainLiveSectorFn(IntPtr user, uint sectorX, uint sectorZ, IntPtr offsets);

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
        private delegate void ZenTerrainLiveFieldFn(IntPtr user, uint slot, uint width, uint height, IntPtr field,
            uint x0, uint z0, uint x1, uint z1);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenCookTerrain(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inPath, [MarshalAs(UnmanagedType.LPUTF8Str)] string? fieldsPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outPath,
            ZenTerrainLogFn? log, IntPtr logUser);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenTerrainLiveDiff(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string oldPath, [MarshalAs(UnmanagedType.LPUTF8Str)] string? oldFieldsPath,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string newPath, [MarshalAs(UnmanagedType.LPUTF8Str)] string? newFieldsPath, uint flags,
            ZenTerrainLiveSectorFn? onSector, ZenTerrainLiveFieldFn? onField, ZenTerrainLogFn? log, IntPtr logUser);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int ZenTerrainEvaluateField(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string inPath, [MarshalAs(UnmanagedType.LPUTF8Str)] string fieldsPath, int slot, int stopRow,
            byte[]? outField, uint outCapacity, out uint outWidth, out uint outHeight, out uint outComponents,
            ZenTerrainLogFn? log, IntPtr logUser);

        /// <summary>
        /// ペイントスロット <paramref name="slot"/> の Field の評価結果(成分ごとの面 = width × height × 成分数)。stopRow ≥ 0 = その行の「下」まで /
        /// −1 = 全部。失敗は null(理由は log)。
        /// </summary>
        public static byte[]? EvaluateField(string inPath, string fieldsPath, int slot, int stopRow, List<string> log)
        {
            ZenTerrainLogFn logFn = (_, level, line) => log.Add(FormatLog(level, line));
            int code = ZenTerrainEvaluateField(inPath, fieldsPath, slot, stopRow, null, 0, out uint width, out uint height, out uint components, logFn, IntPtr.Zero);
            byte[]? result = null;
            if (code == 8)
            {
                var buffer = new byte[checked((int)(width * height * components))];
                code = ZenTerrainEvaluateField(inPath, fieldsPath, slot, stopRow, buffer, (uint)buffer.Length, out _, out _, out _, logFn, IntPtr.Zero);
                result = code == 0 ? buffer : null;
            }
            if (code != 0)
            {
                log.Add($"exit {code}");
            }
            GC.KeepAlive(logFn);
            return result;
        }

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
                // 依存 Zen-*.dll は DLL と同ディレクトリ。OS の DLL 検索パスへ追加する(FreeLibrary はしない)。
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }

        /// <summary>in-proc の cook(exe と同じ関数)。Field の計画は今のプロジェクトの属性表から作る。戻り値 = 終了コード。</summary>
        public static int Cook(string inPath, string outPath, List<string> log) =>
            Cook(inPath, TerrainFieldPlan.WriteSideInput(inPath, TerrainAttributes.Current), outPath, log);

        public static int Cook(string inPath, string? fieldsPath, string outPath, List<string> log)
        {
            ZenTerrainLogFn logFn = (_, level, line) => log.Add(FormatLog(level, line));
            int code = ZenCookTerrain(inPath, fieldsPath, outPath, logFn, IntPtr.Zero);
            GC.KeepAlive(logFn);
            return code;
        }

        public static int LiveDiff(string oldPath, string? oldFieldsPath, string newPath, string? newFieldsPath, bool fieldsOnly, List<TerrainLiveSectorOffsets> sectors,
            List<TerrainLiveFieldUpdate> fields, List<string> log)
        {
            const int samples = TerrainPaintBrush.SectorSamples * TerrainPaintBrush.SectorSamples;
            ZenTerrainLogFn logFn = (_, level, line) => log.Add(FormatLog(level, line));
            ZenTerrainLiveSectorFn sectorFn = (_, sx, sz, offsets) =>
            {
                var copy = new float[samples];
                Marshal.Copy(offsets, copy, 0, samples);
                sectors.Add(new TerrainLiveSectorOffsets((int)sx, (int)sz, copy));
            };
            ZenTerrainLiveFieldFn fieldFn = (_, slot, width, height, field, x0, z0, x1, z1) =>
            {
                var copy = new byte[checked((int)(width * height))];
                Marshal.Copy(field, copy, 0, copy.Length);
                fields.Add(new TerrainLiveFieldUpdate((int)slot, (int)width, (int)height, copy, (int)x0, (int)z0, (int)x1, (int)z1));
            };
            int code = ZenTerrainLiveDiff(oldPath, oldFieldsPath, newPath, newFieldsPath, fieldsOnly ? 1u : 0u, sectorFn, fieldFn, logFn, IntPtr.Zero);
            GC.KeepAlive(logFn);
            GC.KeepAlive(sectorFn);
            GC.KeepAlive(fieldFn);
            return code;
        }

        private static string FormatLog(int level, IntPtr utf8Line)
        {
            string text = Marshal.PtrToStringUTF8(utf8Line) ?? string.Empty;
            return level switch { 2 => "error: " + text, 1 => "warning: " + text, _ => text };
        }
    }
}
