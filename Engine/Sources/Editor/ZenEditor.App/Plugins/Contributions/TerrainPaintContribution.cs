using System;
using System.Collections.Generic;
using System.IO;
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
    /// Field の手描き(Docs/Design/TerrainFields.md §3.3)。ランタイムは彫らずにスタンプを返し(TerrainBrushStampsMsg)、ここが
    /// **CPU で** その Field の書き込み先の手描きの行(一番上。無ければ作る)の 目標 / 強さ へ塗る(正本 = エディタの bulk)。
    /// 表示 = 行の「下」(ストローク開始時に Zen-TerrainCookHost.dll で評価)× (1 − 強さ) + 目標 × 強さ を、触ったノード(LOD0 のセクタ + 祖先)
    /// として TerrainWorldDataUploadMsg で GPU 常駐テクスチャへ写す。書き込み先より上の行はストローク中の表示に入らない(終了後のライブ cook で入る)。
    /// 道具: 塗る(値 v で上書き)/ 消す(値 0 で上書き = 反転)/ 修正を消す(強さを下げて下の結果に戻す = <see cref="ViewportService.TerrainBrushState.PaintRestore"/>)。
    /// ストローク終了で bulk を差し替え・dirty・Undo 1 段(前後のセクタ矩形。行を作ったストロークは行ごと)・ライブ cook。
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
        private readonly AssetSerializer? _serializer;

        /// <summary>ReceivedAt = 受信した時刻(Stopwatch タイムスタンプ。反映までの時間の起点。0 = 不明)。</summary>
        internal sealed record StampBatch(AssetId Terrain, uint StrokeId, int Slot, uint Phase, bool Subtract,
            float Radius, float Hardness, float Strength, float TranslationX, float TranslationZ, TerrainPaintStamp[] Stamps, long ReceivedAt = 0);

        /// <summary>Undo 1 段 = 1 ストロークで触ったセクタ矩形の前後(目標は成分ごとの面を続けたもの・強さ)。</summary>
        private sealed record SectorEdit(int X0, int Z0, int Cols, int Rows, byte[][] TargetBefore, byte[][] TargetAfter, byte[] StrengthBefore, byte[] StrengthAfter);

        private sealed class Stroke
        {
            public AssetId Terrain;
            public uint StrokeId;
            /// <summary>ランタイムとのやり取りの書き込み先(先頭のペイントスロット)。</summary>
            public int Slot;
            public TerrainAttribute Attribute = null!;
            public TerrainAsset Asset = null!;
            public Guid RowId;
            public bool CreatedRow;
            public int CreatedRowIndex;
            public int Components = 1;
            public int Width, Height;
            public byte[] Target = Array.Empty<byte>();     // texels × Components
            public byte[] Strength = Array.Empty<byte>();   // texels
            public byte[] StartStrength = Array.Empty<byte>();
            public byte[] Below = Array.Empty<byte>();      // texels × Components(行の下の評価結果)
            public byte[] Result = Array.Empty<byte>();     // 表示 = 下と行の合成
            public bool Restore;
            public int Value = 255;
            public TerrainBrushFalloff Falloff = TerrainBrushFalloff.Smooth;
            public float Buildup;
            public TerrainBrushShape Shape = TerrainBrushShape.Circle;
            public TerrainBrushMaskImage? Mask;
            public float MaskRotation; // ラジアン
            public float PatternScale = 16.0f;
            /// <summary>sector → 触る前の矩形(目標の成分ごと + 強さ)。</summary>
            public readonly Dictionary<int, (byte[][] Target, byte[] Strength)> Before = new();
            public TerrainPaintStamp? Previous;
            /// <summary>ストロークの間の占有(op の書き込みを拒否する。終了・中断で解放)。</summary>
            public IDisposable? Lock;
            /// <summary>最後にバッチを受けた時刻(Stopwatch タイムスタンプ)。</summary>
            public long LastBatchAt;
            // ---- 計測(TerrainPerf)----
            public int Batches;
            public double CopyMs, ApplyMs, ComposeMs, UploadMs, MaxBatchMs, SumBatchMs;
        }

        private readonly Queue<StampBatch> _queue = new();
        private bool _processing;
        private Stroke? _stroke;

        private readonly ZenEditor.Operations.Headless.AssetEditLocks? _locks;

        public TerrainPaintContribution(RuntimeChannel channel, ViewportService viewport, IAssetManager assets, IUndoRedo undo, ILogService log,
            TerrainToolState? toolState = null, AssetSerializer? serializer = null, ZenEditor.Operations.Headless.AssetEditLocks? locks = null)
        {
            _locks = locks;
            _channel = channel;
            _viewport = viewport;
            _assets = assets;
            _undo = undo;
            _log = log;
            _toolState = toolState;
            _serializer = serializer;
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
                var batch = new StampBatch(terrain, strokeId, slot, phase, subtract, radius, hardness, strength, tx, tz, stamps,
                    System.Diagnostics.Stopwatch.GetTimestamp());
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
                        _log.Log(LogLevel.Warning, $"Field の手描きの適用に失敗しました: {e.Message}", "TerrainPaint");
                        _stroke?.Lock?.Dispose();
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
                    EndStroke(_stroke); // 終了通知を取りこぼした前のストロークを確定してから
                }
                _stroke = null;
                if (batch.Phase != 0)
                {
                    return; // 知らないストロークの終了 = 何もない
                }
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(batch.Terrain);
                _stroke = BeginStroke(batch, _assets.Get(handle));
                if (_stroke == null)
                {
                    return;
                }
                // ストロークは行の bulk を写して塗り、終了で丸ごと差し替える = その間に op(terrain.paint 等)が同じ地形へ書くと消える。
                // 終了まで占有して op を拒否させる(Operations.md §3.1)。写しを取った直後(同じ UI スレッドの区間)に取る。
                Stroke begun = _stroke;
                begun.Lock = _locks?.Acquire(batch.Terrain, "a terrain paint stroke is in progress", () => FinishIfIdle(begun));
            }
            Stroke stroke = _stroke;
            stroke.LastBatchAt = System.Diagnostics.Stopwatch.GetTimestamp();
            if (batch.Phase != 0)
            {
                EndStroke(stroke);
                _stroke = null;
                return;
            }
            float originX = batch.TranslationX + stroke.Asset.OriginX;
            float originZ = batch.TranslationZ + stroke.Asset.OriginZ;
            var brush = new TerrainPaintBrushParams(batch.Radius, batch.Hardness, batch.Strength, batch.Subtract, stroke.Attribute.Kind, stroke.Value,
                stroke.Falloff, stroke.Buildup, stroke.Shape, stroke.Mask, stroke.MaskRotation, stroke.PatternScale);
            int sectorsX = TerrainPaintBrush.SectorsFor(stroke.Width);
            // 触る前の矩形を控える(このストロークで初めて触るセクタだけ)= 複製に塗ってから差し替える。
            long t0 = System.Diagnostics.Stopwatch.GetTimestamp();
            byte[] target = (byte[])stroke.Target.Clone();
            byte[] strength = (byte[])stroke.Strength.Clone();
            long t1 = System.Diagnostics.Stopwatch.GetTimestamp();
            TerrainPaintStamp? previous = stroke.Previous;
            HashSet<int> touched = TerrainPaintBrush.ApplyToPaintRow(target, strength, stroke.Components, stroke.Width, stroke.Height,
                originX, originZ, TerrainPaintBrush.SampleSpacing, brush, stroke.Restore, batch.Stamps, stroke.StartStrength, ref previous);
            stroke.Previous = previous;
            long t2 = System.Diagnostics.Stopwatch.GetTimestamp();
            foreach (int s in touched)
            {
                if (!stroke.Before.ContainsKey(s))
                {
                    int sx = s % sectorsX, sz = s / sectorsX;
                    stroke.Before[s] = (CopyPlanes(stroke.Target, stroke.Components, stroke.Width, stroke.Height, sx, sz),
                        CopyRect(stroke.Strength, stroke.Width, stroke.Height, sx, sz));
                }
            }
            stroke.Target = target;
            stroke.Strength = strength;
            long t3 = System.Diagnostics.Stopwatch.GetTimestamp(), t4 = t3;
            if (touched.Count > 0)
            {
                TerrainPaintBrush.ComposePaintRow(stroke.Below, stroke.Target, stroke.Strength, stroke.Components,
                    stroke.Attribute.Kind == TerrainAttributeKind.Id, stroke.Result);
                t4 = System.Diagnostics.Stopwatch.GetTimestamp();
                UploadResult(stroke, touched, sectorsX);
            }
            long t5 = System.Diagnostics.Stopwatch.GetTimestamp();
            stroke.Batches++;
            stroke.CopyMs += TerrainPerf.Ms(t0, t1) + TerrainPerf.Ms(t2, t3); // 複製 + 触る前の矩形の控え
            stroke.ApplyMs += TerrainPerf.Ms(t1, t2);
            stroke.ComposeMs += TerrainPerf.Ms(t3, t4);
            stroke.UploadMs += TerrainPerf.Ms(t4, t5);
            double batchMs = batch.ReceivedAt != 0 ? TerrainPerf.Ms(batch.ReceivedAt, t5) : TerrainPerf.Ms(t0, t5); // 受信 → 転送の完了
            stroke.SumBatchMs += batchMs;
            stroke.MaxBatchMs = Math.Max(stroke.MaxBatchMs, batchMs);
        }

        /// <summary>
        /// ストロークの開始: 書き込み先の手描きの行(無ければ作る)・その 目標 / 強さ・行の「下」の評価結果を用意する。塗れなければ null。
        /// </summary>
        private Stroke? BeginStroke(StampBatch batch, TerrainAsset asset)
        {
            var perf = new TerrainPerf(batch.ReceivedAt);
            int width = asset.SourceWidth, height = asset.SourceHeight;
            if (width <= 0 || height <= 0)
            {
                _log.Log(LogLevel.Warning, "地形にハイトマップが無いので Field は塗れません", "TerrainPaint");
                return null;
            }
            TerrainAttributeTable table = TerrainAttributes.Current;
            TerrainAttribute? attribute = table.AttributeOfSlot(batch.Slot);
            if (attribute == null)
            {
                _log.Log(LogLevel.Warning, $"ペイントスロット {batch.Slot} を使う Field が属性表にありません", "TerrainPaint");
                return null;
            }
            TerrainBrushBlockReason blocked = TerrainLayerStacks.PaintBlockReason(asset, attribute.Id);
            if (blocked != TerrainBrushBlockReason.None)
            {
                _log.Log(LogLevel.Warning, $"Field \"{attribute.Name}\" の手描きの行が{TerrainLayerStacks.DescribePaintBlock(blocked)}なので塗りません(Terrain パネルの行で切り替え)", "TerrainPaint");
                return null;
            }
            int components = attribute.SlotCount;
            int texels = width * height;
            int index = TerrainLayerStacks.EnsurePaintRow(asset, attribute.Id, out bool created);
            (AssetBulkData? targetBulk, AssetBulkData? strengthBulk) = asset.FieldRowBulks(index);
            byte[] target = targetBulk?.Load() is { } t && t.Length == texels * components ? (byte[])t.Clone() : new byte[texels * components];
            byte[] strength = strengthBulk?.Load() is { } s && s.Length == texels ? (byte[])s.Clone() : new byte[texels];
            perf.Phase("行と bulk の読み込み");
            byte[] below = EvaluateBelow(asset, table, attribute.Slot, index, texels * components, perf) ?? DefaultPlanes(attribute, texels * components);
            ViewportService.TerrainBrushState state = _viewport.TerrainBrush;
            var stroke = new Stroke
            {
                Terrain = batch.Terrain, StrokeId = batch.StrokeId, Slot = attribute.Slot, Attribute = attribute, Asset = asset,
                RowId = asset.FieldRows[index].Id, CreatedRow = created, CreatedRowIndex = index, Components = components,
                Width = width, Height = height, Target = target, Strength = strength, StartStrength = (byte[])strength.Clone(),
                Below = below, Result = new byte[texels * components], Restore = state.PaintRestore, Value = state.PaintValue,
                Falloff = state.Falloff, Buildup = state.PaintBuildup, Shape = state.Shape,
                Mask = state.Shape != TerrainBrushShape.Circle ? _viewport.TerrainBrushMask : null,
                MaskRotation = state.MaskRotation * (MathF.PI / 180.0f), PatternScale = state.PatternScale,
            };
            perf.Log(_log, "塗りの開始", $"{width}x{height}・成分 {components}");
            return stroke;
        }

        private static byte[] DefaultPlanes(TerrainAttribute attribute, int length)
        {
            var planes = new byte[length];
            Array.Fill(planes, (byte)Math.Clamp(attribute.Default, 0, 255));
            return planes;
        }

        /// <summary>
        /// 行 <paramref name="rowIndex"/> の「下」を評価する(今の中身のスナップショット + Field の計画 → Zen-TerrainCookHost.dll)。
        /// DLL / シリアライザが無い・失敗は null(呼び手は既定値の場で代用 = 下に生成物がある場合はストローク中の表示だけずれる)。
        /// </summary>
        private byte[]? EvaluateBelow(TerrainAsset asset, TerrainAttributeTable table, int slot, int rowIndex, int length, TerrainPerf perf)
        {
            if (_serializer == null || !TerrainLiveDiff.IsAvailable(out _))
            {
                return null;
            }
            string path = Path.Combine(Path.GetTempPath(), $"ZenTerrainPaint_{Guid.NewGuid():N}.source.znasset");
            try
            {
                byte[] snapshot = TerrainLiveCook.Snapshot(asset, _serializer);
                perf.Phase("スナップショット(UI)");
                File.WriteAllBytes(path, snapshot);
                perf.Phase("書き出し");
                string? fields = TerrainFieldPlan.WriteSideInput(path, table);
                perf.Phase("計画");
                if (fields == null)
                {
                    return null;
                }
                var log = new List<string>();
                byte[]? below = TerrainLiveDiff.EvaluateField(path, fields, slot, rowIndex, log);
                perf.Phase("下の評価(DLL)");
                if (below == null || below.Length != length)
                {
                    _log.Log(LogLevel.Warning, $"Field の下の評価に失敗しました({string.Join(" / ", log)})", "TerrainPaint");
                    return null;
                }
                return below;
            }
            finally
            {
                try { File.Delete(path); } catch (IOException) { }
            }
        }

        /// <summary>バッチが途絶えてからこれ以上たったストロークは、op が来た時点で確定する。</summary>
        private static readonly TimeSpan IdleStrokeTimeout = TimeSpan.FromSeconds(2);

        /// <summary>
        /// op が同じ地形を書こうとしたとき(<see cref="ZenEditor.Operations.Headless.AssetEditLocks"/> から。UI スレッド)。バッチがしばらく来ていない
        /// ストローク(終了通知の取りこぼし・ランタイムの切断)はここで確定して占有を解く = op を永久に塞がない。
        /// まだ押したままだった場合、続きのバッチは新しいストロークとして始まる(op の変更を含む写しから。Undo は 2 段になる)。
        /// </summary>
        private bool FinishIfIdle(Stroke stroke)
        {
            if (!ReferenceEquals(_stroke, stroke)
                || System.Diagnostics.Stopwatch.GetElapsedTime(stroke.LastBatchAt) < IdleStrokeTimeout)
            {
                return false;
            }
            EndStroke(stroke);
            _stroke = null;
            return true;
        }

        /// <summary>ストロークを確定して占有を解く(確定が例外で抜けても解く)。</summary>
        private void EndStroke(Stroke stroke)
        {
            try
            {
                Finish(stroke);
            }
            finally
            {
                stroke.Lock?.Dispose();
                stroke.Lock = null;
            }
        }

        /// <summary>ストローク終了: bulk を差し替え・dirty・Undo 1 段・ライブ cook。</summary>
        private void Finish(Stroke stroke)
        {
            var perf = new TerrainPerf();
            TerrainAsset asset = stroke.Asset;
            int index = asset.IndexOfFieldRow(stroke.RowId);
            if (index < 0)
            {
                return;
            }
            int width = stroke.Width, height = stroke.Height;
            int sectorsX = TerrainPaintBrush.SectorsFor(width);
            var edits = new List<SectorEdit>();
            foreach ((int s, (byte[][] targetBefore, byte[] strengthBefore)) in stroke.Before)
            {
                int sx = s % sectorsX, sz = s / sectorsX;
                byte[][] targetAfter = CopyPlanes(stroke.Target, stroke.Components, width, height, sx, sz);
                byte[] strengthAfter = CopyRect(stroke.Strength, width, height, sx, sz);
                bool changed = !SameBytes(strengthBefore, strengthAfter);
                for (int c = 0; !changed && c < stroke.Components; c++)
                {
                    changed = !SameBytes(targetBefore[c], targetAfter[c]);
                }
                if (changed)
                {
                    RectOf(width, height, sx, sz, out int x0, out int z0, out int cols, out int rows);
                    edits.Add(new SectorEdit(x0, z0, cols, rows, targetBefore, targetAfter, strengthBefore, strengthAfter));
                }
            }
            if (edits.Count == 0)
            {
                if (stroke.CreatedRow)
                {
                    asset.TakeFieldRow(index); // 何も塗らなかったら作った行も戻す
                }
                return;
            }
            asset.SetFieldRowBulks(index, new AssetBulkData(stroke.Target), new AssetBulkData(stroke.Strength));
            _assets.MarkDirty(asset.AssetId);
            _toolState?.NotifyTerrainAssetChanged(asset);
            SectorEdit[] group = edits.ToArray();
            if (stroke.CreatedRow)
            {
                // 行を作ったストローク = Undo で行ごと消す / Redo で塗った後の行を戻す。
                TerrainFieldRow row = asset.FieldRows[index];
                var after = new TerrainAsset.RemovedFieldRow(index, row, asset.FieldRowTargets[index], asset.FieldRowStrengths[index]);
                _undo.Push("Terrain Field Paint",
                    undo: () => ChangeRows(asset, () => asset.TakeFieldRow(asset.IndexOfFieldRow(row.Id))),
                    redo: () => ChangeRows(asset, () => asset.InsertFieldRow(after.Index, after.Row, after.Target, after.Strength)));
            }
            else
            {
                Guid rowId = stroke.RowId;
                int components = stroke.Components;
                _undo.Push("Terrain Field Paint",
                    undo: () => RestoreRects(asset, rowId, components, group, useBefore: true),
                    redo: () => RestoreRects(asset, rowId, components, group, useBefore: false));
            }
            _log.Log(LogLevel.Info, $"Field \"{stroke.Attribute.Name}\" の手描き: {edits.Count} セクタ(保存で確定)", "TerrainPaint");
            perf.Phase("確定(矩形の比較・bulk・Undo)");
            int n = Math.Max(1, stroke.Batches);
            perf.Log(_log, "ストローク", FormattableString.Invariant(
                $"バッチ {stroke.Batches}: 受信→転送 平均 {stroke.SumBatchMs / n:0.0} / 最大 {stroke.MaxBatchMs:0.0} ms・内訳の合計 コピー {stroke.CopyMs:0.0} / ブラシ {stroke.ApplyMs:0.0} / 合成 {stroke.ComposeMs:0.0} / 転送 {stroke.UploadMs:0.0}"));
        }

        private void ChangeRows(TerrainAsset asset, Action change)
        {
            try
            {
                var perf = new TerrainPerf();
                change();
                perf.Phase("戻す(bulk)");
                _assets.MarkDirty(asset.AssetId);
                _toolState?.NotifyTerrainAssetChanged(asset); // 表示はライブ cook(行の下の評価が要るため直接は写さない)
                perf.Phase("通知");
                perf.Log(_log, "塗りの Undo/Redo(エディタ側)", "表示への反映はライブ cook の計測を見る");
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"Field の手描きの Undo/Redo に失敗しました: {e.Message}", "TerrainPaint");
            }
        }

        /// <summary>Undo/Redo: 矩形を戻して bulk を差し替える(表示はライブ cook)。履歴の中で呼ばれるので例外を出さない。</summary>
        private void RestoreRects(TerrainAsset asset, Guid rowId, int components, SectorEdit[] group, bool useBefore)
        {
            ChangeRows(asset, () =>
            {
                int index = asset.IndexOfFieldRow(rowId);
                int width = asset.SourceWidth, height = asset.SourceHeight, texels = width * height;
                if (index < 0 || texels <= 0)
                {
                    return;
                }
                (AssetBulkData? targetBulk, AssetBulkData? strengthBulk) = asset.FieldRowBulks(index);
                byte[] target = targetBulk?.Load() is { } t && t.Length == texels * components ? (byte[])t.Clone() : new byte[texels * components];
                byte[] strength = strengthBulk?.Load() is { } s && s.Length == texels ? (byte[])s.Clone() : new byte[texels];
                foreach (SectorEdit e in group)
                {
                    for (int c = 0; c < components; c++)
                    {
                        WriteRect(target, c * texels, width, e.X0, e.Z0, e.Cols, e.Rows, useBefore ? e.TargetBefore[c] : e.TargetAfter[c]);
                    }
                    WriteRect(strength, 0, width, e.X0, e.Z0, e.Cols, e.Rows, useBefore ? e.StrengthBefore : e.StrengthAfter);
                }
                asset.SetFieldRowBulks(index, new AssetBulkData(target), new AssetBulkData(strength));
            });
        }

        private void UploadResult(Stroke stroke, IEnumerable<int> touched, int sectorsX)
        {
            int texels = stroke.Width * stroke.Height;
            for (int c = 0; c < stroke.Components; c++)
            {
                byte[] plane = stroke.Components == 1 ? stroke.Result : stroke.Result.AsSpan(c * texels, texels).ToArray();
                foreach ((int lod, int gx, int gz) in TerrainPaintBrush.AffectedNodes(touched, sectorsX, TerrainPaintBrush.LodCount))
                {
                    byte[] node = TerrainPaintBrush.BuildNodeTexture(plane, stroke.Width, stroke.Height, lod, gx, gz);
                    _viewport.UploadTerrainWorldData(stroke.Terrain, (uint)(TerrainAttributeTable.GpuSlotBase + stroke.Slot + c), (uint)lod, (uint)gx, (uint)gz, node);
                }
            }
        }

        private static void RectOf(int width, int height, int sx, int sz, out int x0, out int z0, out int cols, out int rows)
        {
            x0 = sx * SectorQuads;
            z0 = sz * SectorQuads;
            cols = Math.Min(SectorSamples, width - x0);
            rows = Math.Min(SectorSamples, height - z0);
        }

        private static byte[] CopyRect(byte[] field, int width, int height, int sx, int sz, int offset = 0)
        {
            RectOf(width, height, sx, sz, out int x0, out int z0, out int cols, out int rows);
            var rect = new byte[Math.Max(0, cols) * Math.Max(0, rows)];
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(field, offset + (z0 + r) * width + x0, rect, r * cols, cols);
            }
            return rect;
        }

        private static byte[][] CopyPlanes(byte[] planes, int components, int width, int height, int sx, int sz)
        {
            var rects = new byte[components][];
            for (int c = 0; c < components; c++)
            {
                rects[c] = CopyRect(planes, width, height, sx, sz, c * width * height);
            }
            return rects;
        }

        private static void WriteRect(byte[] field, int offset, int width, int x0, int z0, int cols, int rows, byte[] rect)
        {
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(rect, r * cols, field, offset + (z0 + r) * width + x0, cols);
            }
        }

        private static bool SameBytes(byte[] a, byte[] b) => a.AsSpan().SequenceEqual(b);
    }
}
