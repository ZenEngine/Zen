using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Terrain;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// WorldData ペイント(ProceduralLandscape.md §13.5 = Decima の Placement_* / Ecotope ペイント)。ランタイムは彫らずに
    /// スタンプを返し(TerrainBrushStampsMsg)、ここが**CPU で** <see cref="TerrainAsset.WorldDataPaint"/>[k] へ塗る(正本 =
    /// エディタの bulk。cook がそのまま product へ積む)。塗った分は触ったノード(LOD0 のセクタ + 祖先)を
    /// TerrainWorldDataUploadMsg で GPU 常駐テクスチャへ写す = 実行時生成(BiomeComponent)の viability や地表合成がすぐ読む。
    /// ストローク終了で bulk を差し替え・dirty・Undo 1 段(前後のセクタ矩形)・ライブ cook(<see cref="TerrainToolState.NotifyTerrainAssetChanged"/>)。
    /// </summary>
    internal sealed class TerrainPaintContribution : IModuleContribution
    {
        private const int SectorQuads = TerrainPaintBrush.SectorQuads;
        private const int SectorSamples = TerrainPaintBrush.SectorSamples;

        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly IAssetManager _assets;
        private readonly IUndoRedo _undo;
        private readonly ILogService _log;
        private readonly TerrainToolState? _toolState;

        internal sealed record StampBatch(AssetId Terrain, uint StrokeId, int Slot, uint Phase, bool Subtract,
            float Radius, float Hardness, float Strength, float TranslationX, float TranslationZ, TerrainPaintStamp[] Stamps);

        /// <summary>Undo 1 段 = 1 ストロークで触ったセクタ矩形の前後。</summary>
        private sealed record SectorEdit(int X0, int Z0, int Cols, int Rows, byte[] Before, byte[] After);

        private sealed class Stroke
        {
            public AssetId Terrain;
            public uint StrokeId;
            public int Slot;
            public TerrainAsset Asset = null!;
            public byte[] Field = Array.Empty<byte>();
            public int Width, Height;
            public readonly Dictionary<int, byte[]> Before = new(); // sector → 前の矩形(cols×rows)
            public readonly HashSet<int> Touched = new();
        }

        private readonly Queue<StampBatch> _queue = new();
        private bool _processing;
        private Stroke? _stroke;

        public TerrainPaintContribution(RuntimeChannel channel, ViewportService viewport, IAssetManager assets, IUndoRedo undo, ILogService log,
            TerrainToolState? toolState = null)
        {
            _channel = channel;
            _viewport = viewport;
            _assets = assets;
            _undo = undo;
            _log = log;
            _toolState = toolState;
        }

        public void Contribute()
        {
            _channel.On<ZenEditor.Generated.Cpp.TerrainBrushStampsMsgReader>(msg =>
            {
                AssetId terrain = msg.TerrainGuid;
                uint strokeId = msg.StrokeId;
                int slot = (int)msg.Target - 1;
                uint phase = msg.Phase;
                bool subtract = msg.Invert != 0;
                float radius = msg.Radius, hardness = msg.Hardness, strength = msg.Strength;
                float tx = msg.TranslationX, tz = msg.TranslationZ;
                byte[] raw = msg.Stamps;
                var stamps = new TerrainPaintStamp[raw.Length / 12];
                for (int i = 0; i < stamps.Length; i++)
                {
                    stamps[i] = new TerrainPaintStamp(
                        BitConverter.ToSingle(raw, i * 12), BitConverter.ToSingle(raw, i * 12 + 4), BitConverter.ToSingle(raw, i * 12 + 8));
                }
                var batch = new StampBatch(terrain, strokeId, slot, phase, subtract, radius, hardness, strength, tx, tz, stamps);
                Dispatcher.UIThread.Post(() => Enqueue(batch));
            });
        }

        /// <summary>UI スレッド。届いた順に処理する(アセットのロード待ちの間に届いたものは並べて待つ)。</summary>
        internal void Enqueue(StampBatch batch)
        {
            _queue.Enqueue(batch);
            if (!_processing)
            {
                _ = ProcessAsync();
            }
        }

        private async Task ProcessAsync()
        {
            _processing = true;
            try
            {
                while (_queue.Count > 0)
                {
                    StampBatch batch = _queue.Dequeue();
                    try
                    {
                        await ApplyAsync(batch);
                    }
                    catch (Exception e)
                    {
                        _log.Log(LogLevel.Warning, $"WorldData ペイントの適用に失敗しました: {e.Message}", "TerrainPaint");
                        _stroke = null;
                    }
                }
            }
            finally
            {
                _processing = false;
            }
        }

        private async Task ApplyAsync(StampBatch batch)
        {
            if (batch.Slot < 0 || batch.Slot >= TerrainAsset.WorldDataPaintCount)
            {
                return;
            }
            if (_stroke == null || _stroke.Terrain != batch.Terrain || _stroke.StrokeId != batch.StrokeId || _stroke.Slot != batch.Slot)
            {
                if (_stroke != null)
                {
                    Finish(_stroke); // 終了通知を取りこぼした前のストロークを確定してから
                }
                _stroke = null;
                if (batch.Phase != 0)
                {
                    return; // 知らないストロークの終了 = 何もない
                }
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(batch.Terrain);
                TerrainAsset asset = _assets.Get(handle);
                int width = asset.SourceWidth, height = asset.SourceHeight;
                if (width <= 0 || height <= 0)
                {
                    _log.Log(LogLevel.Warning, "地形にハイトマップが無いので WorldData ペイントは塗れません", "TerrainPaint");
                    return;
                }
                byte[] existing = asset.EnsureWorldDataPaint(batch.Slot).Load();
                byte[] field = existing.Length == width * height ? (byte[])existing.Clone() : new byte[width * height];
                if (existing.Length != 0 && existing.Length != width * height)
                {
                    _log.Log(LogLevel.Warning, $"ペイント層 {batch.Slot} のサイズ {existing.Length} B がソース {width}x{height} と合わないので 0 から塗ります", "TerrainPaint");
                }
                _stroke = new Stroke { Terrain = batch.Terrain, StrokeId = batch.StrokeId, Slot = batch.Slot, Asset = asset, Field = field, Width = width, Height = height };
            }
            Stroke stroke = _stroke;
            if (batch.Phase != 0)
            {
                Finish(stroke);
                _stroke = null;
                return;
            }
            float originX = batch.TranslationX + stroke.Asset.OriginX;
            float originZ = batch.TranslationZ + stroke.Asset.OriginZ;
            var brush = new TerrainPaintBrushParams(batch.Radius, batch.Hardness, batch.Strength, batch.Subtract);
            // 触る前の矩形を控える(このストロークで初めて触るセクタだけ)。
            int sectorsX = TerrainPaintBrush.SectorsFor(stroke.Width);
            var probe = new byte[stroke.Field.Length];
            Buffer.BlockCopy(stroke.Field, 0, probe, 0, probe.Length);
            HashSet<int> touched = TerrainPaintBrush.Apply(probe, stroke.Width, stroke.Height, originX, originZ, TerrainPaintBrush.SampleSpacing, brush, batch.Stamps);
            foreach (int s in touched)
            {
                if (!stroke.Before.ContainsKey(s))
                {
                    int sx = s % sectorsX, sz = s / sectorsX;
                    stroke.Before[s] = CopyRect(stroke.Field, stroke.Width, stroke.Height, sx, sz);
                }
                stroke.Touched.Add(s);
            }
            stroke.Field = probe;
            UploadNodes(stroke.Terrain, stroke.Slot, stroke.Field, stroke.Width, stroke.Height, touched, sectorsX);
        }

        /// <summary>ストローク終了: bulk を差し替え・dirty・Undo 1 段・ライブ cook。</summary>
        private void Finish(Stroke stroke)
        {
            if (stroke.Touched.Count == 0)
            {
                return;
            }
            TerrainAsset asset = stroke.Asset;
            int width = stroke.Width, height = stroke.Height, slot = stroke.Slot;
            int sectorsX = TerrainPaintBrush.SectorsFor(width);
            var edits = new List<SectorEdit>();
            foreach ((int s, byte[] before) in stroke.Before)
            {
                int sx = s % sectorsX, sz = s / sectorsX;
                byte[] after = CopyRect(stroke.Field, width, height, sx, sz);
                if (!SameBytes(before, after))
                {
                    RectOf(width, height, sx, sz, out int x0, out int z0, out int cols, out int rows);
                    edits.Add(new SectorEdit(x0, z0, cols, rows, before, after));
                }
            }
            if (edits.Count == 0)
            {
                return;
            }
            asset.WorldDataPaint[slot] = new AssetBulkData(stroke.Field);
            _assets.MarkDirty(asset.AssetId);
            _toolState?.NotifyTerrainAssetChanged(asset);
            AssetId terrainId = stroke.Terrain;
            SectorEdit[] group = edits.ToArray();
            _undo.Push("Terrain Paint",
                undo: () => Restore(terrainId, asset, slot, group, useBefore: true),
                redo: () => Restore(terrainId, asset, slot, group, useBefore: false));
            _log.Log(LogLevel.Info, $"WorldData ペイント \"{asset.WorldDataPaintName(slot)}\": {edits.Count} セクタを塗りました(保存で確定)", "TerrainPaint");
        }

        /// <summary>Undo/Redo: 矩形を戻して bulk を差し替え、触ったノードを表示へ写す。履歴の中で呼ばれるので例外を出さない。</summary>
        private void Restore(AssetId terrainId, TerrainAsset asset, int slot, SectorEdit[] group, bool useBefore)
        {
            try
            {
                int width = asset.SourceWidth, height = asset.SourceHeight;
                if (width <= 0 || height <= 0)
                {
                    return;
                }
                byte[] existing = asset.EnsureWorldDataPaint(slot).Load();
                byte[] field = existing.Length == width * height ? (byte[])existing.Clone() : new byte[width * height];
                var touched = new HashSet<int>();
                int sectorsX = TerrainPaintBrush.SectorsFor(width);
                foreach (SectorEdit e in group)
                {
                    WriteRect(field, width, e.X0, e.Z0, e.Cols, e.Rows, useBefore ? e.Before : e.After);
                    touched.Add((e.Z0 / SectorQuads) * sectorsX + e.X0 / SectorQuads);
                }
                asset.WorldDataPaint[slot] = new AssetBulkData(field);
                _assets.MarkDirty(asset.AssetId);
                UploadNodes(terrainId, slot, field, width, height, touched, sectorsX);
                _toolState?.NotifyTerrainAssetChanged(asset);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"WorldData ペイントの Undo/Redo に失敗しました: {e.Message}", "TerrainPaint");
            }
        }

        private void UploadNodes(AssetId terrainId, int slot, byte[] field, int width, int height, IEnumerable<int> touched, int sectorsX)
        {
            foreach ((int lod, int gx, int gz) in TerrainPaintBrush.AffectedNodes(touched, sectorsX, TerrainPaintBrush.LodCount))
            {
                byte[] node = TerrainPaintBrush.BuildNodeTexture(field, width, height, lod, gx, gz);
                _viewport.UploadTerrainWorldData(terrainId, (uint)(10 + slot), (uint)lod, (uint)gx, (uint)gz, node);
            }
        }

        private static void RectOf(int width, int height, int sx, int sz, out int x0, out int z0, out int cols, out int rows)
        {
            x0 = sx * SectorQuads;
            z0 = sz * SectorQuads;
            cols = Math.Min(SectorSamples, width - x0);
            rows = Math.Min(SectorSamples, height - z0);
        }

        private static byte[] CopyRect(byte[] field, int width, int height, int sx, int sz)
        {
            RectOf(width, height, sx, sz, out int x0, out int z0, out int cols, out int rows);
            var rect = new byte[Math.Max(0, cols) * Math.Max(0, rows)];
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(field, (z0 + r) * width + x0, rect, r * cols, cols);
            }
            return rect;
        }

        private static void WriteRect(byte[] field, int width, int x0, int z0, int cols, int rows, byte[] rect)
        {
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(rect, r * cols, field, (z0 + r) * width + x0, cols);
            }
        }

        private static bool SameBytes(byte[] a, byte[] b) => a.AsSpan().SequenceEqual(b);
    }
}
