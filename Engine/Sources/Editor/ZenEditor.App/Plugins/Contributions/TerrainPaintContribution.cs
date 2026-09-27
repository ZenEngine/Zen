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
    /// 属性の型(§13.11 <see cref="TerrainAttributes.Current"/>)でブラシの意味が変わる: Weight = 足す/引く、Id = 値を置く、
    /// Vector2 = ストロークの向き(スロット 2 つ)。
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

        /// <summary>Undo 1 段 = 1 ストロークで触ったセクタ矩形の前後(Slot = ペイントスロット。Vector2 は 2 スロットぶん)。</summary>
        private sealed record SectorEdit(int Slot, int X0, int Z0, int Cols, int Rows, byte[] Before, byte[] After);

        private sealed class Stroke
        {
            public AssetId Terrain;
            public uint StrokeId;
            /// <summary>先頭のペイントスロット(Vector2 は Slot と Slot + 1)。</summary>
            public int Slot;
            public TerrainAttributeKind Kind = TerrainAttributeKind.Weight;
            public int Value = 255;
            public TerrainAsset Asset = null!;
            /// <summary>Fields[0] = Slot の場、Fields[1] = Slot + 1(Vector2 のときだけ)。</summary>
            public byte[][] Fields = Array.Empty<byte[]>();
            /// <summary>ストローク開始時の場(蓄積上限 §13.13 の基準)。Fields と同じ並び。</summary>
            public byte[][] Start = Array.Empty<byte[]>();
            /// <summary>押した時点のブラシの選択肢(§13.13。ストローク中に変えても使わない)。</summary>
            public TerrainBrushFalloff Falloff = TerrainBrushFalloff.Smooth;
            public TerrainPaintBlend Blend = TerrainPaintBlend.Add;
            public float Buildup;
            public TerrainBrushShape Shape = TerrainBrushShape.Circle;
            public TerrainBrushMaskImage? Mask;
            public float MaskRotation; // ラジアン
            public float PatternScale = 16.0f;
            public int Width, Height;
            /// <summary>[場の番号][sector] → 前の矩形(cols×rows)。</summary>
            public Dictionary<int, byte[]>[] Before = Array.Empty<Dictionary<int, byte[]>>();
            public readonly HashSet<int> Touched = new();
            /// <summary>Vector2: 向きの基準になる直前のスタンプ(バッチをまたぐ)。</summary>
            public TerrainPaintStamp? Previous;
            public int FieldCount => Fields.Length;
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
                // 属性の型(§13.11)。スロットに属性が無ければ Weight として塗る。Vector2 は 2 スロット(範囲外なら Weight に落とす)。
                TerrainAttribute? attribute = TerrainAttributes.Current.AttributeOfSlot(batch.Slot);
                TerrainAttributeKind kind = attribute?.Kind ?? TerrainAttributeKind.Weight;
                int baseSlot = attribute?.Slot ?? batch.Slot;
                int fieldCount = kind == TerrainAttributeKind.Vector2 && baseSlot + 1 < TerrainAsset.WorldDataPaintCount ? 2 : 1;
                if (fieldCount == 1 && kind == TerrainAttributeKind.Vector2)
                {
                    kind = TerrainAttributeKind.Weight;
                }
                var fields = new byte[fieldCount][];
                var before = new Dictionary<int, byte[]>[fieldCount];
                for (int f = 0; f < fieldCount; f++)
                {
                    byte[] existing = asset.EnsureWorldDataPaint(baseSlot + f).Load();
                    fields[f] = existing.Length == width * height ? (byte[])existing.Clone() : new byte[width * height];
                    if (existing.Length != 0 && existing.Length != width * height)
                    {
                        _log.Log(LogLevel.Warning, $"ペイント層 {baseSlot + f} のサイズ {existing.Length} B がソース {width}x{height} と合わないので 0 から塗ります", "TerrainPaint");
                    }
                    if (existing.Length == 0 && attribute != null && attribute.Default != 0)
                    {
                        Array.Fill(fields[f], (byte)Math.Clamp(attribute.Default, 0, 255)); // 未確保の層は属性の既定値から
                    }
                    before[f] = new Dictionary<int, byte[]>();
                }
                var start = new byte[fieldCount][];
                for (int f = 0; f < fieldCount; f++)
                {
                    start[f] = (byte[])fields[f].Clone();
                }
                ViewportService.TerrainBrushState state = _viewport.TerrainBrush;
                _stroke = new Stroke
                {
                    Terrain = batch.Terrain, StrokeId = batch.StrokeId, Slot = batch.Slot, Kind = kind,
                    Value = state.PaintValue, Asset = asset, Fields = fields, Start = start, Before = before, Width = width, Height = height,
                    Falloff = state.Falloff, Blend = state.PaintBlend, Buildup = state.PaintBuildup, Shape = state.Shape,
                    Mask = state.Shape != TerrainBrushShape.Circle ? _viewport.TerrainBrushMask : null,
                    MaskRotation = state.MaskRotation * (MathF.PI / 180.0f), PatternScale = state.PatternScale,
                };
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
            var brush = new TerrainPaintBrushParams(batch.Radius, batch.Hardness, batch.Strength, batch.Subtract, stroke.Kind, stroke.Value,
                stroke.Falloff, stroke.Blend, stroke.Buildup, stroke.Shape, stroke.Mask, stroke.MaskRotation, stroke.PatternScale);
            int sectorsX = TerrainPaintBrush.SectorsFor(stroke.Width);
            // 触る前の矩形を控える(このストロークで初めて触るセクタだけ)= 場の複製に塗ってから差し替える。
            var probes = new byte[stroke.FieldCount][];
            for (int f = 0; f < stroke.FieldCount; f++)
            {
                probes[f] = (byte[])stroke.Fields[f].Clone();
            }
            HashSet<int> touched;
            if (stroke.Kind == TerrainAttributeKind.Vector2)
            {
                TerrainPaintStamp? previous = stroke.Previous;
                touched = TerrainPaintBrush.ApplyVector2(probes[0], probes[1], stroke.Width, stroke.Height, originX, originZ,
                    TerrainPaintBrush.SampleSpacing, brush, batch.Stamps, ref previous);
                stroke.Previous = previous;
            }
            else
            {
                touched = TerrainPaintBrush.Apply(probes[0], stroke.Width, stroke.Height, originX, originZ, TerrainPaintBrush.SampleSpacing, brush, batch.Stamps,
                    stroke.Start.Length > 0 ? stroke.Start[0] : null);
            }
            foreach (int s in touched)
            {
                int sx = s % sectorsX, sz = s / sectorsX;
                for (int f = 0; f < stroke.FieldCount; f++)
                {
                    if (!stroke.Before[f].ContainsKey(s))
                    {
                        stroke.Before[f][s] = CopyRect(stroke.Fields[f], stroke.Width, stroke.Height, sx, sz);
                    }
                }
                stroke.Touched.Add(s);
            }
            for (int f = 0; f < stroke.FieldCount; f++)
            {
                stroke.Fields[f] = probes[f];
                UploadNodes(stroke.Terrain, stroke.Slot + f, stroke.Fields[f], stroke.Width, stroke.Height, touched, sectorsX);
            }
        }

        /// <summary>ストローク終了: bulk を差し替え・dirty・Undo 1 段・ライブ cook。</summary>
        private void Finish(Stroke stroke)
        {
            if (stroke.Touched.Count == 0)
            {
                return;
            }
            TerrainAsset asset = stroke.Asset;
            int width = stroke.Width, height = stroke.Height;
            int sectorsX = TerrainPaintBrush.SectorsFor(width);
            var edits = new List<SectorEdit>();
            for (int f = 0; f < stroke.FieldCount; f++)
            {
                foreach ((int s, byte[] before) in stroke.Before[f])
                {
                    int sx = s % sectorsX, sz = s / sectorsX;
                    byte[] after = CopyRect(stroke.Fields[f], width, height, sx, sz);
                    if (!SameBytes(before, after))
                    {
                        RectOf(width, height, sx, sz, out int x0, out int z0, out int cols, out int rows);
                        edits.Add(new SectorEdit(stroke.Slot + f, x0, z0, cols, rows, before, after));
                    }
                }
            }
            if (edits.Count == 0)
            {
                return;
            }
            for (int f = 0; f < stroke.FieldCount; f++)
            {
                asset.WorldDataPaint[stroke.Slot + f] = new AssetBulkData(stroke.Fields[f]);
            }
            _assets.MarkDirty(asset.AssetId);
            _toolState?.NotifyTerrainAssetChanged(asset);
            AssetId terrainId = stroke.Terrain;
            SectorEdit[] group = edits.ToArray();
            _undo.Push("Terrain Paint",
                undo: () => Restore(terrainId, asset, group, useBefore: true),
                redo: () => Restore(terrainId, asset, group, useBefore: false));
            _log.Log(LogLevel.Info, $"WorldData ペイント \"{TerrainAsset.WorldDataPaintName(stroke.Slot)}\"({stroke.Kind}): {edits.Count} セクタを塗りました(保存で確定)", "TerrainPaint");
        }

        /// <summary>Undo/Redo: 矩形を戻して bulk を差し替え、触ったノードを表示へ写す。履歴の中で呼ばれるので例外を出さない。</summary>
        private void Restore(AssetId terrainId, TerrainAsset asset, SectorEdit[] group, bool useBefore)
        {
            try
            {
                int width = asset.SourceWidth, height = asset.SourceHeight;
                if (width <= 0 || height <= 0)
                {
                    return;
                }
                int sectorsX = TerrainPaintBrush.SectorsFor(width);
                var fields = new Dictionary<int, byte[]>();
                var touched = new Dictionary<int, HashSet<int>>();
                foreach (SectorEdit e in group)
                {
                    if (!fields.TryGetValue(e.Slot, out byte[]? field))
                    {
                        byte[] existing = asset.EnsureWorldDataPaint(e.Slot).Load();
                        field = existing.Length == width * height ? (byte[])existing.Clone() : new byte[width * height];
                        fields[e.Slot] = field;
                        touched[e.Slot] = new HashSet<int>();
                    }
                    WriteRect(field, width, e.X0, e.Z0, e.Cols, e.Rows, useBefore ? e.Before : e.After);
                    touched[e.Slot].Add((e.Z0 / SectorQuads) * sectorsX + e.X0 / SectorQuads);
                }
                foreach ((int slot, byte[] field) in fields)
                {
                    asset.WorldDataPaint[slot] = new AssetBulkData(field);
                    UploadNodes(terrainId, slot, field, width, height, touched[slot], sectorsX);
                }
                _assets.MarkDirty(asset.AssetId);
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
                _viewport.UploadTerrainWorldData(terrainId, (uint)(TerrainAttributeTable.GpuSlotBase + slot), (uint)lod, (uint)gx, (uint)gz, node);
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
