using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.AssetTools;
using ZenEditor.Controls.Tracks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Sequence;
using ZenEditor.SequenceEditor.Document;

namespace ZenEditor.SequenceEditor.ViewModels
{
    /// <summary>行コンテキストメニューの 1 項目(ネスト可)。ビューが ContextMenu へ写す。</summary>
    public sealed class RowMenuItem
    {
        public RowMenuItem(string header, Action? action = null, IReadOnlyList<RowMenuItem>? children = null, bool isSeparator = false)
        {
            Header = header;
            Action = action;
            Children = children ?? Array.Empty<RowMenuItem>();
            IsSeparator = isSeparator;
        }

        public static readonly RowMenuItem Separator = new(string.Empty, isSeparator: true);

        public string Header { get; }
        public Action? Action { get; }
        public IReadOnlyList<RowMenuItem> Children { get; }
        public bool IsSeparator { get; }
    }

    /// <summary>Property トラックの候補(コンポーネント × フィールド)。<see cref="IsKeyable"/> = ZNPROPERTY(Keyable) 付き。</summary>
    public readonly record struct PropertyCandidate(string ComponentType, string Field, SequenceValueKind Kind, bool IsKeyable = false);

    /// <summary>
    /// Sequence エディタタブ 1 枚ぶんの VM。
    /// <list type="bullet">
    ///   <item>編集の実体は <see cref="Document"/>(UI 非依存)。ここは Undo 登録・dirty・保存・再生ヘッドの時計・
    ///   行メニュー(トラック追加/削除)・選択区間の付随情報(カメラ/クリップ)を受け持つ。</item>
    ///   <item>再生は**エディタ内の時計**で再生ヘッドを進めるだけ(実機プレビューは評価器実装後に IPC で結線。§2-10)。</item>
    ///   <item>Undo は窓ローカル(<see cref="Undo"/>)。1 ジェスチャ = 1 件(Document の EditCommitted)。</item>
    /// </list>
    /// </summary>
    public sealed partial class SequenceEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument, ISequenceValueContext
    {
        private readonly IAssetManager _assets;
        private readonly ISceneService? _scene;
        private readonly ISelectionService? _selection;
        private readonly EntityFactory? _entities;
        private readonly ILogService? _log;
        private readonly DispatcherTimer _clock;
        private DateTime _lastTick;
        private double _tickResidue;
        private bool _applyingUndo;
        private bool _syncingSelection;

        public SequenceEditorViewModel(
            IAssetManager assets, IAssetRegistry registry, IAssetTypeRegistry types,
            ISceneService? scene = null, ISelectionService? selection = null, EntityFactory? entities = null,
            IThumbnailService? thumbnails = null, ILogService? log = null)
        {
            _assets = assets;
            Registry = registry;
            Types = types;
            Thumbnails = thumbnails;
            _scene = scene;
            _selection = selection;
            _entities = entities;
            _log = log;
            _clock = new DispatcherTimer(TimeSpan.FromMilliseconds(16), DispatcherPriority.Render, OnClock) { IsEnabled = false };
            _assets.DirtyChanged += OnDirtyChanged;
            // スキーマ(C# スクリプト型のオーバーレイ)が更新されたら照合をやり直す。
            if (_entities != null) { _entities.Registry.OverlayApplied += OnSchemaChanged; }
            // オートキー: レベル編集(Details / ギズモ / Undo 以外)を拾う。
            if (_scene != null) { _scene.Edited += OnSceneEdited; }
        }

        private void OnSceneEdited(SceneChangeBatch batch)
        {
            if (!AutoKey || batch.Inverted || Document == null) { return; }
            foreach (ISceneChange change in batch.Changes)
            {
                if (change is SetComponentValuesChange set)
                {
                    Document.AutoKeyFromLevel(set.Entity.Value, set.Component.Type.Name);
                }
            }
        }

        private void OnSchemaChanged() => Dispatcher.UIThread.Post(() => Document?.Rebuild());

        public IAssetRegistry Registry { get; }
        public IAssetTypeRegistry Types { get; }
        public IThumbnailService? Thumbnails { get; }
        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        [ObservableProperty]
        public partial SequenceDocument? Document { get; set; }

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        [ObservableProperty]
        public partial long Playhead { get; set; }

