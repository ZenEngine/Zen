using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.UndoRedo;
using LogLevel = ZenEditor.Core.Services.LogLevel;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// 地形ブラシの書き戻し(ProceduralLandscape.md §3.3 L1-c)。ランタイムがストローク終了ごとに送る
    /// <c>TerrainEditSectorDeltaMsg</c>(Paint 層のセクタ差分 int16 257²)を受け、TerrainAsset の
    /// <see cref="TerrainAsset.EditLayerHeightDeltas"/>[layer](ソース寸法の int16 場)のセクタ矩形へ書き込み、
    /// dirty にする(保存 → 再 cook が正本)。Undo は矩形の前後スナップショット: Undo/Redo で矩形を戻し、
    /// ランタイムへはセクタ丸ごとを <c>TerrainEditUploadDeltaMsg</c> で上書き送信する。
    /// 同じストローク id のセクタ群は 1 つの Undo 段にまとめる(コアレス)。
    /// <para>
    /// ブラシが書く層はエディタが決める(最初のロックされていない Paint 層。無ければ "Sculpt" を作る)。
    /// ランタイムから届く layerIndex は信用しない(層 0 が Procedural / 生成層のことがある)。決めた index は
    /// ブラシ状態の LayerIndex としてランタイムへ返し、表示上の対応を揃える。
    /// </para>
    /// <para>
    /// ストローク id はランタイムの再接続で 1 からやり直すので、受信中のセクタ群は (地形, ストローク id, 接続エポック) で束ねる。
    /// 欠けたまま揃わない群(送信キューの取りこぼし等)は最後の受信から <see cref="StrokeTimeoutMs"/> で届いた分だけ適用する。
    /// </para>
    /// </summary>
    internal sealed class TerrainEditContribution : IModuleContribution
    {
        private const int SectorQuads = 256;
        private const int SectorSamples = 257;
        /// <summary>揃わないストロークを諦めて届いた分を適用するまでの時間(最後のセクタ受信から)。</summary>
        private const long StrokeTimeoutMs = 5000;

        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly IAssetManager _assets;
        private readonly IUndoRedo _undo;
        private readonly ILogService _log;

        /**
         * Undo 1 段ぶんの矩形。層は index ではなく実体で持つ(層の追加/削除で index がずれても正しい層へ戻す)。
         * SourceWidth/SourceHeight は記録時の寸法(再取り込みで変わっていたら戻さない)。
         */
        private sealed record SectorEdit(TerrainAsset Terrain, TerrainEditLayer Layer, int SourceWidth, int SourceHeight,
            int X0, int Z0, int Cols, int Rows, byte[] Before, byte[] After, int Sx, int Sz, bool Erosion);

        /// <summary>侵食ベイクの結果は strokeId の最上位ビットで区別する(EditorLinkMessages.h kTerrainErosionStrokeIdBit)。</summary>
        private const uint ErosionStrokeIdBit = 0x80000000u;
        /// <summary>侵食結果を書く Procedural 層の名前(無ければ作る)。</summary>
        private const string ErosionLayerName = "Erosion";
        /// <summary>ブラシ用の Paint 層が無いときに作る層の名前。</summary>
        private const string SculptLayerName = "Sculpt";

        /** 受信中ストロークの鍵(ランタイムの採番は再接続でやり直すのでエポックを混ぜる)。 */
        private readonly record struct StrokeKey(AssetId Terrain, uint StrokeId, long Epoch);

        /** ストローク単位で溜める受信セクタ(全部揃ってから一括適用 = 共有境界列の「前」が隣の「後」で汚れない)。 */
        private sealed record PendingSector(int Sx, int Sz, byte[] Delta);

        private sealed class PendingStroke
        {
            public int SectorCount;
            public long LastReceivedMs;
            /** sectorIndex → セクタ(同じ index / 同じ (sx,sz) の重複は捨てる)。 */
            public readonly Dictionary<uint, PendingSector> Sectors = new();
        }

        // 以下は UI スレッド専用。
        private readonly Dictionary<StrokeKey, PendingStroke> _pendingStrokes = new();
        private DispatcherTimer? _strokeTimeoutTimer;
        /** 最新の接続エポック(これより古い接続から届いたものは捨てる)。 */
        private long _epoch;
        /** 直近の編集セッション id(TerrainEditSessionBeganMsg。Upload に載せる)。 */
        private uint _sessionId;

        public TerrainEditContribution(RuntimeChannel channel, ViewportService viewport, IAssetManager assets, IUndoRedo undo, ILogService log)
        {
            _channel = channel;
            _viewport = viewport;
            _assets = assets;
            _undo = undo;
            _log = log;
        }

        public void Contribute()
        {
            // 再接続: 前の接続の受信途中のストロークを捨てる(ストローク id が 1 から再利用されるため)。
            _channel.RuntimeConnected += () =>
            {
                long epoch = _channel.ConnectionEpoch;
                Dispatcher.UIThread.Post(() => AdvanceEpoch(epoch));
            };
            // セッション開始: ブラシ層の差分をフットプリントの全セクタぶん initial=1 で送り返す(cooked は含み済み → 二重適用防止)。
            _channel.On<ZenEditor.Generated.Cpp.TerrainEditSessionBeganMsgReader>(msg =>
            {
                long epoch = _channel.DispatchConnectionEpoch;
                AssetId terrainId = msg.TerrainGuid;
                uint sessionId = msg.SessionId;
                int sectorsX = (int)msg.SectorsX, sectorsZ = (int)msg.SectorsZ;
                Dispatcher.UIThread.Post(() =>
                {
                    if (!AdvanceEpoch(epoch))
                    {
                        return;
                    }
                    _sessionId = sessionId;
                    _ = SendInitialDeltasAsync(terrainId, sessionId, sectorsX, sectorsZ);
                });
            });
            _channel.On<ZenEditor.Generated.Cpp.TerrainEditSectorDeltaMsgReader>(msg =>
            {
                long epoch = _channel.DispatchConnectionEpoch;
                AssetId terrainId = msg.TerrainGuid;
                uint strokeId = msg.StrokeId;
                int sx = (int)msg.SectorX, sz = (int)msg.SectorZ;
                int sectorCount = (int)msg.SectorCount;
                uint sectorIndex = msg.SectorIndex;
                byte[] delta = msg.Delta;
                Dispatcher.UIThread.Post(() => ReceiveSector(epoch, terrainId, strokeId, sx, sz, sectorCount, sectorIndex, delta));
            });
            _channel.On<ZenEditor.Generated.Cpp.TerrainErosionStatusMsgReader>(msg =>
            {
                uint state = msg.State;
                uint bakeId = msg.BakeId;
                float progress = msg.Progress;
                string text = state switch
                {
                    0 => $"侵食ベイク {bakeId} 開始",
                    1 => $"侵食ベイク {bakeId}: {progress * 100.0f:F0}%",
                    2 => $"侵食ベイク {bakeId} 完了(Procedural 層 \"{ErosionLayerName}\" に書き込み)",
                    _ => $"侵食ベイク {bakeId} 失敗(ロード済みの地形がない)",
                };
                LogLevel level = state == 3 ? LogLevel.Warning : LogLevel.Info;
                Dispatcher.UIThread.Post(() => _log.Log(level, text, "TerrainEdit"));
            });
        }

        /// <summary>
        /// 接続エポックを進める(UI スレッド)。古い接続から届いたものなら false(呼び出し側は捨てる)。
        /// 進んだときは前の接続の受信途中ストロークを捨てる。
        /// </summary>
        private bool AdvanceEpoch(long epoch)
        {
            if (epoch < _epoch)
            {
                return false;
            }
            if (epoch == _epoch)
            {
                return true;
            }
            _epoch = epoch;
            _sessionId = 0; // 新しい接続のセッション開始を待つ
            List<StrokeKey> stale = _pendingStrokes.Keys.Where(k => k.Epoch != epoch).ToList();
            foreach (StrokeKey key in stale)
            {
                PendingStroke stroke = _pendingStrokes[key];
                _pendingStrokes.Remove(key);
                _log.Log(LogLevel.Warning,
                    $"ランタイム再接続: ストローク {key.StrokeId} は {stroke.Sectors.Count}/{stroke.SectorCount} セクタしか届いていないので破棄しました",
                    "TerrainEdit");
            }
            return true;
        }

        private void ReceiveSector(long epoch, AssetId terrainId, uint strokeId, int sx, int sz, int sectorCount, uint sectorIndex, byte[] delta)
        {
            if (!AdvanceEpoch(epoch) || delta.Length < SectorSamples * SectorSamples * 2)
            {
                return;
            }
            var key = new StrokeKey(terrainId, strokeId, epoch);
            if (!_pendingStrokes.TryGetValue(key, out PendingStroke? stroke))
            {
                stroke = new PendingStroke();
                _pendingStrokes[key] = stroke;
            }
            stroke.SectorCount = Math.Max(stroke.SectorCount, Math.Max(sectorCount, 1));
            stroke.LastReceivedMs = Environment.TickCount64;
            if (stroke.Sectors.ContainsKey(sectorIndex) || stroke.Sectors.Values.Any(p => p.Sx == sx && p.Sz == sz))
            {
                // 重複(再送など)。同じ矩形を 2 回数えると Undo の「前」が壊れるので最初の 1 つだけ使う。
                _log.Log(LogLevel.Warning, $"ストローク {strokeId}: 重複セクタ ({sx},{sz}) index={sectorIndex} を無視しました", "TerrainEdit");
                return;
            }
            stroke.Sectors[sectorIndex] = new PendingSector(sx, sz, delta);
            if (stroke.Sectors.Count < stroke.SectorCount)
            {
                EnsureStrokeTimeoutTimer();
                return;
            }
            _pendingStrokes.Remove(key);
            _ = ApplyStrokeAsync(key, stroke.Sectors.Values.ToList());
        }

        private void EnsureStrokeTimeoutTimer()
        {
            if (_strokeTimeoutTimer == null)
            {
                _strokeTimeoutTimer = new DispatcherTimer { Interval = TimeSpan.FromSeconds(1) };
                _strokeTimeoutTimer.Tick += (_, _) => FlushTimedOutStrokes();
            }
            if (!_strokeTimeoutTimer.IsEnabled)
            {
                _strokeTimeoutTimer.Start();
            }
        }

        /** 最後の受信から時間が経っても揃わないストロークは、届いた分だけ適用する(編集が消えない・メモリを抱え続けない)。 */
        private void FlushTimedOutStrokes()
        {
            long now = Environment.TickCount64;
            List<StrokeKey> expired = _pendingStrokes.Where(kv => now - kv.Value.LastReceivedMs >= StrokeTimeoutMs).Select(kv => kv.Key).ToList();
            foreach (StrokeKey key in expired)
            {
                PendingStroke stroke = _pendingStrokes[key];
                _pendingStrokes.Remove(key);
                _log.Log(LogLevel.Warning,
                    $"ストローク {key.StrokeId}: {stroke.SectorCount} セクタ中 {stroke.Sectors.Count} しか届かないまま時間切れ。届いた分だけ適用します(欠けたセクタの編集はアセットに入りません)",
                    "TerrainEdit");
                _ = ApplyStrokeAsync(key, stroke.Sectors.Values.ToList());
            }
            if (_pendingStrokes.Count == 0)
            {
                _strokeTimeoutTimer?.Stop();
            }
        }

        private async Task ApplyStrokeAsync(StrokeKey key, List<PendingSector> pending)
        {
            if (pending.Count == 0)
            {
                return;
            }
            TerrainAsset terrain;
            try
            {
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(key.Terrain);
                terrain = _assets.Get(handle);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形アセット {key.Terrain} を開けません: {e.Message}", "TerrainEdit");
                return;
            }
            try
            {
                ApplyStroke(terrain, key.StrokeId, pending);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"ストローク {key.StrokeId} の書き戻しに失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        private void ApplyStroke(TerrainAsset terrain, uint strokeId, List<PendingSector> pending)
        {
            int width = terrain.SourceWidth, height = terrain.SourceHeight;
            if (width <= 0 || height <= 0)
            {
                return;
            }
            bool erosion = (strokeId & ErosionStrokeIdBit) != 0;
            // 侵食: Procedural 層 "Erosion" に**加算**する(差分はランタイムの現在の合成高さ = この層の既存分を含む高さからの変化)。
            // ブラシ: 最初のロックされていない Paint 層(無ければ作る)。
            int layer = erosion ? EnsureErosionLayer(terrain) : ResolveBrushLayer(terrain, create: true);
            if (layer < 0 || layer >= terrain.EditLayerHeightDeltas.Count)
            {
                return;
            }
            TerrainEditLayer layerObject = terrain.EditLayers[layer];
            if (!erosion)
            {
                SyncBrushLayerIndex(layer);
            }
            byte[] field = terrain.EditLayerHeightDeltas[layer].Load();
            if (field.Length == 0)
            {
                field = new byte[width * height * 2]; // 空の層(未確保)だけは新しく作る
            }
            else if (field.Length != width * height * 2)
            {
                // 寸法が合わない場を丸ごと 0 で置き換えると既存の編集が消えるので、書かない。
                _log.Log(LogLevel.Warning,
                    $"層 \"{layerObject.Name}\" の差分サイズ {field.Length} B がソース {width}x{height} と合いません。ストローク {strokeId} は書き戻しません",
                    "TerrainEdit");
                return;
            }
            // (1) 全セクタの「前」を、何も書く前の場から取る。
            var edits = new List<SectorEdit>();
            foreach (PendingSector ps in pending)
            {
                int x0 = ps.Sx * SectorQuads, z0 = ps.Sz * SectorQuads;
                int cols = Math.Min(SectorSamples, width - x0), rows = Math.Min(SectorSamples, height - z0);
                if (ps.Sx < 0 || ps.Sz < 0 || cols <= 0 || rows <= 0)
                {
                    continue;
                }
                byte[] before = CopyRect(field, width, x0, z0, cols, rows);
                byte[] after = new byte[cols * rows * 2];
                for (int r = 0; r < rows; r++)
                {
                    Buffer.BlockCopy(ps.Delta, (r * SectorSamples) * 2, after, r * cols * 2, cols * 2);
                }
                if (erosion)
                {
                    AddClampedInt16(before, after);
                }
                edits.Add(new SectorEdit(terrain, layerObject, width, height, x0, z0, cols, rows, before, after, ps.Sx, ps.Sz, erosion));
            }
            // (2) まとめて書く(共有境界列は両セクタで同じ値 = GPU の同じ状態から来ている)。
            bool anyChange = false;
            foreach (SectorEdit e in edits)
            {
                if (SameBytes(e.Before, e.After))
                {
                    continue;
                }
                anyChange = true;
                WriteRect(field, width, e.X0, e.Z0, e.Cols, e.Rows, e.After);
            }
            if (!anyChange)
            {
                return;
            }
            terrain.EditLayerHeightDeltas[layer] = new AssetBulkData(field);
            _assets.MarkDirty(terrain.AssetId);
            SectorEdit[] group = edits.ToArray();
            _undo.Push(erosion ? "Terrain Erosion" : "Terrain Brush",
                undo: () => RestoreGroup(group, useBefore: true),
                redo: () => RestoreGroup(group, useBefore: false));
        }

        /**
         * グループ全体を場へ戻してから、各セクタ 257² をランタイムへ送る(送る前に全矩形を書く = 共有列が整合)。
         * Undo/Redo 履歴の中で呼ばれるので**例外を外へ出さない**(出すと履歴全体が壊れた扱いになる)。
         */
        private void RestoreGroup(SectorEdit[] group, bool useBefore)
        {
            if (group.Length == 0)
            {
                return;
            }
            try
            {
                SectorEdit first = group[0];
                TerrainAsset terrain = first.Terrain;
                int layer = terrain.EditLayers.IndexOf(first.Layer);
                if (layer < 0 || layer >= terrain.EditLayerHeightDeltas.Count)
                {
                    _log.Log(LogLevel.Warning, $"層 \"{first.Layer.Name}\" は削除済みのため地形編集の Undo/Redo を適用しません", "TerrainEdit");
                    return;
                }
                int width = terrain.SourceWidth, height = terrain.SourceHeight;
                if (width != first.SourceWidth || height != first.SourceHeight)
                {
                    _log.Log(LogLevel.Warning,
                        $"地形のソース寸法が変わった({first.SourceWidth}x{first.SourceHeight} → {width}x{height})ため地形編集の Undo/Redo を適用しません",
                        "TerrainEdit");
                    return;
                }
                byte[] field = terrain.EditLayerHeightDeltas[layer].Load();
                if (field.Length == 0)
                {
                    field = new byte[width * height * 2];
                }
                else if (field.Length != width * height * 2)
                {
                    _log.Log(LogLevel.Warning, $"層 \"{first.Layer.Name}\" の差分サイズが合わないため地形編集の Undo/Redo を適用しません", "TerrainEdit");
                    return;
                }
                foreach (SectorEdit e in group)
                {
                    WriteRect(field, width, e.X0, e.Z0, e.Cols, e.Rows, useBefore ? e.Before : e.After);
                }
                terrain.EditLayerHeightDeltas[layer] = new AssetBulkData(field);
                _assets.MarkDirty(terrain.AssetId);
                if (first.Erosion)
                {
                    // ランタイムの編集セッションは Paint 層 1 枚だけを持つので、侵食層の Undo/Redo は保存 → 再 cook で表示に反映する。
                    _log.Log(LogLevel.Info, "侵食層の Undo/Redo はアセットに反映済み。表示は保存 → 再 cook で更新されます", "TerrainEdit");
                    return;
                }
                if (layer != (int)_viewport.TerrainBrush.LayerIndex)
                {
                    // ランタイムのセッションが持っているのは現在のブラシ層だけ。
                    _log.Log(LogLevel.Info, $"層 \"{first.Layer.Name}\" の Undo/Redo はアセットに反映済み。表示は保存 → 再 cook で更新されます", "TerrainEdit");
                    return;
                }
                foreach (SectorEdit e in group)
                {
                    _viewport.UploadTerrainDelta(_sessionId, (uint)e.Sx, (uint)e.Sz, BuildSector(field, width, height, e.X0, e.Z0));
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形編集の Undo/Redo に失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        private async Task SendInitialDeltasAsync(AssetId terrainId, uint sessionId, int sectorsX, int sectorsZ)
        {
            TerrainAsset terrain;
            try
            {
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(terrainId);
                terrain = _assets.Get(handle);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形アセット {terrainId} を開けません: {e.Message}", "TerrainEdit");
                return;
            }
            if (_sessionId != sessionId)
            {
                return; // ロード待ちの間に次のセッションが始まった(そちらが送る)
            }
            try
            {
                int width = terrain.SourceWidth, height = terrain.SourceHeight;
                if (width <= 0 || height <= 0 || sectorsX <= 0 || sectorsZ <= 0)
                {
                    return;
                }
                // ブラシ層を決めてランタイムへ知らせる(層が無ければ、最初のストロークで末尾に作る index を先に伝える)。
                int layer = ResolveBrushLayer(terrain, create: false);
                SyncBrushLayerIndex(layer >= 0 ? layer : terrain.EditLayers.Count);
                byte[]? field = layer >= 0 && layer < terrain.EditLayerHeightDeltas.Count ? terrain.EditLayerHeightDeltas[layer].Load() : null;
                if (field != null && field.Length == 0)
                {
                    field = null;
                }
                else if (field != null && field.Length != width * height * 2)
                {
                    _log.Log(LogLevel.Warning,
                        $"層 \"{terrain.EditLayers[layer].Name}\" の差分サイズ {field.Length} B がソース {width}x{height} と合いません。ランタイムへ既存差分を送りません",
                        "TerrainEdit");
                    return;
                }
                // 差分 0 のセクタも送る: セッションをやり直したランタイムの base をフットプリント全体でこの層と揃える。
                byte[] zero = new byte[SectorSamples * SectorSamples * 2];
                for (int sz = 0; sz < sectorsZ; sz++)
                {
                    for (int sx = 0; sx < sectorsX; sx++)
                    {
                        byte[] sector = field != null ? BuildSector(field, width, height, sx * SectorQuads, sz * SectorQuads) : zero;
                        _viewport.UploadTerrainDelta(sessionId, (uint)sx, (uint)sz, sector, initial: true);
                    }
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形編集セッションへの既存差分の送信に失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        /// <summary>
        /// ブラシが書く層の index(最初のロックされていない Paint 層)。無ければ create=true で "Sculpt" を末尾に作る。
        /// 取り込み前の地形・create=false で無いときは -1。
        /// </summary>
        private int ResolveBrushLayer(TerrainAsset terrain, bool create)
        {
            for (int i = 0; i < terrain.EditLayers.Count; i++)
            {
                TerrainEditLayer l = terrain.EditLayers[i];
                if (l.Kind == TerrainEditLayerKind.Paint && !l.Locked)
                {
                    return i;
                }
            }
            if (!create || terrain.AddPaintLayer(SculptLayerName) == null)
            {
                return -1;
            }
            _assets.MarkDirty(terrain.AssetId);
            return terrain.EditLayers.Count - 1;
        }

        /** ブラシ状態の LayerIndex をエディタが決めた層に揃える(変わったときだけ全量送信される)。 */
        private void SyncBrushLayerIndex(int layer)
        {
            if (layer >= 0 && _viewport.TerrainBrush.LayerIndex != (uint)layer)
            {
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { LayerIndex = (uint)layer });
            }
        }

        /// <summary>セクタ 257² を組み立てる(ソース範囲外の列/行は cook と同じ edge clamp)。</summary>
        private static byte[] BuildSector(byte[] field, int width, int height, int x0, int z0)
        {
            byte[] sector = new byte[SectorSamples * SectorSamples * 2];
            for (int r = 0; r < SectorSamples; r++)
            {
                int srcRow = Math.Min(z0 + r, height - 1);
                for (int c = 0; c < SectorSamples; c++)
                {
                    int srcCol = Math.Min(x0 + c, width - 1);
                    int src = (srcRow * width + srcCol) * 2;
                    int dst = (r * SectorSamples + c) * 2;
                    sector[dst] = field[src];
                    sector[dst + 1] = field[src + 1];
                }
            }
            return sector;
        }

        private static byte[] CopyRect(byte[] field, int width, int x0, int z0, int cols, int rows)
        {
            byte[] rect = new byte[cols * rows * 2];
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(field, ((z0 + r) * width + x0) * 2, rect, r * cols * 2, cols * 2);
            }
            return rect;
        }

        private static void WriteRect(byte[] field, int width, int x0, int z0, int cols, int rows, byte[] rect)
        {
            for (int r = 0; r < rows; r++)
            {
                Buffer.BlockCopy(rect, r * cols * 2, field, ((z0 + r) * width + x0) * 2, cols * 2);
            }
        }

        private static bool SameBytes(byte[] a, byte[] b) => a.AsSpan().SequenceEqual(b);

        /// <summary>Procedural 層 "Erosion" の index(無ければ末尾に作る)。取り込み前の地形は -1。</summary>
        private static int EnsureErosionLayer(TerrainAsset terrain)
        {
            for (int i = 0; i < terrain.EditLayers.Count; i++)
            {
                if (terrain.EditLayers[i].Kind == TerrainEditLayerKind.Procedural && terrain.EditLayers[i].Name == ErosionLayerName)
                {
                    return i;
                }
            }
            return terrain.AddProceduralLayer(ErosionLayerName) != null ? terrain.EditLayers.Count - 1 : -1;
        }

        /// <summary>after[i] := clamp(before[i] + after[i])(int16 LE)。</summary>
        internal static void AddClampedInt16(byte[] before, byte[] after)
        {
            for (int i = 0; i + 1 < after.Length && i + 1 < before.Length; i += 2)
            {
                int sum = BitConverter.ToInt16(before, i) + BitConverter.ToInt16(after, i);
                short clamped = (short)Math.Clamp(sum, short.MinValue, short.MaxValue);
                after[i] = (byte)(clamped & 0xFF);
                after[i + 1] = (byte)((clamped >> 8) & 0xFF);
            }
        }
    }
}
