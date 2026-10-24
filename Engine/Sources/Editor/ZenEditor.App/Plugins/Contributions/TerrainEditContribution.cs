using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Terrain;
using ZenEditor.Ipc;
using ZenEditor.UI;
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
    /// 書き込み先(ProceduralLandscape.md §8.2): 選択はブラシ状態の LayerId(エディタの状態)で、適用時に決め直さない。
    /// 地形を開いたときだけ <see cref="TerrainBrushTargeting.Resolve"/> で初期値を選び、書けない層なら切り替えずに
    /// canWrite=0 と理由を表示する(層の自動作成はしない。「Paint 層を追加」で明示的に足す)。
    /// ランタイムは編集セッションを層に束縛し、返す差分には**セッションの層 id** を載せる。書き戻しはその id の層へ
    /// (現在の選択ではない)。セッション開始時の既存差分(initial)も SessionBegan の層を送る。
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
        private readonly ICommandRegistry? _commands;
        private readonly TerrainToolState? _toolState;
        private readonly IAssetRegistry? _registry;
        private readonly AssetSerializer? _serializer;

        // ---- ライブ cook(§8.2 (i)): 高さの足し算で出せない変更を、保存せずに cook してランタイムへ差し替える ----
        /** ライブ cook の待ち時間(連続した編集をまとめる)。 */
        private static readonly TimeSpan LiveCookDebounce = TimeSpan.FromMilliseconds(400);
        /** 最後に表示へ出した(または出す予定の)「足し算で出せない部分」の指紋。null = まだ見ていない。 */
        private string? _liveSignature;
        private bool _liveDirty;
        private bool _liveCooking;
        private long _liveGeneration;
        private int _liveCounter;
        private DispatcherTimer? _liveDebounceTimer;
        /** 差し替え後の最初のセッション開始で _appliedScale をこれに揃える(= ランタイムの物理高さに入っている係数)。 */
        private Dictionary<Guid, float>? _liveSnapshotScales;
        private bool _liveReloadPending;
        /** 再接続後、保存済みの cook を表示しているが中身は未保存 = 最初のセッションでライブ cook する。 */
        private bool _liveNeededOnSession;
        // ---- セクタ差分ライブ反映(§13.10): 生成物スプラインの変更を全体 cook なしで表示へ写す ----
        /** ランタイムが今表示している生成物スプライン(深いコピー)。null = 不明(次のスプライン変更は全体ライブ cook)。 */
        private List<TerrainSpline>? _liveSplines;
        private List<TerrainPatch>? _livePatches; // ランタイムが表示しているパッチ(地形ボリューム §13.15。_liveSplines と同じ寿命)
        private bool _diffRunning;
        /** 走行中 / セッション待ちの間に次の変更が来た(終わったら・セッションが始まったらもう 1 回)。 */
        private bool _diffQueued;
        private int _diffCounter;
        /// <summary>ランタイムの Field の表示が対応している中身(ZNAS スナップショット)。Field だけの差分(高さのブラシの後)の「旧」。</summary>
        private byte[]? _fieldBaseline;
        private DispatcherTimer? _fieldDiffTimer;
        private bool _fieldDiffRunning;
        private bool _fieldDiffQueued;
        private static readonly TimeSpan FieldDiffDebounce = TimeSpan.FromMilliseconds(250);
        /// <summary>中身の世代(MarkTerrainDirty ごとに進む)。Field の差分の途中で進んだら結果を捨てる(古い結果を表示へ写さない)。</summary>
        private long _contentGeneration;
        // ---- 計測(TerrainPerf): 要求の時刻 → 表示への反映まで ----
        private long _fieldRequestedAt;
        private long _liveRequestedAt;
        private string _liveRequestReason = string.Empty;
        private TerrainPerf? _liveReloadPerf;
        private string _liveReloadReason = string.Empty;
        /** テスト用: セクタ差分の適用結果(送ったセクタ数・層数)を観測する。 */
        internal event Action<int, int>? LiveDiffApplied;
        /** 直近に見たブラシの有効状態(OFF → ON で Terrain パネルを前に出す)。 */
        private bool _brushWasEnabled;
        /**
         * 層ごとの「ランタイムの表示に入っている係数」(表示中 = α·u、非表示 = 0。段階 3)。RefreshTarget が今の値と比べ、
         * 変わった層の寄与の差 (新 − 旧)·D を base 補正で送る = パネル操作・詳細パネルでの直接編集・Undo が同じ経路で追従する。
         * 地形の差し替え / 再接続で今の値から取り直す(ランタイムの物理高さ = cooked = 保存済みの値、とみなす)。
         */
        private readonly Dictionary<Guid, float> _appliedScale = new();
        /** 消した層(Undo で戻るまで)。消した直後に届く読み戻し(同じ層宛て)は黙って捨てる = 紛らわしい警告を出さない。 */
        private readonly HashSet<Guid> _deletedLayerIds = new();
        /** 直近の編集セッションのセクタ数(base 補正の範囲)。 */
        private int _sessionSectorsX, _sessionSectorsZ;
        /** 直近に出した書き込み先の文言(変わったときだけ Output Log へ出す)。 */
        private string? _lastTargetText;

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
        /// <summary>「Paint 層を追加」で作る層の名前(重なれば番号を付ける)。</summary>
        private const string SculptLayerName = "Sculpt";
        /// <summary>ブラシ有効中に書き込み先の状態(ロック/可視/alpha の変更)を見直す間隔。</summary>
        private static readonly TimeSpan TargetRefreshInterval = TimeSpan.FromMilliseconds(500);

        /** 受信中ストロークの鍵(ランタイムの採番は再接続でやり直すのでエポックを混ぜる)。 */
        private readonly record struct StrokeKey(AssetId Terrain, uint StrokeId, long Epoch);

        /** ストローク単位で溜める受信セクタ(全部揃ってから一括適用 = 共有境界列の「前」が隣の「後」で汚れない)。 */
        internal sealed record PendingSector(int Sx, int Sz, byte[] Delta);

        private sealed class PendingStroke
        {
            /** 最初に届いたセクタの層 id(同じストロークで違う層のセクタは捨てる)。 */
            public AssetId LayerId;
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
        /** 直近の編集セッションが束縛している層(Undo/Redo の上書きはこの層のときだけランタイムへ送る)。 */
        private AssetId _sessionLayerId;
        /** 直近の編集セッションの地形(書き込み先の選択・表示の対象)。 */
        private TerrainAsset? _terrain;
        private DispatcherTimer? _targetRefreshTimer;

        public TerrainEditContribution(RuntimeChannel channel, ViewportService viewport, IAssetManager assets, IUndoRedo undo, ILogService log,
            ICommandRegistry? commands = null, TerrainToolState? toolState = null, IAssetRegistry? registry = null,
            AssetSerializer? serializer = null)
        {
            _toolState = toolState;
            _registry = registry;
            _serializer = serializer;
            _channel = channel;
            _viewport = viewport;
            _assets = assets;
            _undo = undo;
            _log = log;
            _commands = commands;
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
                AssetId layerId = msg.LayerId;
                int sectorsX = (int)msg.SectorsX, sectorsZ = (int)msg.SectorsZ;
                Dispatcher.UIThread.Post(() =>
                {
                    if (!AdvanceEpoch(epoch))
                    {
                        return;
                    }
                    BeginSession(sessionId, layerId);
                    _ = BeginSessionAsync(terrainId, sessionId, layerId, sectorsX, sectorsZ);
                });
            });
            RegisterCommands();
            // 保存 → 通常の cook-on-resolve が保存済みの結果を読み直させる(中身は今と同じ)= その時点の係数で揃える。
            _assets.Saved += id => Dispatcher.UIThread.Post(() => OnAssetSaved(id));
            // Undo/Redo(詳細パネルでのレイヤー編集の取り消しを含む)の直後に表示へ追従させる(寄与の差の base 補正)。
            _undo.Changed += () => Dispatcher.UIThread.Post(() =>
            {
                if (_terrain != null)
                {
                    RefreshTarget();
                }
            });
            _viewport.TerrainBrushChanged += () => Dispatcher.UIThread.Post(OnBrushChanged);
            // 属性表(§13.11)が変わったら「塗る」の名前と型を写し直す。
            TerrainAttributes.Changed += () => Dispatcher.UIThread.Post(() =>
            {
                if (_terrain != null)
                {
                    RefreshTarget();
                }
            });
            if (_toolState != null)
            {
                _toolState.SelectLayerRequested += id => Dispatcher.UIThread.Post(() => SelectLayer(id));
                _toolState.LayerOpRequested += (id, op, value) => Dispatcher.UIThread.Post(() => ApplyLayerOp(id, op, value));
                _toolState.StackToggleRequested += (key, what) => Dispatcher.UIThread.Post(() => ToggleStackRow(key, what));
                _toolState.FieldRowOpRequested += (op, field, row, source) => Dispatcher.UIThread.Post(() => ApplyFieldRowOp(op, field, row, source));
                _toolState.FieldRowEdited += row => Dispatcher.UIThread.Post(() => OnFieldRowEdited(row));
                _toolState.RenameLayerRequested += (id, name) => Dispatcher.UIThread.Post(() => RenameLayer(id, name));
                _toolState.MoveLayerToRequested += (id, index) => Dispatcher.UIThread.Post(() => MoveLayerTo(id, index));
                _toolState.LayerEdited += layer => Dispatcher.UIThread.Post(() => OnLayerEditedInDetails(layer));
                _toolState.ErosionBakeRequested += options => Dispatcher.UIThread.Post(() => BakeErosion(options));
                _toolState.TerrainAssetChanged += (terrain, previous, previousPatches) => Dispatcher.UIThread.Post(() => NotifyTerrainChanged(terrain, previous, previousPatches));
            }
            _channel.On<ZenEditor.Generated.Cpp.TerrainEditSectorDeltaMsgReader>(msg =>
            {
                long epoch = _channel.DispatchConnectionEpoch;
                AssetId terrainId = msg.TerrainGuid;
                uint strokeId = msg.StrokeId;
                AssetId layerId = msg.LayerId;
                int sx = (int)msg.SectorX, sz = (int)msg.SectorZ;
                int sectorCount = (int)msg.SectorCount;
                uint sectorIndex = msg.SectorIndex;
                byte[] delta = msg.Delta;
                Dispatcher.UIThread.Post(() => ReceiveSector(epoch, terrainId, strokeId, layerId, sx, sz, sectorCount, sectorIndex, delta));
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
                Dispatcher.UIThread.Post(() =>
                {
                    _log.Log(level, text, "TerrainEdit");
                    _toolState?.SetErosionStatus(text);
                });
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
            _sessionLayerId = AssetId.Empty;
            _appliedScale.Clear(); // ランタイムが上げ直された = 物理高さは cooked から(次の AttachTerrain で取り直す)
            // 上げ直したランタイムは保存済みの cook を読む。未保存の変更があれば、最初のセッションでライブ cook し直す。
            _liveNeededOnSession = _terrain != null && _assets.IsDirty(_terrain.AssetId);
            _liveReloadPending = false;
            _liveSignature = null;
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

        private void ReceiveSector(long epoch, AssetId terrainId, uint strokeId, AssetId layerId, int sx, int sz, int sectorCount, uint sectorIndex, byte[] delta)
        {
            if (!AdvanceEpoch(epoch) || delta.Length < SectorSamples * SectorSamples * 2)
            {
                _log.Log(LogLevel.Debug, $"ストローク {strokeId}: 古い接続か寸法違いのセクタ ({sx},{sz}) を捨てました", "TerrainEdit");
                return;
            }
            var key = new StrokeKey(terrainId, strokeId, epoch);
            if (!_pendingStrokes.TryGetValue(key, out PendingStroke? stroke))
            {
                stroke = new PendingStroke { LayerId = layerId };
                _pendingStrokes[key] = stroke;
            }
            else if (stroke.LayerId != layerId)
            {
                _log.Log(LogLevel.Warning, $"ストローク {strokeId}: 層の違うセクタ ({sx},{sz}) を無視しました", "TerrainEdit");
                return;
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
            _ = ApplyStrokeAsync(key, stroke.LayerId, stroke.Sectors.Values.ToList());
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
                _ = ApplyStrokeAsync(key, stroke.LayerId, stroke.Sectors.Values.ToList());
            }
            if (_pendingStrokes.Count == 0)
            {
                _strokeTimeoutTimer?.Stop();
            }
        }

        private async Task ApplyStrokeAsync(StrokeKey key, AssetId layerId, List<PendingSector> pending)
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
                ApplyStroke(terrain, key.StrokeId, layerId, pending);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"ストローク {key.StrokeId} の書き戻しに失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        /// <summary>
        /// ストロークのセクタ群を層へ書き戻して Undo 1 段にする。ブラシは <paramref name="layerId"/>(ランタイムのセッションが
        /// 束縛していた層)へ書く: 現在の選択ではない・見つからなければ捨てる(別の層へ落とさない)・開始後にロック/非表示に
        /// なっていても書く(開始時点では正当な編集)。侵食は Procedural 層 "Erosion"(無ければ作る)へ加算する。
        /// </summary>
        internal void ApplyStroke(TerrainAsset terrain, uint strokeId, AssetId layerId, List<PendingSector> pending)
        {
            int width = terrain.SourceWidth, height = terrain.SourceHeight;
            if (width <= 0 || height <= 0)
            {
                return;
            }
            bool erosion = (strokeId & ErosionStrokeIdBit) != 0;
            // 侵食: Procedural 層 "Erosion" に**加算**する(差分はランタイムの現在の合成高さ = この層の既存分を含む高さからの変化)。
            // ブラシ: セッションの層(id で引く)。
            int layer;
            bool writtenAfterBlocked = false; // 開始後にロック/非表示になった層への書き戻し(変化があったときだけ知らせる)
            if (erosion)
            {
                layer = EnsureErosionLayer(terrain);
            }
            else
            {
                TerrainEditLayer? target = TerrainBrushTargeting.FindLayer(terrain, layerId.ToGuid());
                if (target == null)
                {
                    if (!_deletedLayerIds.Contains(layerId.ToGuid()))
                    {
                        _log.Log(LogLevel.Warning, $"ストローク {strokeId} の書き込み先の層 {layerId} が見つからないので書き戻しません", "TerrainEdit");
                    }
                    return;
                }
                writtenAfterBlocked = TerrainBrushTargeting.Check(target) != TerrainBrushBlockReason.None;
                layer = terrain.EditLayers.IndexOf(target);
            }
            if (layer < 0 || layer >= terrain.EditLayers.Count)
            {
                return;
            }
            // bulk 配列は層より短いことがある(遅延確保。アセットの詳細パネルで足した層など)= 添字を揃えてから書く。
            terrain.EnsureEditLayerBulkSlots();
            TerrainEditLayer layerObject = terrain.EditLayers[layer];
            byte[] field = terrain.EditLayerHeightDeltas[layer]?.Load() ?? Array.Empty<byte>(); // 追加直後の層は bulk 未確保(null)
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
            _log.Log(LogLevel.Debug, $"ストローク {strokeId}: 層 \"{layerObject.Name}\" へ {edits.Count} セクタ(変化 {(anyChange ? "あり" : "なし")})", "TerrainEdit");
            if (!anyChange)
            {
                return; // 読み戻しだけ(Undo/Redo・base 補正の後の物理更新)= 何も書かない
            }
            if (writtenAfterBlocked)
            {
                _log.Log(LogLevel.Info, $"ストローク {strokeId}: 層 \"{layerObject.Name}\" は開始後に書けない状態になりましたが、開始時点の編集として書き戻します", "TerrainEdit");
            }
            terrain.EditLayerHeightDeltas[layer] = new AssetBulkData(field);
            MarkTerrainDirty(terrain.AssetId);
            if (TerrainLiveCook.HasVisibleGeneratedLayerAbove(terrain, layer))
            {
                RequestLiveCook("生成物レイヤーの下を編集"); // 生成物は下の合成結果から作られる = 足し算では出せない
            }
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
                terrain.EnsureEditLayerBulkSlots();
                if (layer < 0)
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
                byte[] field = terrain.EditLayerHeightDeltas[layer]?.Load() ?? Array.Empty<byte>(); // 追加直後の層は bulk 未確保(null)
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
                MarkTerrainDirty(terrain.AssetId);
                if (TerrainLiveCook.HasVisibleGeneratedLayerAbove(terrain, layer))
                {
                    RequestLiveCook("生成物レイヤーの下の Undo/Redo");
                }
                bool sessionLayer = !first.Erosion && AssetId.FromGuid(first.Layer.Id) == _sessionLayerId;
                if (sessionLayer)
                {
                    // セッションが持っている層 = 差分テクスチャをセクタ丸ごと上書きする。
                    foreach (SectorEdit e in group)
                    {
                        _viewport.UploadTerrainDelta(_sessionId, _sessionLayerId, (uint)e.Sx, (uint)e.Sz, BuildSector(field, width, height, e.X0, e.Z0));
                        if (!first.Layer.Visible)
                        {
                            // 非表示の層: 合成は差分を α·u で足すので、その分を base から引いて表示を変えない(段階 3)。
                            float hiddenScale = first.Layer.HeightAlpha * (first.Layer.HeightUnit > 0.0f ? first.Layer.HeightUnit : 0.01f);
                            float[] cancel = TerrainBaseAdjust.BuildSectorOffsets(useBefore ? e.After : e.Before, useBefore ? e.Before : e.After,
                                e.Cols, e.Rows, -hiddenScale);
                            if (!TerrainBaseAdjust.IsZero(cancel))
                            {
                                _viewport.AdjustTerrainBase(_sessionId, (uint)e.Sx, (uint)e.Sz, cancel);
                            }
                        }
                    }
                    return;
                }
                // セッション外の層(侵食層・別の Paint 層): 寄与の差 α·u·(後 − 前) を base に足す(§8.2 (e))。
                // 非表示の層は cooked にも表示にも寄与していないので、アセットだけ変えれば足りる。
                if (!first.Layer.Visible)
                {
                    return;
                }
                if (_sessionId == 0)
                {
                    _log.Log(LogLevel.Info, $"層 \"{first.Layer.Name}\" の Undo/Redo はアセットに反映済み(編集セッションが無いので表示は次のセッションで反映)", "TerrainEdit");
                    return;
                }
                float scale = first.Layer.HeightAlpha * (first.Layer.HeightUnit > 0.0f ? first.Layer.HeightUnit : 0.01f);
                foreach (SectorEdit e in group)
                {
                    byte[] from = useBefore ? e.After : e.Before;
                    byte[] to = useBefore ? e.Before : e.After;
                    float[] offsets = TerrainBaseAdjust.BuildSectorOffsets(from, to, e.Cols, e.Rows, scale);
                    if (!TerrainBaseAdjust.IsZero(offsets))
                    {
                        _viewport.AdjustTerrainBase(_sessionId, (uint)e.Sx, (uint)e.Sz, offsets);
                    }
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形編集の Undo/Redo に失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        /// <summary>
        /// セッション開始(SessionBegan): 地形を開き、書き込み先を見直してランタイムへ知らせ(変われば張り直される)、
        /// セッションの層の既存差分を initial で送る。
        /// </summary>
        private async Task BeginSessionAsync(AssetId terrainId, uint sessionId, AssetId layerId, int sectorsX, int sectorsZ)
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
            _sessionSectorsX = sectorsX;
            _sessionSectorsZ = sectorsZ;
            if (_liveReloadPending && _liveSnapshotScales != null && ReferenceEquals(_terrain, terrain))
            {
                // cook し直した結果へ差し替わった = 物理高さに入っている係数は cook したときの値。
                _appliedScale.Clear();
                foreach ((Guid id, float scale) in _liveSnapshotScales)
                {
                    _appliedScale[id] = scale;
                }
                _liveReloadPending = false;
                if (_liveReloadPerf != null)
                {
                    _liveReloadPerf.Phase("ランタイムの読み込み→セッション");
                    _liveReloadPerf.Log(_log, "ライブ cook(要求 → 表示)", _liveReloadReason);
                    _liveReloadPerf = null;
                }
            }
            AttachTerrain(terrain);
            if (_liveNeededOnSession)
            {
                _liveNeededOnSession = false;
                RequestLiveCook("未保存の変更を再接続したランタイムへ反映");
            }
            SendInitialDeltas(terrain, sessionId, layerId, sectorsX, sectorsZ);
            if (_diffQueued)
            {
                RequestLiveDiff(); // セッション待ちだった生成物の変更(§13.10)
            }
        }

        /// <summary>編集セッションの開始通知(セッション id と、セッションが束縛した層)を受ける。</summary>
        internal void BeginSession(uint sessionId, AssetId layerId)
        {
            _sessionId = sessionId;
            _sessionLayerId = layerId;
        }

        /// <summary>パネルから層を選ぶ(どの層も選べる。描けない層なら理由を表示し、ストロークは始まらない)。</summary>
        internal void SelectLayer(AssetId id)
        {
            TerrainEditLayer? layer = _terrain != null ? TerrainBrushTargeting.FindLayer(_terrain, id.ToGuid()) : null;
            if (layer == null)
            {
                return;
            }
            _viewport.SetTerrainBrush(_viewport.TerrainBrush with { LayerId = id });
            RefreshTarget();
        }

        private void OnBrushChanged()
        {
            UpdateTargetRefreshTimer();
            bool enabled = _viewport.TerrainBrush.Enabled;
            if (enabled && !_brushWasEnabled)
            {
                _commands?.TryInvoke("Window.Panel.TerrainTool", new CommandContext()); // 地形モードに入ったらパネルを前へ
            }
            _brushWasEnabled = enabled;
        }

        /// <summary>ブラシの対象の地形を差し替えて書き込み先を見直す(セッション開始時)。</summary>
        internal void AttachTerrain(TerrainAsset terrain)
        {
            if (!ReferenceEquals(_terrain, terrain) || _appliedScale.Count == 0)
            {
                _appliedScale.Clear();
                foreach (TerrainEditLayer layer in terrain.EditLayers)
                {
                    _appliedScale[layer.Id] = EffectiveScale(layer);
                }
            }
            if (!ReferenceEquals(_terrain, terrain))
            {
                _terrain = terrain;
                ResetFieldBaseline(); // ランタイムは今の中身の cook(保存済み / ライブ)を表示している
            }
            // 地形をアタッチしている間はブラシ OFF でも編集セッションを張らせる(セクタ差分ライブ反映の宛先 §13.10)。
            _viewport.SetTerrainLiveSession(true);
            RefreshTarget();
        }

        /// <summary>
        /// 地形アセットがブラシ以外の経路(レベルの TerrainSplineComponent の同期 = §13.2 / WorldData ペイント = §13.5)で変わった。
        /// ブラシモードでなくても表示へ反映するため、未アタッチなら今の地形をアタッチする。別の地形を編集中なら何もしない
        /// (その地形は保存 → 再 cook で反映)。
        /// <paramref name="previousSplines"/> が来た(= スプライン同期)ときは、cook 専用の指紋が変わっていなければ
        /// セクタ差分(§13.10)で表示へ写す。それ以外はライブ cook の指紋で判断する。
        /// </summary>
        /// <summary>地形を dirty にして「中身が変わった」を知らせる(焼き込み配置のライブ焼き直し等の派生物が追従する)。</summary>
        private void MarkTerrainDirty(AssetId terrainId)
        {
            _assets.MarkDirty(terrainId);
            _toolState?.NotifyTerrainContentChanged(terrainId);
            _contentGeneration++;
            ScheduleFieldDiff();
        }

        /// <summary>高さを参照する Field の行があるか(あれば高さの変更で Field が変わる)。</summary>
        private static bool HasHeightReferences(TerrainAsset terrain) =>
            terrain.FieldRows.Exists(r => r.Visible && r.Kind == TerrainFieldRowKind.Reference);

        /// <summary>Field の表示の基準を今の中身にする(ライブ cook / 保存 / アタッチ / 差分の反映の後)。</summary>
        private void ResetFieldBaseline(byte[]? snapshot = null)
        {
            if (_terrain == null || _serializer == null)
            {
                return;
            }
            _fieldBaseline = snapshot ?? (HasHeightReferences(_terrain) ? TerrainLiveCook.Snapshot(_terrain, _serializer) : null);
        }

        /**
         * Field だけの差分を予約する(TerrainFields.md §4)。高さのブラシは GPU 編集セッションが表示と物理へ即反映するが、
         * 高さを参照する Field(傾斜 → 岩 など)は cook の評価でしか変わらない = ストロークの確定後に「基準 → 今」の Field の差を
         * Zen-TerrainCookHost.dll で取り、変わったノードだけを TerrainWorldDataUploadMsg で写す(高さは送らない)。
         */
        private void ScheduleFieldDiff()
        {
            if (_terrain == null || _serializer == null || !HasHeightReferences(_terrain))
            {
                return;
            }
            if (_fieldRequestedAt == 0)
            {
                _fieldRequestedAt = System.Diagnostics.Stopwatch.GetTimestamp();
            }
            if (_fieldDiffTimer == null)
            {
                _fieldDiffTimer = new DispatcherTimer { Interval = FieldDiffDebounce };
                _fieldDiffTimer.Tick += (_, _) =>
                {
                    _fieldDiffTimer!.Stop();
                    _ = RunFieldDiffAsync();
                };
            }
            _fieldDiffTimer.Stop();
            _fieldDiffTimer.Start();
        }

        private async Task RunFieldDiffAsync()
        {
            if (_fieldDiffRunning)
            {
                _fieldDiffQueued = true;
                return;
            }
            _fieldDiffRunning = true;
            try
            {
                do
                {
                    _fieldDiffQueued = false;
                    TerrainAsset? terrain = _terrain;
                    if (terrain == null || _serializer == null || _sessionId == 0 || _sessionSectorsX <= 0 || _sessionSectorsZ <= 0)
                    {
                        return;
                    }
                    var perf = new TerrainPerf(_fieldRequestedAt);
                    _fieldRequestedAt = 0;
                    perf.Phase("待ち(まとめ)");
                    long generation = _contentGeneration;
                    byte[] current = TerrainLiveCook.Snapshot(terrain, _serializer); // UI スレッド = この時点の一貫した中身
                    perf.Phase("スナップショット(UI)");
                    byte[]? baseline = _fieldBaseline;
                    if (baseline == null)
                    {
                        _fieldBaseline = current; // 基準が無い = 比べられない(次の変更から差分)
                        return;
                    }
                    string directory = Path.Combine(ZenEditor.Core.EditorPaths.IntermediateDir, "TerrainLive", terrain.AssetId.ToString());
                    int n = ++_diffCounter;
                    var started = System.Diagnostics.Stopwatch.StartNew();
                    double writeMs = 0.0;
                    TerrainLiveDiffResult result = await Task.Run(() =>
                    {
                        Directory.CreateDirectory(directory);
                        string oldPath = Path.Combine(directory, $"fields{n}.old.source.znasset");
                        string newPath = Path.Combine(directory, $"fields{n}.new.source.znasset");
                        try
                        {
                            long w0 = System.Diagnostics.Stopwatch.GetTimestamp();
                            File.WriteAllBytes(oldPath, baseline);
                            File.WriteAllBytes(newPath, current);
                            writeMs = TerrainPerf.Ms(w0, System.Diagnostics.Stopwatch.GetTimestamp());
                            return TerrainLiveDiff.Run(oldPath, newPath, fieldsOnly: true);
                        }
                        finally
                        {
                            try { File.Delete(oldPath); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                            try { File.Delete(newPath); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                        }
                    });
                    perf.Phase(FormattableString.Invariant($"書き出し {writeMs:0.0} + 評価と差分(DLL・裏)"));
                    if (!ReferenceEquals(_terrain, terrain) || !result.Success)
                    {
                        if (!result.Success)
                        {
                            RequestLiveCook("Field の追従(差分不可)");
                        }
                        return;
                    }
                    if (generation != _contentGeneration)
                    {
                        // 裏で計算している間に中身が進んだ = この結果は古い。表示へ写さず、基準も進めずにもう一周(最新の中身で取り直す)。
                        perf.Log(_log, "Field の追従(古い結果を捨てた)");
                        _fieldDiffQueued = true;
                        continue;
                    }
                    int sectorsX = _sessionSectorsX, sectorsZ = _sessionSectorsZ, nodes = 0;
                    foreach (TerrainLiveFieldUpdate field in result.Fields)
                    {
                        foreach ((int lod, int gx, int gz) in TerrainPaintBrush.AffectedNodes(field.TouchedSectors(sectorsX, sectorsZ), sectorsX, TerrainPaintBrush.LodCount))
                        {
                            byte[] node = TerrainPaintBrush.BuildNodeTexture(field.Field, field.Width, field.Height, lod, gx, gz);
                            _viewport.UploadTerrainWorldData(terrain.AssetId, (uint)field.Slot, (uint)lod, (uint)gx, (uint)gz, node);
                            nodes++;
                        }
                    }
                    _fieldBaseline = current;
                    perf.Phase("転送");
                    perf.Log(_log, "Field の追従", $"層 {result.Fields.Count} 枚・{nodes} ノード");
                    if (result.Fields.Count > 0)
                    {
                        _log.Log(LogLevel.Info, $"高さを参照する Field を追従させました(層 {result.Fields.Count} 枚 {nodes} ノード・{started.ElapsedMilliseconds} ms)", "TerrainEdit");
                    }
                }
                while (_fieldDiffQueued && _terrain != null);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"Field の追従に失敗しました(ライブ cook で反映します): {e.Message}", "TerrainEdit");
                RequestLiveCook("Field の追従(失敗)");
            }
            finally
            {
                _fieldDiffRunning = false;
            }
        }

        internal void NotifyTerrainChanged(TerrainAsset terrain, IReadOnlyList<TerrainSpline>? previousSplines = null,
            IReadOnlyList<TerrainPatch>? previousPatches = null)
        {
            // 生成物の「旧」: 片方だけ来たら、もう片方は変わっていない(今の中身がランタイムの表示)。
            bool generated = previousSplines != null || previousPatches != null;
            if (generated)
            {
                previousSplines ??= TerrainSpline.CloneList(terrain.Splines);
                previousPatches ??= TerrainPatch.CloneList(terrain.Patches);
            }
            if (_terrain == null)
            {
                AttachTerrain(terrain); // RefreshTarget が指紋の基準を「変更後」で取る
                if (!generated)
                {
                    RequestLiveCook("地形の変更");
                    return;
                }
                // ランタイムが表示しているのは変更前(= 保存済みの cook)の生成物。
                _liveSplines = new List<TerrainSpline>(previousSplines!);
                _livePatches = new List<TerrainPatch>(previousPatches!);
            }
            else if (!ReferenceEquals(_terrain, terrain))
            {
                _log.Log(LogLevel.Info, "別の地形を編集中のため、地形の変更は保存 → 再 cook で反映されます", "TerrainEdit");
                return;
            }
            else if (generated && _liveSplines == null)
            {
                _liveSplines = new List<TerrainSpline>(previousSplines!);
                _livePatches = new List<TerrainPatch>(previousPatches!);
            }
            else if (generated && _livePatches == null)
            {
                _livePatches = new List<TerrainPatch>(previousPatches!);
            }
            if (CheckLiveSignature())
            {
                return; // 全体ライブ cook が最新を焼く(完了時に _liveSplines を揃える)
            }
            if (generated)
            {
                RequestLiveDiff();
            }
        }

        /// <summary>
        /// 生成物スプラインの変更をセクタ差分で表示へ写す(§13.10)。全体ライブ cook が走行中 / 予約済みならそちらに任せる
        /// (完了時に最新の中身を焼く)。セッションが無ければ張らせて待つ(BeginSessionAsync が拾う)。
        /// </summary>
        private void RequestLiveDiff()
        {
            if (_terrain == null || _serializer == null)
            {
                return;
            }
            if (_liveCooking || _liveDirty)
            {
                RequestLiveCook("生成物の変更(全体ライブ cook の実行中)");
                return;
            }
            if (_liveSplines == null)
            {
                RequestLiveCook("生成物の変更(表示中の生成物が不明)");
                return;
            }
            _viewport.SetTerrainLiveSession(true);
            if (_sessionId == 0 || _sessionSectorsX <= 0 || _sessionSectorsZ <= 0 || _diffRunning)
            {
                _diffQueued = true;
                return;
            }
            _ = RunLiveDiffAsync();
        }

        /**
         * 「旧 = ランタイムが表示している生成物 / 新 = 今の中身」を cook と同じ合成コード(Zen-TerrainCookHost.dll)で合成して
         * 差を取り、高さが変わったセクタを TerrainEditBaseAdjustMsg、Road/Water 距離場の変わったノードを TerrainWorldDataUploadMsg
         * で表示へ写す。物理/CPU 高さは base 補正の読み戻し(ランタイム)が追従させる。同時に 1 つ、終わった後に変更があればもう 1 回。
         */
        private async Task RunLiveDiffAsync()
        {
            if (_diffRunning || _terrain == null || _serializer == null)
            {
                return;
            }
            _diffRunning = true;
            try
            {
                do
                {
                    _diffQueued = false;
                    TerrainAsset terrain = _terrain;
                    List<TerrainSpline>? previous = _liveSplines;
                    if (previous == null)
                    {
                        RequestLiveCook("生成物の変更(表示中の生成物が不明)");
                        return;
                    }
                    List<TerrainPatch> previousPatches = _livePatches ?? TerrainPatch.CloneList(terrain.Patches);
                    List<TerrainSpline> current = TerrainSpline.CloneList(terrain.Splines);
                    List<TerrainPatch> currentPatches = TerrainPatch.CloneList(terrain.Patches);
                    byte[] oldBytes = TerrainLiveDiff.Snapshot(terrain, previous, previousPatches, _serializer); // UI スレッド
                    byte[] newBytes = TerrainLiveDiff.Snapshot(terrain, null, null, _serializer);
                    string directory = Path.Combine(ZenEditor.Core.EditorPaths.IntermediateDir, "TerrainLive", terrain.AssetId.ToString());
                    int n = ++_diffCounter;
                    var started = System.Diagnostics.Stopwatch.StartNew();
                    TerrainLiveDiffResult result = await Task.Run(() =>
                    {
                        Directory.CreateDirectory(directory);
                        string oldPath = Path.Combine(directory, $"diff{n}.old.source.znasset");
                        string newPath = Path.Combine(directory, $"diff{n}.new.source.znasset");
                        try
                        {
                            File.WriteAllBytes(oldPath, oldBytes);
                            File.WriteAllBytes(newPath, newBytes);
                            return TerrainLiveDiff.Run(oldPath, newPath);
                        }
                        finally
                        {
                            try { File.Delete(oldPath); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                            try { File.Delete(newPath); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                        }
                    });
                    if (!ReferenceEquals(_terrain, terrain))
                    {
                        return;
                    }
                    foreach (string line in result.Log)
                    {
                        _log.Log(LogLevel.Debug, line, "LogCook");
                    }
                    if (!result.Success)
                    {
                        _log.Log(LogLevel.Info, $"生成物の変更はセクタ差分で出せないので全体ライブ cook します({(result.NeedsFullCook ? "寸法の変更" : "code " + result.ExitCode)})", "TerrainEdit");
                        _liveSplines = null;
                        _livePatches = null;
                        RequestLiveCook("生成物の変更(差分不可)");
                        return;
                    }
                    if (_sessionId == 0 || _sessionSectorsX <= 0 || _sessionSectorsZ <= 0)
                    {
                        _diffQueued = true; // セッションが閉じた(張り直しは物理高さから base を作るので、差分は次のセッションで当てる)
                        return;
                    }
                    int sectorsX = _sessionSectorsX, sectorsZ = _sessionSectorsZ;
                    foreach (TerrainLiveSectorOffsets sector in result.Sectors)
                    {
                        if (sector.SectorX < sectorsX && sector.SectorZ < sectorsZ)
                        {
                            _viewport.AdjustTerrainBase(_sessionId, (uint)sector.SectorX, (uint)sector.SectorZ, sector.Offsets);
                        }
                    }
                    int nodes = 0;
                    foreach (TerrainLiveFieldUpdate field in result.Fields)
                    {
                        List<int> touched = field.TouchedSectors(sectorsX, sectorsZ);
                        foreach ((int lod, int gx, int gz) in TerrainPaintBrush.AffectedNodes(touched, sectorsX, TerrainPaintBrush.LodCount))
                        {
                            byte[] node = TerrainPaintBrush.BuildNodeTexture(field.Field, field.Width, field.Height, lod, gx, gz);
                            _viewport.UploadTerrainWorldData(terrain.AssetId, (uint)field.Slot, (uint)lod, (uint)gx, (uint)gz, node);
                            nodes++;
                        }
                    }
                    _liveSplines = current;
                    _livePatches = currentPatches;
                    if (_fieldBaseline != null)
                    {
                        _fieldBaseline = newBytes; // 差分が Field も写した(生成物の変更で Field が変わる分)
                    }
                    _log.Log(LogLevel.Info,
                        $"地形の生成物(スプライン / ボリューム)の変更をセクタ差分で反映しました({result.Sectors.Count} セクタ・層 {result.Fields.Count} 枚 {nodes} ノード・{started.ElapsedMilliseconds} ms)",
                        "TerrainEdit");
                    LiveDiffApplied?.Invoke(result.Sectors.Count, result.Fields.Count);
                }
                while (_diffQueued && _terrain != null && _sessionId != 0);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"生成物のセクタ差分に失敗しました(全体ライブ cook で反映します): {e.Message}", "TerrainEdit");
                _liveSplines = null;
                _livePatches = null;
                RequestLiveCook("生成物の変更(差分失敗)");
            }
            finally
            {
                _diffRunning = false;
            }
        }

        /// <summary>テスト用: base 補正の範囲(セクタ数)を与える(実機では SessionBegan が与える)。</summary>
        internal void SetSessionSectors(int sectorsX, int sectorsZ)
        {
            _sessionSectorsX = sectorsX;
            _sessionSectorsZ = sectorsZ;
        }

        /** 層が表示に寄与している係数(m / 単位)。生成層(Splines/Patches)は差分を持たない(cook が生成)ので 0 扱い。 */
        private static float EffectiveScale(TerrainEditLayer layer)
        {
            if (layer.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches || !layer.Visible)
            {
                return 0.0f;
            }
            return layer.HeightAlpha * (layer.HeightUnit > 0.0f ? layer.HeightUnit : 0.01f);
        }

        /**
         * 表示中の係数が変わった層の寄与の差をランタイムの base へ送る(段階 3)。ツール状態(α/単位 → セッションの張り直し)より
         * **先に**呼ぶこと: ランタイムは補正の読み戻しを待ってから張り直すので、張り直し後の base = 物理高さ − 新 α·u·D0 が合う。
         */
        private void SyncLayerContributions()
        {
            if (_terrain == null)
            {
                return;
            }
            TerrainAsset terrain = _terrain;
            foreach (TerrainEditLayer layer in terrain.EditLayers)
            {
                float current = EffectiveScale(layer);
                if (!_appliedScale.TryGetValue(layer.Id, out float applied))
                {
                    _appliedScale[layer.Id] = current; // 新しい層(差分 0 / ランタイムが既に反映済みの侵食層)
                    continue;
                }
                if (applied == current)
                {
                    continue;
                }
                if (layer.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches)
                {
                    _appliedScale[layer.Id] = current;
                    continue;
                }
                if (_sessionId == 0 || _sessionSectorsX <= 0 || _sessionSectorsZ <= 0)
                {
                    continue; // セッション待ち(始まったら送る)
                }
                int index = terrain.EditLayers.IndexOf(layer);
                byte[] field = index < terrain.EditLayerHeightDeltas.Count ? terrain.EditLayerHeightDeltas[index]?.Load() ?? Array.Empty<byte>() : Array.Empty<byte>();
                int width = terrain.SourceWidth, height = terrain.SourceHeight;
                if (field.Length == width * height * 2 && width > 0 && height > 0)
                {
                    int sent = 0;
                    for (int sz = 0; sz < _sessionSectorsZ; sz++)
                    {
                        for (int sx = 0; sx < _sessionSectorsX; sx++)
                        {
                            float[] offsets = TerrainBaseAdjust.BuildSectorOffsetsFromField(field, width, height, sx, sz, current - applied);
                            if (!TerrainBaseAdjust.IsZero(offsets))
                            {
                                _viewport.AdjustTerrainBase(_sessionId, (uint)sx, (uint)sz, offsets);
                                sent++;
                            }
                        }
                    }
                    if (sent > 0)
                    {
                        _log.Log(LogLevel.Info, $"層 \"{layer.Name}\" の寄与の変化({sent} セクタ)を表示へ反映しました", "TerrainEdit");
                    }
                }
                _appliedScale[layer.Id] = current;
                if (TerrainLiveCook.HasVisibleGeneratedLayerAbove(terrain, terrain.EditLayers.IndexOf(layer)))
                {
                    RequestLiveCook("生成物レイヤーの下の表示 / 不透明度");
                }
            }
        }

        /**
         * 「足し算 / セクタ差分で出せない部分」の指紋を見て、変わっていればライブ cook を予約する(戻り値 true)。
         * 最初の 1 回は基準にするだけ(false)。
         */
        private bool CheckLiveSignature()
        {
            if (_terrain == null)
            {
                return false;
            }
            string signature = TerrainLiveCook.ComputeCookOnlySignature(_terrain);
            if (_liveSignature == null)
            {
                _liveSignature = signature; // ランタイムが今表示している状態(= 保存済みの cook か、直前のライブ cook)
                return false;
            }
            if (signature != _liveSignature)
            {
                _liveSignature = signature;
                RequestLiveCook("生成物 / 順序 / マテリアル / 地形の設定の変更");
                return true;
            }
            return false;
        }

        /** ライブ cook を予約する(待ち時間の間に続いた編集はまとめて 1 回)。 */
        internal void RequestLiveCook(string reason)
        {
            if (_terrain == null)
            {
                return;
            }
            LiveCookRequested?.Invoke(reason);
            if (_serializer == null)
            {
                return; // シリアライザ無し(テスト等)= 予約だけ観測
            }
            _log.Log(LogLevel.Debug, $"ライブ cook を予約: {reason}", "TerrainEdit");
            if (_liveRequestedAt == 0)
            {
                _liveRequestedAt = System.Diagnostics.Stopwatch.GetTimestamp();
                _liveRequestReason = reason;
            }
            _liveDirty = true;
            _liveGeneration++;
            if (_liveDebounceTimer == null)
            {
                _liveDebounceTimer = new DispatcherTimer { Interval = LiveCookDebounce };
                _liveDebounceTimer.Tick += (_, _) =>
                {
                    _liveDebounceTimer!.Stop();
                    _ = CookLiveAsync();
                };
            }
            _liveDebounceTimer.Stop();
            _liveDebounceTimer.Start();
        }

        /// <summary>テスト用: ライブ cook の予約(理由)を観測する。</summary>
        internal event Action<string>? LiveCookRequested;

        /**
         * 今の中身を保存せずに cook し、ランタイムへ差し替える(同時に 1 つ。終わった後に変更があれば続けてもう 1 回)。
         * 通常の cook 済みキャッシュには書かない(Intermediate/TerrainLive/&lt;guid&gt;/ の一時ファイル)= 保存済みの結果と混ざらない。
         * 保存すると通常の cook-on-resolve が保存済みの結果へ戻す(中身は同じ)。
         */
        private async Task CookLiveAsync()
        {
            if (_liveCooking || _terrain == null || _serializer == null)
            {
                return;
            }
            _liveCooking = true;
            try
            {
                while (_liveDirty && _terrain != null)
                {
                    _liveDirty = false;
                    TerrainAsset terrain = _terrain;
                    long generation = _liveGeneration;
                    var perf = new TerrainPerf(_liveRequestedAt);
                    perf.Phase("待ち(まとめ)");
                    byte[] snapshot = TerrainLiveCook.Snapshot(terrain, _serializer); // UI スレッド
                    perf.Phase("スナップショット(UI)");
                    List<TerrainSpline> splinesAtSnapshot = TerrainSpline.CloneList(terrain.Splines); // 焼き上がりが表示する生成物(§13.10)
                    List<TerrainPatch> patchesAtSnapshot = TerrainPatch.CloneList(terrain.Patches);
                    var scales = new Dictionary<Guid, float>();
                    foreach (TerrainEditLayer layer in terrain.EditLayers)
                    {
                        scales[layer.Id] = EffectiveScale(layer);
                    }
                    string directory = Path.Combine(ZenEditor.Core.EditorPaths.IntermediateDir, "TerrainLive", terrain.AssetId.ToString());
                    string output = Path.Combine(directory, $"live{++_liveCounter}.cooked.znasset");
                    var started = System.Diagnostics.Stopwatch.StartNew();
                    AssetCookResult result = await Task.Run(() => TerrainLiveCook.CookSnapshot(snapshot, directory, output,
                        line => _log.Log(LogLevel.Debug, line, "LogCook")));
                    perf.Phase("cook(裏)");
                    if (!ReferenceEquals(_terrain, terrain) || generation != _liveGeneration)
                    {
                        continue; // 待つ間に中身が進んだ / 地形が変わった(_liveDirty が立っていればもう一周)
                    }
                    if (!result.Success)
                    {
                        _log.Log(LogLevel.Warning, $"地形のライブ cook に失敗しました(保存 → 再 cook で反映されます): {string.Join("; ", result.Errors)}", "TerrainEdit");
                        return;
                    }
                    _liveSnapshotScales = scales;
                    _liveReloadPending = true;
                    _liveSplines = splinesAtSnapshot;
                    _livePatches = patchesAtSnapshot;
                    ResetFieldBaseline(snapshot); // 焼き上がりの Field = このスナップショットの評価
                    await _channel.SendSceneRegisterAssetPathAsync(terrain.AssetId, output);
                    perf.Phase("送信");
                    _liveReloadPerf = perf; // ランタイムが読み直して次のセッションを始めたら「反映」
                    _liveReloadReason = _liveRequestReason;
                    _liveRequestedAt = 0;
                    TerrainLiveCook.DeleteOldOutputs(directory, output);
                    _log.Log(LogLevel.Info, $"地形の変更を保存せずに反映しました(ライブ cook {started.ElapsedMilliseconds} ms)", "TerrainEdit");
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形のライブ cook に失敗しました: {e.Message}", "TerrainEdit");
            }
            finally
            {
                _liveCooking = false;
            }
        }

        private void OnAssetSaved(AssetId id)
        {
            if (_terrain == null || _terrain.AssetId != id)
            {
                return;
            }
            // 保存した中身 = 今の中身。通常の cook-on-resolve が読み直させる結果の係数 = 今の値。
            var scales = new Dictionary<Guid, float>();
            foreach (TerrainEditLayer layer in _terrain.EditLayers)
            {
                scales[layer.Id] = EffectiveScale(layer);
            }
            _liveSnapshotScales = scales;
            _liveReloadPending = true;
            _liveSignature = TerrainLiveCook.ComputeCookOnlySignature(_terrain);
            _liveSplines = TerrainSpline.CloneList(_terrain.Splines); // 保存済みの cook が表示する生成物
            _livePatches = TerrainPatch.CloneList(_terrain.Patches);
            ResetFieldBaseline();
            _liveDirty = false; // 予約中のライブ cook は不要(保存済みの cook が同じ中身を出す)
            _liveGeneration++;
            _liveDebounceTimer?.Stop();
        }

        /// <summary>
        /// Terrain パネルからの層の操作(段階 3)。どれもアセットを変えて Undo 1 段を積み、RefreshTarget(= 寄与の差の base 補正と
        /// 書き込み先の見直し)で表示へ追従させる。並べ替えは高さの加算に影響しない(生成層とマテリアル ID は ライブ cook /保存 → 再 cook で反映)。
        /// </summary>
        internal void ApplyLayerOp(AssetId id, TerrainLayerOp op, float value)
        {
            TerrainAsset? terrain = _terrain;
            TerrainEditLayer? layer = terrain != null ? TerrainBrushTargeting.FindLayer(terrain, id.ToGuid()) : null;
            if (terrain == null || layer == null)
            {
                return;
            }
            switch (op)
            {
                case TerrainLayerOp.ToggleVisible:
                    PushLayerChange(terrain, layer.Visible ? "Hide Terrain Layer" : "Show Terrain Layer",
                        layer.Visible, !layer.Visible, v => layer.Visible = v);
                    break;
                case TerrainLayerOp.ToggleLock:
                    PushLayerChange(terrain, layer.Locked ? "Unlock Terrain Layer" : "Lock Terrain Layer",
                        layer.Locked, !layer.Locked, v => layer.Locked = v);
                    break;
                case TerrainLayerOp.SetHeightAlpha:
                    float alpha = Math.Clamp(value, -1.0f, 1.0f);
                    if (alpha != layer.HeightAlpha)
                    {
                        PushLayerChange(terrain, "Terrain Layer Alpha", layer.HeightAlpha, alpha, v => layer.HeightAlpha = v);
                    }
                    break;
                case TerrainLayerOp.MoveUp:
                case TerrainLayerOp.MoveDown:
                    MoveLayer(terrain, layer, op == TerrainLayerOp.MoveUp ? +1 : -1); // 上 = 後に適用 = 添字 +1
                    break;
                case TerrainLayerOp.Delete:
                    DeleteLayer(terrain, layer);
                    break;
            }
        }

        /// <summary>
        /// 属性 / マテリアルのスタックの行の目 / 錠(§13.20。Undo 1 段)。表示の追従はライブ cook(指紋に入る)。
        /// 手描きの行の非表示 / ロックは塗るブラシの書き込み可否にも効く(RefreshTarget)。
        /// </summary>
        internal void ToggleStackRow(string key, TerrainStackToggle what)
        {
            TerrainAsset? terrain = _terrain;
            if (terrain == null)
            {
                return;
            }
            (Action Undo, Action Redo, string Label)? change = TerrainLayerStacks.Toggle(terrain, key, what);
            if (change == null)
            {
                return;
            }
            void Refresh()
            {
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            Refresh();
            (Action undo, Action redo, string label) = change.Value;
            _undo.Push(label, undo: () => { undo(); Refresh(); }, redo: () => { redo(); Refresh(); });
        }

        /// <summary>Field の行の追加 / 削除 / 並べ替え(TerrainFields.md §3。Undo 1 段・dirty・ライブ cook)。</summary>
        internal void ApplyFieldRowOp(TerrainFieldRowOp op, Guid fieldId, Guid rowId, string? source)
        {
            TerrainAsset? terrain = _terrain;
            if (terrain == null)
            {
                return;
            }
            (Action Undo, Action Redo, string Label)? change = op switch
            {
                TerrainFieldRowOp.AddPaint => Drop(TerrainLayerStacks.AddRow(terrain,
                    new TerrainFieldRow { FieldId = fieldId, Kind = TerrainFieldRowKind.Paint, Name = TerrainLayerStacks.DefaultPaintRowName })),
                TerrainFieldRowOp.AddReference => Drop(TerrainLayerStacks.AddRow(terrain, NewReferenceRow(fieldId, source ?? TerrainFieldSources.Slope))),
                TerrainFieldRowOp.Delete => TerrainLayerStacks.RemoveRow(terrain, rowId),
                TerrainFieldRowOp.MoveUp => TerrainLayerStacks.MoveRow(terrain, rowId, +1),
                TerrainFieldRowOp.MoveDown => TerrainLayerStacks.MoveRow(terrain, rowId, -1),
                _ => null,
            };
            if (change == null)
            {
                return;
            }
            void Refresh()
            {
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            Refresh();
            (Action undo, Action redo, string label) = change.Value;
            _undo.Push(label, undo: () => { undo(); Refresh(); }, redo: () => { redo(); Refresh(); });

            static (Action, Action, string) Drop((Action Undo, Action Redo, string Label, TerrainFieldRow Row) added) => (added.Undo, added.Redo, added.Label);
        }

        /// <summary>参照の行の既定(傾斜 30〜45° → 0〜1 / 高さ 0〜100 m → 0〜1)。</summary>
        internal static TerrainFieldRow NewReferenceRow(Guid fieldId, string source) => source == TerrainFieldSources.Height
            ? new TerrainFieldRow { FieldId = fieldId, Kind = TerrainFieldRowKind.Reference, Source = source, Name = "参照: 高さ", InMin = 0.0f, InMax = 100.0f }
            : new TerrainFieldRow { FieldId = fieldId, Kind = TerrainFieldRowKind.Reference, Source = TerrainFieldSources.Slope, Name = "参照: 傾斜", InMin = 30.0f, InMax = 45.0f };

        /// <summary>詳細パネルで Field の行の値が変わった(Undo は詳細パネルが積む)。dirty にしてライブ cook へ。</summary>
        private void OnFieldRowEdited(TerrainFieldRow row)
        {
            if (_terrain == null || !_terrain.FieldRows.Contains(row))
            {
                return;
            }
            MarkTerrainDirty(_terrain.AssetId);
            RefreshTarget();
        }

        private void PushLayerChange<T>(TerrainAsset terrain, string label, T before, T after, Action<T> set)
        {
            void Apply(T v)
            {
                set(v);
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            Apply(after);
            _undo.Push(label, undo: () => Apply(before), redo: () => Apply(after));
        }

        /**
         * 侵食ベイクを送る。結果の差分は Erosion レイヤーへ足すので、差分の単位 = そのレイヤーの 不透明度 × 高さの単位
         * (ランタイムは「侵食前 + 単位 × 丸めた差分」を表示・物理に書く = 保存 → 再 cook の結果と同じ値)。
         * レイヤーがまだ無ければ作られるときの既定(1 × 0.01 m)。非表示 / 不透明度 ≤ 0 のレイヤーには焼かない(結果が見えない)。
         */
        internal void BakeErosion(ZenEditor.Ipc.TerrainErosionBakeOptions options)
        {
            TerrainEditLayer? layer = _terrain?.EditLayers.Find(l => l.Kind == TerrainEditLayerKind.Procedural && l.Name == ErosionLayerName);
            float scale = layer != null ? EffectiveScale(layer) : 0.01f;
            if (scale <= 0.0f)
            {
                _log.Log(LogLevel.Warning, $"レイヤー \"{ErosionLayerName}\" が非表示か不透明度 0 以下なので侵食ベイクしません(表示して不透明度を正にしてください)", "TerrainEdit");
                return;
            }
            _viewport.BakeTerrainErosion(options with { HeightUnit = scale });
        }

        /** 詳細パネルで層の値が変わった(Undo は詳細パネルが積む)。dirty にして表示へ追従させる。 */
        private void OnLayerEditedInDetails(TerrainEditLayer layer)
        {
            if (_terrain == null || !_terrain.EditLayers.Contains(layer))
            {
                return;
            }
            MarkTerrainDirty(_terrain.AssetId);
            RefreshTarget();
        }

        /**
         * 層を消す(Undo 1 段)。表示に入っている寄与(_appliedScale·D)を先に base から引き、消した層を追跡から外す。
         * Undo = 同じ位置へ戻して寄与を足し直す。編集中の層を消したら書き込み先は既定(最初の描ける Paint 層)へ移る。
         */
        private void DeleteLayer(TerrainAsset terrain, TerrainEditLayer layer)
        {
            TerrainAsset.RemovedEditLayer? removed = null;
            void Remove()
            {
                int index = terrain.EditLayers.IndexOf(layer);
                if (index < 0)
                {
                    return;
                }
                float applied = _appliedScale.TryGetValue(layer.Id, out float a) ? a : EffectiveScale(layer);
                SendLayerContribution(terrain, index, -applied, layer.Name);
                _appliedScale.Remove(layer.Id);
                _deletedLayerIds.Add(layer.Id);
                removed = terrain.TakeEditLayer(index);
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            void Restore()
            {
                if (removed == null || terrain.EditLayers.Contains(layer))
                {
                    return;
                }
                terrain.InsertEditLayer(removed);
                _deletedLayerIds.Remove(layer.Id);
                float scale = EffectiveScale(layer);
                SendLayerContribution(terrain, terrain.EditLayers.IndexOf(layer), scale, layer.Name);
                _appliedScale[layer.Id] = scale;
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            Remove();
            if (removed == null)
            {
                return;
            }
            _undo.Push("Delete Terrain Layer", undo: Restore, redo: Remove);
            if (layer.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches)
            {
                _log.Log(LogLevel.Info, $"生成物のレイヤー \"{layer.Name}\" を消しました(自動で cook し直して反映します)", "TerrainEdit");
            }
        }

        /** 層 index の差分全体 × scale を base へ足す(scale = 係数の変化。0 やセッション無しなら何もしない)。 */
        private void SendLayerContribution(TerrainAsset terrain, int index, float scale, string name)
        {
            if (scale == 0.0f || index < 0 || _sessionId == 0 || _sessionSectorsX <= 0 || _sessionSectorsZ <= 0)
            {
                return;
            }
            byte[] field = index < terrain.EditLayerHeightDeltas.Count ? terrain.EditLayerHeightDeltas[index]?.Load() ?? Array.Empty<byte>() : Array.Empty<byte>();
            int width = terrain.SourceWidth, height = terrain.SourceHeight;
            if (width <= 0 || height <= 0 || field.Length != width * height * 2)
            {
                return;
            }
            int sent = 0;
            for (int sz = 0; sz < _sessionSectorsZ; sz++)
            {
                for (int sx = 0; sx < _sessionSectorsX; sx++)
                {
                    float[] offsets = TerrainBaseAdjust.BuildSectorOffsetsFromField(field, width, height, sx, sz, scale);
                    if (!TerrainBaseAdjust.IsZero(offsets))
                    {
                        _viewport.AdjustTerrainBase(_sessionId, (uint)sx, (uint)sz, offsets);
                        sent++;
                    }
                }
            }
            if (sent > 0)
            {
                _log.Log(LogLevel.Info, $"層 \"{name}\" の寄与の変化({sent} セクタ)を表示へ反映しました", "TerrainEdit");
            }
        }

        /** 層を合成順で 1 つ動かす(3 つの bulk 配列も同じ添字で動かす)。 */
        private void MoveLayer(TerrainAsset terrain, TerrainEditLayer layer, int direction)
        {
            int from = terrain.EditLayers.IndexOf(layer);
            MoveLayerTo(terrain, layer, from + direction);
        }

        /// <summary>行のドラッグ: 層を EditLayers の添字 index へ動かす(Undo 1 段)。</summary>
        internal void MoveLayerTo(AssetId id, int index)
        {
            TerrainAsset? terrain = _terrain;
            TerrainEditLayer? layer = terrain != null ? TerrainBrushTargeting.FindLayer(terrain, id.ToGuid()) : null;
            if (terrain != null && layer != null)
            {
                MoveLayerTo(terrain, layer, index);
            }
        }

        /**
         * 層と同じ添字の 3 つの bulk を from → to へ動かす(間の層は 1 つずつずれる)。高さは加算なので表示は変わらない
         * (生成物・マテリアル ID の結果はライブ cook が拾う = 指紋に順序が入っている)。
         */
        private void MoveLayerTo(TerrainAsset terrain, TerrainEditLayer layer, int to)
        {
            int from = terrain.EditLayers.IndexOf(layer);
            if (from < 0 || to < 0 || to >= terrain.EditLayers.Count || to == from)
            {
                return;
            }
            void Move(int a, int b)
            {
                terrain.EnsureEditLayerBulkSlots(); // 短い bulk 配列のまま動かすと層と添字がずれる
                MoveItem(terrain.EditLayers, a, b);
                MoveItem(terrain.EditLayerHeightDeltas, a, b);
                MoveItem(terrain.EditLayerMaterialIds, a, b);
                MoveItem(terrain.EditLayerMaterialWeights, a, b);
                MarkTerrainDirty(terrain.AssetId);
                RefreshTarget();
            }
            Move(from, to);
            _undo.Push("Reorder Terrain Layer", undo: () => Move(to, from), redo: () => Move(from, to));
            _log.Log(LogLevel.Info, "層の並べ替え: 高さは加算なので即時。生成物とマテリアル ID の結果は自動で cook し直して反映します", "TerrainEdit");
        }

        private static void MoveItem<T>(List<T> list, int from, int to)
        {
            T item = list[from];
            list.RemoveAt(from);
            list.Insert(to, item);
        }

        /// <summary>層の名前を変える(Undo 1 段)。空は受けない。</summary>
        internal void RenameLayer(AssetId id, string name)
        {
            TerrainAsset? terrain = _terrain;
            TerrainEditLayer? layer = terrain != null ? TerrainBrushTargeting.FindLayer(terrain, id.ToGuid()) : null;
            name = name.Trim();
            if (terrain == null || layer == null || name.Length == 0 || name == layer.Name)
            {
                return;
            }
            PushLayerChange(terrain, "Rename Terrain Layer", layer.Name, name, v => layer.Name = v);
        }

        /// <summary>
        /// セッションの層(<paramref name="layerId"/>。現在の選択ではない)の既存差分をフットプリントの全セクタぶん initial で送る
        /// (cooked は含み済み → ランタイムが base を戻して二重適用を防ぐ)。層なしのセッションは送らない。
        /// </summary>
        private void SendInitialDeltas(TerrainAsset terrain, uint sessionId, AssetId layerId, int sectorsX, int sectorsZ)
        {
            if (!layerId.IsValid)
            {
                return;
            }
            try
            {
                int width = terrain.SourceWidth, height = terrain.SourceHeight;
                if (width <= 0 || height <= 0 || sectorsX <= 0 || sectorsZ <= 0)
                {
                    return;
                }
                TerrainEditLayer? target = TerrainBrushTargeting.FindLayer(terrain, layerId.ToGuid());
                if (target == null)
                {
                    _log.Log(LogLevel.Warning, $"編集セッションの層 {layerId} が地形に見つからないので既存差分を送りません", "TerrainEdit");
                    return;
                }
                int layer = terrain.EditLayers.IndexOf(target);
                byte[]? field = layer < terrain.EditLayerHeightDeltas.Count ? terrain.EditLayerHeightDeltas[layer]?.Load() : null;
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
                        _viewport.UploadTerrainDelta(sessionId, layerId, (uint)sx, (uint)sz, sector, initial: true);
                    }
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形編集セッションへの既存差分の送信に失敗しました: {e.Message}", "TerrainEdit");
            }
        }

        /// <summary>
        /// 書き込み先を見直してブラシ状態(LayerId/CanWrite/HeightAlpha/HeightUnit)と表示へ写す。選択中の Paint 層は
        /// 書けなくなっても保つ(理由を表示)。値が変わったときだけランタイムへ送られる(= セッションの張り直し)。
        /// </summary>
        internal void RefreshTarget()
        {
            if (_terrain == null)
            {
                _viewport.SetTerrainBrushTarget(new ViewportService.TerrainBrushTargetInfo("地形なし", false, false));
                return;
            }
            SyncLayerContributions(); // ツール状態(α → 張り直し)より先に寄与の差を送る
            ViewportService.TerrainBrushState brush = _viewport.TerrainBrush;
            TerrainBrushTarget target = TerrainBrushTargeting.Resolve(_terrain, brush.LayerId.ToGuid());
            TerrainEditLayer? layer = target.Layer;
            _viewport.SetTerrainBrush(brush with
            {
                LayerId = layer != null ? AssetId.FromGuid(layer.Id) : AssetId.Empty,
                CanWrite = target.CanWrite,
                HeightAlpha = layer?.HeightAlpha ?? 1.0f,
                HeightUnit = layer != null && layer.HeightUnit > 0.0f ? layer.HeightUnit : 0.01f,
            });
            PublishLayers(target);
            CheckLiveSignature();
            if (brush.Target == FoliageBrushContribution.Target)
            {
                return; // 植生ブラシ(§13.9)の書けるか/表示は FoliageBrushContribution が持つ
            }
            if (brush.Target != 0)
            {
                // Field の手描き(TerrainFields.md §3.3): 編集層に束縛しない。書き込み先 = その Field の一番上の手描きの行(無ければ塗り始めに作る)。
                // 書ける = ハイトマップがある かつ 手描きの行が表示中・ロックなし(bulk は塗るときに確保)。
                bool hasHeightmap = _terrain.SourceWidth > 0 && _terrain.SourceHeight > 0;
                TerrainAttribute? paintAttribute = TerrainAttributes.Current.AttributeOfSlot(brush.Target - 1);
                TerrainBrushBlockReason blocked = paintAttribute != null ? TerrainLayerStacks.PaintBlockReason(_terrain, paintAttribute.Id) : TerrainBrushBlockReason.None;
                bool paintable = hasHeightmap && blocked == TerrainBrushBlockReason.None;
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { CanWrite = paintable });
                string paintName = $"塗る: {TerrainAsset.WorldDataPaintName(brush.Target - 1)}" + (paintAttribute != null ? $" ({paintAttribute.Kind})" : string.Empty);
                string paintText = !hasHeightmap ? "塗る: 地形にハイトマップがありません"
                    : blocked != TerrainBrushBlockReason.None ? $"{paintName}(手描きが{TerrainLayerStacks.DescribePaintBlock(blocked)}・塗れません)"
                    : paintName;
                _viewport.SetTerrainBrushTarget(new ViewportService.TerrainBrushTargetInfo(paintText, paintable, false));
                if (paintText != _lastTargetText)
                {
                    _lastTargetText = paintText;
                    _log.Log(LogLevel.Info, $"地形ブラシ: {paintText}", "TerrainEdit");
                }
                return;
            }
            string text = TerrainBrushTargeting.Describe(target);
            _viewport.SetTerrainBrushTarget(new ViewportService.TerrainBrushTargetInfo(
                text, target.CanWrite, target.Reason == TerrainBrushBlockReason.NoPaintLayer));
            if (text != _lastTargetText)
            {
                _lastTargetText = text;
                _log.Log(LogLevel.Info, $"地形ブラシ: {text}", "TerrainEdit");
            }
        }

        /** Terrain パネルへ層の一覧を写す(上から合成順 = EditLayers の順)。 */
        private void PublishLayers(TerrainBrushTarget target)
        {
            if (_toolState == null || _terrain == null)
            {
                return;
            }
            // 行の並び = 上ほど後に適用(EditLayers は下から上)= 逆順に出す。
            var rows = new List<TerrainLayerInfo>(_terrain.EditLayers.Count);
            for (int index = _terrain.EditLayers.Count - 1; index >= 0; index--)
            {
                TerrainEditLayer layer = _terrain.EditLayers[index];
                bool paint = layer.Kind == TerrainEditLayerKind.Paint;
                string status = !paint ? "生成物(手描き不可)"
                    : TerrainBrushTargeting.Check(layer) switch
                    {
                        TerrainBrushBlockReason.None => string.Empty,
                        TerrainBrushBlockReason.Locked => "ロック中",
                        TerrainBrushBlockReason.Hidden => "非表示",
                        TerrainBrushBlockReason.ZeroHeightAlpha => "不透明度 0",
                        _ => "描けない",
                    };
                rows.Add(new TerrainLayerInfo(AssetId.FromGuid(layer.Id), layer.Name, layer.Kind, layer.Visible, layer.Locked,
                    layer.HeightAlpha, target.Layer == layer, true, status)); // どの層も選べる(描けなければ理由を出す)
            }
            string name = _registry != null && _registry.TryGetAsset(_terrain.AssetId, out AssetRecord record)
                ? System.IO.Path.GetFileNameWithoutExtension(record.Path)
                : _terrain.AssetId.ToString();
            _toolState.Publish(name, rows, target.Layer, TerrainAttributeChoices.DisplayNames(TerrainAttributes.Current));
            // 属性 / マテリアルのスタック(§13.20)。高さのレイヤー一覧と同じ見せ方。
            List<TerrainAttribute> attributes = TerrainAttributeChoices.Choices(TerrainAttributes.Current);
            var attributeStacks = new List<IReadOnlyList<TerrainStackRow>>(attributes.Count);
            foreach (TerrainAttribute attribute in attributes)
            {
                attributeStacks.Add(TerrainLayerStacks.BuildAttributeStack(_terrain, attribute));
            }
            _toolState.PublishStacks(attributeStacks, TerrainLayerStacks.BuildMaterialStack(_terrain));
        }

        /// <summary>「Paint 層を追加」: 地形に Paint 層を足して書き込み先に選ぶ(保存で確定)。</summary>
        private void AddPaintLayer()
        {
            if (_terrain == null)
            {
                _log.Log(LogLevel.Warning, "地形ブラシの対象の地形がまだありません(ブラシを有効にしてビューポートに地形を表示してください)", "TerrainEdit");
                return;
            }
            TerrainAsset terrain = _terrain;
            TerrainEditLayer? layer = terrain.AddPaintLayer(TerrainBrushTargeting.UniqueLayerName(terrain, SculptLayerName));
            if (layer == null)
            {
                return;
            }
            AssetId previousTarget = _viewport.TerrainBrush.LayerId;
            TerrainAsset.RemovedEditLayer added = new(terrain.EditLayers.Count - 1, layer, null, null, null);
            void Select(AssetId id)
            {
                MarkTerrainDirty(terrain.AssetId);
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { LayerId = id });
                RefreshTarget();
            }
            Select(AssetId.FromGuid(layer.Id));
            // Undo = 追加した層を外して元の書き込み先へ(追加直後の層は差分が空 = 表示の補正は要らない。
            // 描いた後の Undo は先にストロークの Undo が走るので、ここに来る時点で差分は空に戻っている)。
            _undo.Push("Add Terrain Paint Layer",
                undo: () =>
                {
                    int index = terrain.EditLayers.IndexOf(layer);
                    if (index >= 0)
                    {
                        added = terrain.TakeEditLayer(index) ?? added;
                        _appliedScale.Remove(layer.Id);
                    }
                    Select(previousTarget);
                },
                redo: () =>
                {
                    if (!terrain.EditLayers.Contains(layer))
                    {
                        terrain.InsertEditLayer(added);
                    }
                    Select(AssetId.FromGuid(layer.Id));
                });
            _log.Log(LogLevel.Info, $"地形に Paint 層 \"{layer.Name}\" を追加して書き込み先にしました", "TerrainEdit");
        }

        /// <summary>
        /// 地形ブラシのコマンド(ツールバーと同じ操作を CLI `zen command invoke` / キーマップからも叩ける。
        /// 段階 2 の Tool Settings パネルもこれを使う)。
        /// </summary>
        private void RegisterCommands()
        {
            if (_commands == null)
            {
                return;
            }
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.ToggleBrush",
                Title = "Toggle Terrain Brush",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ => _viewport.SetTerrainBrushEnabled(!_viewport.TerrainBrush.Enabled),
            });
            // 塗る(WorldData ペイント。§13.5)。引数なし = 属性 0(Density)。パネルの ComboBox で属性を変えられる。
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.PaintTool",
                Title = "Terrain Paint Tool (WorldData)",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ =>
                {
                    byte target = _viewport.TerrainBrush.Target != 0 ? _viewport.TerrainBrush.Target : (byte)1;
                    _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Target = target });
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.FoliageTool",
                Title = "Terrain Foliage Brush",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ => _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Target = FoliageBrushContribution.Target }),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.NextPaintAttribute",
                Title = "Terrain Paint Tool: Next Attribute",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ =>
                {
                    // 属性表(§13.11)の並びで次へ(Vector2 は 2 スロットでも 1 つ)。
                    int index = TerrainAttributeChoices.IndexOfSlot(TerrainAttributes.Current, _viewport.TerrainBrush.Target - 1);
                    int slot = TerrainAttributeChoices.SlotOfIndex(TerrainAttributes.Current, index + 1);
                    _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Target = (byte)(slot + 1) });
                },
            });
            // [ / ](ビューポート内はランタイムが転送)= 半径を 1 段(×1.25)小さく / 大きく。
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.BrushRadiusDown",
                Title = "Terrain Brush Radius Down",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ => ScaleBrushRadius(1.0f / RadiusStep),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.BrushRadiusUp",
                Title = "Terrain Brush Radius Up",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = _ => ScaleBrushRadius(RadiusStep),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.AddPaintLayer",
                Title = "Add Terrain Paint Layer",
                Category = "Terrain",
                ExternallyInvocable = true,
                CanExecute = _ => _terrain != null,
                Execute = _ => AddPaintLayer(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.DeleteTargetLayer",
                Title = "Delete Terrain Brush Target Layer",
                Category = "Terrain",
                ExternallyInvocable = true,
                CanExecute = _ => _terrain != null,
                Execute = _ => ApplyLayerOp(_viewport.TerrainBrush.LayerId, TerrainLayerOp.Delete, 0.0f),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.SelectNextPaintLayer",
                Title = "Select Next Terrain Paint Layer",
                Category = "Terrain",
                ExternallyInvocable = true,
                CanExecute = _ => _terrain != null,
                Execute = _ => SelectNextPaintLayer(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Terrain.ToggleTargetLayerLock",
                Title = "Toggle Lock of Terrain Brush Target Layer",
                Category = "Terrain",
                ExternallyInvocable = true,
                CanExecute = _ => _terrain != null,
                Execute = _ => ToggleTargetLayerLock(),
            });
        }

        private const float RadiusStep = 1.25f;

        /** ブラシ半径を倍率で変える(0.25..256 m に丸める)。 */
        internal void ScaleBrushRadius(float factor)
        {
            ViewportService.TerrainBrushState brush = _viewport.TerrainBrush;
            _viewport.SetTerrainBrush(brush with { Radius = Math.Clamp(brush.Radius * factor, 0.25f, 256.0f) });
        }

        /// <summary>書き込み先を次の Paint 層へ(書けない層も選べる = 理由を表示する)。</summary>
        internal void SelectNextPaintLayer()
        {
            if (_terrain == null)
            {
                return;
            }
            List<TerrainEditLayer> paint = _terrain.EditLayers.Where(l => l.Kind == TerrainEditLayerKind.Paint).ToList();
            if (paint.Count == 0)
            {
                RefreshTarget();
                return;
            }
            TerrainEditLayer? current = TerrainBrushTargeting.FindLayer(_terrain, _viewport.TerrainBrush.LayerId.ToGuid());
            int index = current != null ? paint.IndexOf(current) : -1;
            TerrainEditLayer next = paint[(index + 1) % paint.Count];
            _viewport.SetTerrainBrush(_viewport.TerrainBrush with { LayerId = AssetId.FromGuid(next.Id) });
            RefreshTarget();
        }

        /// <summary>書き込み先の層のロックを切り替える(Undo 1 段)。</summary>
        private void ToggleTargetLayerLock()
        {
            ApplyLayerOp(_viewport.TerrainBrush.LayerId, TerrainLayerOp.ToggleLock, 0.0f);
        }

        /** ブラシ有効中だけ書き込み先を定期的に見直す(詳細パネルでのロック/可視/alpha の変更を拾う)。 */
        private void UpdateTargetRefreshTimer()
        {
            bool enabled = _viewport.TerrainBrush.Enabled;
            if (enabled && _targetRefreshTimer == null)
            {
                _targetRefreshTimer = new DispatcherTimer { Interval = TargetRefreshInterval };
                _targetRefreshTimer.Tick += (_, _) => RefreshTarget();
            }
            if (_targetRefreshTimer == null)
            {
                return;
            }
            if (enabled && !_targetRefreshTimer.IsEnabled)
            {
                _targetRefreshTimer.Start();
            }
            else if (!enabled && _targetRefreshTimer.IsEnabled)
            {
                _targetRefreshTimer.Stop();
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