        [ObservableProperty]
        public partial bool IsPlaying { get; set; }

        [ObservableProperty]
        public partial bool IsLooping { get; set; } = true;

        /// <summary>フレームスナップ(OFF = 実数 tick のまま。キーは整数 tick に丸めるので実質 1 tick 単位)。</summary>
        [ObservableProperty]
        public partial bool IsSnapEnabled { get; set; } = true;

        /// <summary>オートキー: レベル側(Details / ギズモ)で値を変えると、バインドされたトラックに再生ヘッド位置のキーが入る。</summary>
        [ObservableProperty]
        public partial bool AutoKey { get; set; }

        /// <summary>再生範囲(ワークエリア)。TransportBar の範囲と Document の内容区間に写す。</summary>
        [ObservableProperty]
        public partial long PlaybackStartTicks { get; set; }

        [ObservableProperty]
        public partial long PlaybackEndTicks { get; set; } = 100;

        /// <summary>ルーラの目印。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<long> MarkedTicks { get; set; } = Array.Empty<long>();

        partial void OnIsSnapEnabledChanged(bool value)
        {
            if (Document != null) { Document.Time.SnapMode = value ? ZenEditor.Controls.Timeline.TimeSnapMode.Tick : ZenEditor.Controls.Timeline.TimeSnapMode.None; }
        }

        /// <summary>シーケンス長(tick)。編集は Document.SetDuration(Undo 可)。</summary>
        [ObservableProperty]
        public partial double DurationTicks { get; set; }

        /// <summary>選択中のアニメ区間のクリップ(単一選択のときだけ有効。変更で差し替え)。</summary>
        [ObservableProperty]
        public partial AssetId SelectedClip { get; set; }

        [ObservableProperty]
        public partial bool HasSelectedAnimSection { get; set; }

        [ObservableProperty]
        public partial bool HasSelectedCameraCut { get; set; }

        /// <summary>選択中のカメラカットのカメラ(バインディング)。</summary>
        [ObservableProperty]
        public partial SequenceBinding? SelectedCutCamera { get; set; }

        /// <summary>現在時刻の大きな表示("0045 / 120")。</summary>
        public string CurrentTimeText => Document == null ? string.Empty : $"{Playhead:0000} / {Document.Asset.Duration}";

        /// <summary>カーブ枠を常時出す(OFF = カーブ行にフォーカスがある間だけ)。</summary>
        [ObservableProperty]
        public partial bool CurvesPinned { get; set; }

        [ObservableProperty]
        public partial bool HasFocusedCurves { get; set; }

        public bool IsCurvePaneVisible => CurvesPinned || HasFocusedCurves;

        partial void OnCurvesPinnedChanged(bool value) => OnPropertyChanged(nameof(IsCurvePaneVisible));
        partial void OnHasFocusedCurvesChanged(bool value) => OnPropertyChanged(nameof(IsCurvePaneVisible));

        public IReadOnlyList<SequenceBinding> Bindings => (IReadOnlyList<SequenceBinding>?)Document?.Asset.Bindings ?? Array.Empty<SequenceBinding>();

        public string RateText => Document == null ? string.Empty : $"{Document.Rate.Numerator}/{Document.Rate.Denominator} fps";

        public AssetId AssetId { get; private set; }

        // ===== タブ契約 =====
        public string TabTitle => string.IsNullOrEmpty(AssetTitle) ? "Sequence" : AssetTitle;
        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));
        public Action? CloseWindow { get; private set; }
        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        public void Detach()
        {
            _clock.Stop();
            _assets.DirtyChanged -= OnDirtyChanged;
            if (_entities != null) { _entities.Registry.OverlayApplied -= OnSchemaChanged; }
            if (_scene != null) { _scene.Edited -= OnSceneEdited; }
            if (Document != null) { Document.EditCommitted -= OnEditCommitted; }
        }

        /// <summary>編集対象を結ぶ(Provider がロード済みで渡す)。</summary>
        public void SetAsset(SequenceAsset asset, AssetId assetId, string virtualPath)
        {
            AssetId = assetId;
            OnPropertyChanged(nameof(AssetId));
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? assetId.ToString() : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && _assets.IsDirty(assetId);
            if (Document != null) { Document.EditCommitted -= OnEditCommitted; }
            var doc = new SequenceDocument(asset);
            doc.EditCommitted += OnEditCommitted;
            doc.Rebuilt += OnRebuilt;
            doc.Tracks.SelectionChanged += OnTrackSelectionChanged;
            doc.Tracks.RowSelectionChanged += () => HasFocusedCurves = doc.Curves.Tracks.Count > 0;
            doc.ValueContext = this;
            doc.Schema = _entities?.Registry;
            doc.RenamesResolved += MarkDirty;
            doc.Playhead = Playhead;
            doc.Time.SnapMode = IsSnapEnabled ? ZenEditor.Controls.Timeline.TimeSnapMode.Tick : ZenEditor.Controls.Timeline.TimeSnapMode.None;
            doc.Rebuild(); // スキーマ照合と現在値を反映(ctor の Rebuild は Schema/ValueContext 設定前)
            Document = doc;
            DurationTicks = asset.Duration;
            (PlaybackStartTicks, PlaybackEndTicks) = asset.EffectivePlaybackRange;
            MarkedTicks = doc.MarkedTicks;
            OnPropertyChanged(nameof(Bindings));
            OnPropertyChanged(nameof(RateText));
            OnPropertyChanged(nameof(CurrentTimeText));
        }

        /// <summary>ルーラで括弧がドラッグされた(内容区間 = 再生範囲)。</summary>
        public void OnPlaybackRangeEdited()
        {
            if (Document == null || Document.Time.ContentStart is not long s || Document.Time.ContentEnd is not long e) { return; }
            Document.SetPlaybackRange(s, e);
        }

        [RelayCommand]
        private void ToggleMark() => Document?.ToggleMark(Playhead);

        /// <summary>見出し列のドラッグ並べ替え(バインディング行のみ適用)。</summary>
        public void MoveRow(TrackRow row, int newIndex)
        {
            if (Document == null || row.Tag is not BindingRowTag { Binding: { } b }) { return; }
            // 先頭の Camera Cuts / シーケンス Events 行のぶん、行添字とバインディング添字がずれる。
            int fixedRows = Document.Tracks.Rows.TakeWhile(r => r.Tag is not BindingRowTag).Count();
            Document.MoveBinding(b, Math.Max(0, newIndex - fixedRows));
        }

        public void RenameBinding(TrackRow row, string name)
        {
            if (Document == null || row.Tag is not BindingRowTag { Binding: { } b } || string.IsNullOrWhiteSpace(name)) { return; }
            Document.RenameBinding(b, name.Trim());
        }

        /// <summary>選択中のエンティティ(1 つ)へバインディングを付け直す。</summary>
        public bool RebindToSelection(SequenceBinding binding)
        {
            Entity? entity = _selection?.Selection.OfType<Entity>().FirstOrDefault();
            if (Document == null || entity == null) { return false; }
            Document.RebindToEntity(binding, entity.Id.Value, entity.Name);
            return true;
        }

        // ===== Undo / dirty / 保存 =====

        private void OnEditCommitted(SequenceEdit edit)
        {
            if (_applyingUndo || Document == null) { return; }
            SequenceDocument doc = Document;
            Undo.Push(edit.Label,
                undo: () => { _applyingUndo = true; try { doc.Restore(edit.Before); } finally { _applyingUndo = false; } },
                redo: () => { _applyingUndo = true; try { doc.Restore(edit.After); } finally { _applyingUndo = false; } });
            MarkDirty();
        }

        private void MarkDirty()
        {
            if (AssetId.IsValid) { _assets.MarkDirty(AssetId); }
            IsDirty = true;
        }

        private void OnRebuilt()
        {
            if (Document == null) { return; }
            DurationTicks = Document.Asset.Duration;
            (PlaybackStartTicks, PlaybackEndTicks) = Document.Asset.EffectivePlaybackRange;
            MarkedTicks = Document.MarkedTicks;
            OnPropertyChanged(nameof(Bindings));
            OnPropertyChanged(nameof(RateText));
            OnPropertyChanged(nameof(CurrentTimeText));
            HasFocusedCurves = Document.Curves.Tracks.Count > 0;
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id != AssetId) { return; }
            Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (Document == null || !AssetId.IsValid) { return; }
            Document.Capture();
            await _assets.SaveAsync(Document.Asset);
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();

        partial void OnPlayheadChanged(long value)
        {
            if (Document != null) { Document.Playhead = value; }
            OnPropertyChanged(nameof(CurrentTimeText));
        }

        partial void OnDurationTicksChanged(double value)
        {
            if (Document == null || _applyingUndo) { return; }
            long ticks = (long)Math.Round(value);
            if (ticks > 0 && ticks != Document.Asset.Duration) { Document.SetDuration(ticks); }
        }

        // ===== 再生ヘッドの時計(エディタ内) =====

        partial void OnIsPlayingChanged(bool value)
        {
            if (value)
            {
                _lastTick = DateTime.UtcNow;
                _tickResidue = 0;
                _clock.Start();
            }
            else
            {
                _clock.Stop();
            }
        }

        private void OnClock(object? sender, EventArgs e)
        {
            if (Document == null) { IsPlaying = false; return; }
            DateTime now = DateTime.UtcNow;
            double seconds = (now - _lastTick).TotalSeconds;
            _lastTick = now;
            _tickResidue += Document.Rate.SecondsToTicks(seconds);
            long whole = (long)Math.Floor(_tickResidue);
            if (whole == 0) { return; }
            _tickResidue -= whole;
            long duration = Math.Max(1, Document.Asset.Duration);
            long next = Playhead + whole;
            if (next >= duration)
            {
                if (IsLooping) { next %= duration; }
                else { next = duration; IsPlaying = false; }
            }
            Playhead = next;
        }

        // ===== バインディング / トラック =====

        /// <summary>アウトライナ等で選択中のエンティティを Possessable として追加する。選択が無ければ空のバインディング。</summary>
        [RelayCommand]
        private void AddBindingFromSelection()
        {
            if (Document == null) { return; }
            List<Entity> entities = _selection?.Selection.OfType<Entity>().ToList() ?? new List<Entity>();
            if (entities.Count == 0)
            {
                Document.AddPossessable($"Binding {Document.Asset.Bindings.Count + 1}", Guid.Empty, 0);
                return;
            }
            foreach (Entity e in entities)
            {
                if (Document.Asset.Bindings.Any(b => b.EntityHint == e.Id.Value && e.Id.IsValid)) { continue; }
                Document.AddPossessable(string.IsNullOrEmpty(e.Name) ? e.Id.ToString() : e.Name, Guid.Empty, e.Id.Value);
            }
        }

        /// <summary>Prefab を Spawnable として追加する(ピッカーの選択で呼ばれる)。</summary>
        public void AddSpawnable(AssetId prefab)
        {
            if (Document == null || !prefab.IsValid) { return; }
            string name = Registry.TryGetAsset(prefab, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : $"Spawnable {Document.Asset.Bindings.Count + 1}";
            Document.AddSpawnable(name, prefab);
        }

        [RelayCommand]
        private void AddSequenceEvents() => Document?.AddEventTrack(null);

        [RelayCommand]
        private void RemoveSelectedRows()
        {
            if (Document == null) { return; }
            foreach (TrackRow row in Document.Tracks.SelectedRows.ToList()) { Document.RemoveRow(row); }
        }

        /// <summary>行の右クリックメニュー(ビューが ContextMenu へ写す)。</summary>
        public IReadOnlyList<RowMenuItem> BuildRowMenu(TrackRow row)
        {
            var items = new List<RowMenuItem>();
            SequenceDocument? doc = Document;
            if (doc == null) { return items; }
            if (row.Tag is BindingRowTag { Binding: { } b })
            {
                if (!doc.HasTransformTrack(b)) { items.Add(new RowMenuItem("Add Transform Track", () => doc.AddTransformTrack(b))); }
                var props = PropertyCandidates(b)
                    .GroupBy(c => c.ComponentType)
                    .Select(g => new RowMenuItem(g.Key, children: BuildPropertyItems(doc, b, g.ToList())))
                    .ToList();
                if (props.Count > 0) { items.Add(new RowMenuItem("Add Property Track", children: props)); }
                else if (b.Kind == SequenceBindingKind.Spawnable) { items.Add(new RowMenuItem("Add Property Track (Spawnable: not supported yet)")); }
                else { items.Add(new RowMenuItem("Add Property Track (bind an entity in the open level first)")); }
                items.Add(new RowMenuItem("Add Animation Track", () => doc.AddAnimClipTrack(b)));
                items.Add(new RowMenuItem("Add Events Track", () => doc.AddEventTrack(b)));
                items.Add(new RowMenuItem("Add Visibility Track", () => doc.AddVisibilityTrack(b)));
                items.Add(RowMenuItem.Separator);
                if (b.Kind == SequenceBindingKind.Possessable && _selection?.Selection.OfType<Entity>().Any() == true)
                {
                    items.Add(new RowMenuItem("Rebind to Selected Entity", () => RebindToSelection(b)));
                }
                items.Add(new RowMenuItem("Remove Binding", () => doc.RemoveBinding(b)));
            }
            else if (row.Tag is CameraCutsRowTag)
            {
                items.Add(new RowMenuItem("Add Events Track (sequence)", () => doc.AddEventTrack(null)));
            }
            else if (row.Tag is CurveRowTag { Property: { } track, Binding: { } owner } && doc.ResolutionOf(row) is { IsResolved: false } broken)
            {
                // 参照切れ / 型不一致: 理由 + 付け替え先 + 削除。
                items.Add(new RowMenuItem(broken.Message ?? "Unresolved"));
                var targets = PropertyCandidates(owner)
                    .GroupBy(c => c.ComponentType)
                    .Select(g => new RowMenuItem(g.Key, children: g.Select(c => new RowMenuItem($"{c.Field} ({c.Kind})",
                        () => doc.RetargetPropertyTrack(track, c.ComponentType, c.Field, c.Kind))).ToList()))
                    .ToList();
                if (targets.Count > 0) { items.Add(new RowMenuItem("Retarget Property", children: targets)); }
                items.Add(RowMenuItem.Separator);
                items.Add(new RowMenuItem("Remove Track", () => doc.RemoveRow(row)));
            }
            else if (row.Tag != null)
            {
                items.Add(new RowMenuItem("Remove Track", () => doc.RemoveRow(row)));
            }
            return items;
        }

        // Keyable(ZNPROPERTY(Keyable))のフィールドを直に、それ以外は "More..." の下に(候補が多すぎて埋もれないように)。
        private static List<RowMenuItem> BuildPropertyItems(SequenceDocument doc, SequenceBinding b, List<PropertyCandidate> candidates)
        {
            RowMenuItem Item(PropertyCandidate c) => new($"{c.Field} ({c.Kind})", () => doc.AddPropertyTrack(b, c.ComponentType, c.Field, c.Kind));
            var keyable = candidates.Where(c => c.IsKeyable).Select(Item).ToList();
            var rest = candidates.Where(c => !c.IsKeyable).Select(Item).ToList();
            if (keyable.Count == 0) { return rest; }
            if (rest.Count > 0) { keyable.Add(new RowMenuItem("More...", children: rest)); }
            return keyable;
        }

        /// <summary>
        /// Property トラックの候補: バインド先エンティティ(アクティブなレベル)が**実際に持っている**コンポーネント × 書ける型のフィールド。
        /// エンティティが引けなければ空(持っていないコンポーネントを候補に出さない = 付け直してから)。
        /// </summary>
        public IEnumerable<PropertyCandidate> PropertyCandidates(SequenceBinding binding)
        {
            var classes = new List<ZnClass>();
            EntityDocument? level = _scene?.ActiveDocument;
            if (level != null && binding.EntityHint != 0 && level.Index.TryGetEntity(new EntityId(binding.EntityHint), out Entity entity))
            {
                classes.AddRange(entity.Components.Select(c => c.Type));
            }
            foreach (ZnClass cls in classes.DistinctBy(c => c.Name))
            {
                IReadOnlyList<Property> fields = _entities?.Registry.GetAllFields(cls) ?? cls.Fields;
                foreach (Property f in fields)
                {
                    if (TryKindOf(f.Type, out SequenceValueKind kind)) { yield return new PropertyCandidate(cls.Name, f.Name, kind, f.HasFlag(PropertyFlags.Keyable)); }
                }
            }
        }

        private static bool TryKindOf(ZnTypeRef type, out SequenceValueKind kind)
        {
            SequenceValueKind? k = SequencePropertyResolver.KindOf(type);
            kind = k ?? default;
            return k != null;
        }

        // ===== 選択区間の付随情報(クリップ / カメラ) =====

        private void OnTrackSelectionChanged()
        {
            if (Document == null) { return; }
            _syncingSelection = true;
            try
            {
                var anims = Document.Tracks.Selection.Where(r => r.Kind == TrackItemKind.Section && r.Row.Tag is AnimClipRowTag).ToList();
                HasSelectedAnimSection = anims.Count > 0;
                SelectedClip = anims.Count == 1 && anims[0].Row.Sections!.TryGetSection((uint)anims[0].Id, out TrackSection s) && s.Payload is SequenceAnimClipSection a
                    ? a.Clip : default;
                var cuts = Document.Tracks.Selection.Where(r => r.Kind == TrackItemKind.Section && r.Row.Tag is CameraCutsRowTag).ToList();
                HasSelectedCameraCut = cuts.Count > 0;
                SelectedCutCamera = cuts.Count == 1 && cuts[0].Row.Sections!.TryGetSection((uint)cuts[0].Id, out TrackSection c) && c.Payload is Guid g
                    ? Document.Asset.FindBinding(g) : null;
            }
            finally
            {
                _syncingSelection = false;
            }
        }

        partial void OnSelectedClipChanged(AssetId value)
        {
            if (_syncingSelection || Document == null || !value.IsValid) { return; }
            Document.SetClipOfSelectedSections(value);
        }

        partial void OnSelectedCutCameraChanged(SequenceBinding? value)
        {
            if (_syncingSelection || Document == null || value == null) { return; }
            Document.SetCameraOfSelectedCuts(value);
        }

        // ===== レベル上の現在値(ISequenceValueContext) =====

        public SequenceBindingState ResolveBinding(SequenceBinding binding)
        {
            if (binding.Kind == SequenceBindingKind.Spawnable) { return SequenceBindingState.Found; }
            EntityDocument? level = _scene?.ActiveDocument;
            if (level == null) { return SequenceBindingState.Unknown; }
            return binding.EntityHint != 0 && level.Index.TryGetEntity(new EntityId(binding.EntityHint), out _)
                ? SequenceBindingState.Found : SequenceBindingState.NotFound;
        }

        private ComponentInstance? FindComponent(SequenceBinding binding, string typeName)
        {
            EntityDocument? level = _scene?.ActiveDocument;
            if (level == null || binding.EntityHint == 0 || !level.Index.TryGetEntity(new EntityId(binding.EntityHint), out Entity entity)) { return null; }
            foreach (ComponentInstance c in entity.Components)
            {
                if (c.Type.Name == typeName) { return c; }
            }
            return null;
        }

        private static PropertyValue? FieldOf(StructValue values, string name) =>
            values.Field(name) ?? values.Field("_" + name) ?? values.Field(name.TrimStart('_'));

        private static bool TryVector(PropertyValue? v, out double x, out double y, out double z)
        {
            x = y = z = 0;
            if (v is not StructValue s) { return false; }
            x = (FieldOf(s, "x") as ScalarValue)?.AsDouble() ?? 0;
            y = (FieldOf(s, "y") as ScalarValue)?.AsDouble() ?? 0;
            z = (FieldOf(s, "z") as ScalarValue)?.AsDouble() ?? 0;
            return true;
        }

        public bool TryReadCurrentTransform(SequenceBinding binding, out double[] values)
        {
            values = new double[9];
            ComponentInstance? t = FindComponent(binding, "TransformComponent");
            if (t == null) { return false; }
            if (TryVector(FieldOf(t.Values, "translation"), out double tx, out double ty, out double tz)) { values[0] = tx; values[1] = ty; values[2] = tz; }
            if (FieldOf(t.Values, "rotation") is StructValue q)
            {
                // クォータニオン → ZXY 外部回転のオイラー角(度)。Details パネルと同じ変換(Mathematics)を使う。
                var quat = new ZenEditor.Mathematics.Quaternion(
                    (float)((FieldOf(q, "x") as ScalarValue)?.AsDouble() ?? 0), (float)((FieldOf(q, "y") as ScalarValue)?.AsDouble() ?? 0),
                    (float)((FieldOf(q, "z") as ScalarValue)?.AsDouble() ?? 0), (float)((FieldOf(q, "w") as ScalarValue)?.AsDouble() ?? 1));
                ZenEditor.Mathematics.Vector3 e = quat.ToEulerZXYEx();
                const double r2d = 180.0 / Math.PI;
                values[3] = e.X * r2d; values[4] = e.Y * r2d; values[5] = e.Z * r2d;
            }
            if (TryVector(FieldOf(t.Values, "scale"), out double sx, out double sy, out double sz)) { values[6] = sx; values[7] = sy; values[8] = sz; }
            else { values[6] = values[7] = values[8] = 1; }
            return true;
        }

        public bool TryReadCurrent(SequenceBinding binding, SequencePropertyTrack track, out double[] values)
        {
            values = new double[SequencePropertyTrack.ChannelCountOf(track.Kind)];
            ComponentInstance? c = FindComponent(binding, track.ComponentType);
            PropertyValue? v = c != null ? FieldOf(c.Values, track.Field) : null;
            if (v == null) { return false; }
            switch (track.Kind)
            {
                case SequenceValueKind.Vector3:
                    return TryVector(v, out values[0], out values[1], out values[2]);
                case SequenceValueKind.Color:
                    if (v is not StructValue col) { return false; }
                    values[0] = (FieldOf(col, "r") as ScalarValue)?.AsDouble() ?? 0;
                    values[1] = (FieldOf(col, "g") as ScalarValue)?.AsDouble() ?? 0;
                    values[2] = (FieldOf(col, "b") as ScalarValue)?.AsDouble() ?? 0;
                    values[3] = (FieldOf(col, "a") as ScalarValue)?.AsDouble() ?? 1;
                    return true;
                case SequenceValueKind.Bool:
                    values[0] = v is ScalarValue sb && sb.AsBool() ? 1 : 0;
                    return true;
                case SequenceValueKind.Enum:
                    values[0] = v is ScalarValue se ? EnumValueOf(track, se) : 0;
                    return true;
                default:
                    values[0] = (v as ScalarValue)?.AsDouble() ?? 0;
                    return true;
            }
        }

        // enum の値は名前(文字列)で保持されていることがあるので、項目表で引き直す。
        private double EnumValueOf(SequencePropertyTrack track, ScalarValue v)
        {
            if (v.Boxed is string name && EnumEntries(track) is { } entries)
            {
                foreach (SequenceEnumEntry e in entries) { if (e.Name == name) { return e.Value; } }
                return 0;
            }
            return v.AsInt();
        }

        public IReadOnlyList<SequenceEnumEntry>? EnumEntries(SequencePropertyTrack track)
        {
            TypeRegistry? registry = _entities?.Registry;
            if (registry == null || registry.FindClass(track.ComponentType) is not { } cls) { return null; }
            foreach (Property f in registry.GetAllFields(cls))
            {
                if (f.Name != track.Field) { continue; }
                if (f.Type.Kind != TypeKind.Enum || f.Type.EnumId is not { } enumId || registry.FindEnum(enumId) is not { } en) { return null; }
                return en.Entries.Select(e => new SequenceEnumEntry(e.EffectiveDisplayName, e.Value)).ToList();
            }
            return null;
        }

        /// <summary>Prefab の type ID('PRFB')。Spawnable ピッカーのフィルタ。</summary>
        public static bool IsPrefab(AssetRecord record) => record.TypeId == AssetTypeId.Hash("Zen.Prefab");

        /// <summary>AnimClip の type ID('ANIM')。クリップピッカーのフィルタ。</summary>
        public static bool IsAnimClip(AssetRecord record) => record.TypeId == AssetTypeId.Hash("Zen.AnimClip");
    }
}
