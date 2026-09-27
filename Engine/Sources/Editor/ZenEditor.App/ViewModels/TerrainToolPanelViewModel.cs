using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.App.Details;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Ipc;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.ViewModels
{
    /// <summary>Terrain パネルのレイヤー 1 行(表示 / ロック / 種類 / 名前)。細かい設定は下の詳細パネル。</summary>
    public sealed partial class TerrainLayerRowViewModel : ObservableObject
    {
        private readonly TerrainToolState _state;
        private TerrainLayerInfo _info;

        public TerrainLayerRowViewModel(TerrainLayerInfo info, TerrainToolState state)
        {
            _info = info;
            _state = state;
        }

        public TerrainLayerInfo Info
        {
            get => _info;
            set
            {
                if (_info == value)
                {
                    return;
                }
                _info = value;
                OnPropertyChanged(string.Empty); // 並びが同じ間は行を使い回す(全プロパティを通知)
            }
        }

        public string Name => string.IsNullOrEmpty(_info.Name) ? "(無名のレイヤー)" : _info.Name;
        /// <summary>非表示(目のトグル = アウトライナーと同じ ToggleButton.eye・名前を薄く斜体に)。</summary>
        public bool IsHidden => !_info.Visible;
        public bool IsLocked => _info.Locked;
        /// <summary>手描き以外(生成物・侵食)。名前をアウトライナーの派生行と同じ水色にする(内容は別の元から作られる)。</summary>
        public bool IsGenerated => _info.Kind != TerrainEditLayerKind.Paint;
        /// <summary>ロック = 錠 / 解除 = 開いた錠。</summary>
        public string LockGlyph => _info.Locked ? "\uE72E" : "\uE785";
        /// <summary>種類: 手描き = ペン / 生成物 = 歯車。</summary>
        public string KindGlyph => _info.Kind == TerrainEditLayerKind.Paint ? "\uE70F" : "\uE713";
        public string KindTip => _info.Kind switch
        {
            TerrainEditLayerKind.Paint => "Paint(ブラシで描くレイヤー)",
            TerrainEditLayerKind.Procedural => "Procedural(侵食などの生成結果)",
            TerrainEditLayerKind.Splines => "Splines(スプラインから生成)",
            TerrainEditLayerKind.Patches => "Patches(パッチから生成)",
            _ => _info.Kind.ToString(),
        };
        public bool IsTarget => _info.IsTarget;
        /// <summary>編集中のレイヤーが描けない状態(行を警告色にする)。</summary>
        public bool IsBlockedTarget => _info.IsTarget && _info.Status.Length > 0;
        public bool Selectable => _info.Selectable;
        public string Status => _info.Status;
        public bool HasStatus => _info.Status.Length > 0;
        public AssetId Id => _info.Id;

        /// <summary>名前のその場編集中(アウトライナーと同じ: F2 / 右クリック「Rename」で開始・Enter で確定・Esc で取消)。</summary>
        [ObservableProperty]
        public partial bool IsEditing { get; set; }

        /// <summary>編集用バッファ(確定するまで層の名前には書かない)。</summary>
        [ObservableProperty]
        public partial string EditingName { get; set; } = string.Empty;

        public void BeginRename()
        {
            EditingName = _info.Name;
            IsEditing = true;
        }

        /// <summary>確定(空・変化なしは何もしない)。Enter とフォーカスアウトの二重発火は 1 回にする。</summary>
        public void CommitRename()
        {
            if (!IsEditing)
            {
                return;
            }
            IsEditing = false;
            string name = (EditingName ?? string.Empty).Trim();
            if (name.Length > 0 && name != _info.Name)
            {
                _state.RequestRenameLayer(_info.Id, name);
            }
        }

        public void CancelRename() => IsEditing = false;

        [RelayCommand]
        private void Select() => _state.RequestSelectLayer(_info.Id);

        [RelayCommand]
        private void ToggleVisible() => _state.RequestLayerOp(_info.Id, TerrainLayerOp.ToggleVisible);

        [RelayCommand]
        private void ToggleLock() => _state.RequestLayerOp(_info.Id, TerrainLayerOp.ToggleLock);
    }

    /// <summary>
    /// Terrain パネル(ProceduralLandscape.md §8.2 (g))。上から: 道具(選択 = ブラシ OFF / 盛る / 削る / 均す)→
    /// レイヤー一覧(表示・ロック・種類・名前。行クリック = 編集中のレイヤー)→ 選択中のレイヤーの詳細 → ブラシ設定の詳細 →
    /// 生成・ベイク。数値は既存の詳細パネル(<see cref="DetailPanelViewModel"/>)で編集し、出し分けはパネル専用の
    /// customization(<see cref="TerrainBrushDetailsRegistration"/> / <see cref="TerrainLayerDetailsRegistration"/>)。
    /// 状態の真実はブラシ = <see cref="ViewportService.TerrainBrush"/>、レイヤーと進捗 = <see cref="TerrainToolState"/>。
    /// </summary>
    public sealed partial class TerrainToolPanelViewModel : ObservableObject, IDisposable
    {
        private readonly ViewportService _viewport;
        private readonly TerrainToolState _state;
        private readonly ICommandRegistry _commands;
        private readonly TerrainBrushSettings _brushSettings = new();
        private readonly TerrainErosionSettings _erosionSettings = new();
        private readonly ConfigSchema _layerSchema;
        private TerrainEditLayer? _shownLayer;
        private string? _shownLayerName; // 詳細の見出しに出しているレイヤー名(変わったら組み直す)
        private bool _applyingBrushFromDetails;
        private bool _lastFlatten;

        public TerrainToolPanelViewModel(ViewportService viewport, TerrainToolState state, ICommandRegistry commands,
            IUndoRedo undo, IClipboardService? clipboard = null, IPropertyEditorRegistry? editors = null)
        {
            _viewport = viewport;
            _state = state;
            _commands = commands;

            // ブラシ設定 = ツールの状態(Undo に積まない)。
            ConfigSchema brushSchema = ConfigReflector.BuildSchema(typeof(TerrainBrushSettings));
            BrushDetails = new DetailPanelViewModel(null, brushSchema.Registry, new SelectionService(), clipboard, editors: editors,
                customizations: new DetailCustomizationRegistry(brushSchema.Registry,
                    new IDetailCustomizationRegistration[] { new TerrainBrushDetailsRegistration(() => IsToolFlatten, _brushSettings) }))
            {
                IsSearchVisible = false, // 数行しかない(Terrain パネルに 2 つ並ぶので検索欄は出さない)
            };
            _brushSettings.CopyFrom(_viewport.TerrainBrush);
            _lastFlatten = IsToolFlatten;
            BrushDetails.SetObject(brushSchema.Root, new NativeTarget(_brushSettings));
            BrushDetails.ValueChanged += OnBrushDetailsChanged;

            // 選択中のレイヤー = 地形の中身(Undo に積む)。
            _layerSchema = ConfigReflector.BuildSchema(typeof(TerrainLayerProperties));
            LayerDetails = new DetailPanelViewModel(undo, _layerSchema.Registry, new SelectionService(), clipboard, editors: editors,
                customizations: new DetailCustomizationRegistry(_layerSchema.Registry,
                    new IDetailCustomizationRegistration[] { new TerrainLayerDetailsRegistration() }))
            {
                IsSearchVisible = false,
            };
            LayerDetails.ValueChanged += OnLayerDetailsChanged;

            // 侵食のパラメータ = ツールの設定(Undo なし)。「侵食(詳細)」は既定で閉じる(customization なしで見出しの開閉だけ)。
            ConfigSchema erosionSchema = ConfigReflector.BuildSchema(typeof(TerrainErosionSettings));
            ErosionDetails = new DetailPanelViewModel(null, erosionSchema.Registry, new SelectionService(), clipboard, editors: editors,
                customizations: new DetailCustomizationRegistry(erosionSchema.Registry,
                    new IDetailCustomizationRegistration[] { new TerrainErosionDetailsRegistration() }))
            {
                IsSearchVisible = false,
            };
            ErosionDetails.SetObject(erosionSchema.Root, new NativeTarget(_erosionSettings));

            _viewport.TerrainBrushChanged += OnBrushChangedAnyThread;
            _viewport.TerrainBrushTargetChanged += OnTargetChangedAnyThread;
            _state.Changed += OnStateChangedAnyThread;
            OnStateChanged();
        }

        public DetailPanelViewModel BrushDetails { get; }
        public DetailPanelViewModel LayerDetails { get; }
        public DetailPanelViewModel ErosionDetails { get; }
        public ObservableCollection<TerrainLayerRowViewModel> Layers { get; } = new();

        public string TerrainName => string.IsNullOrEmpty(_state.TerrainName) ? "地形なし(道具を選ぶと World 内の最初の地形を掴む)" : _state.TerrainName;
        public string TargetText => _viewport.TerrainBrushTarget.Text;
        public bool IsTargetWritable => _viewport.TerrainBrushTarget.CanWrite;
        public bool HasTargetLayer => _shownLayer != null;
        public string ErosionStatus => _state.ErosionStatus;

        // ---- 道具(選択 = ブラシ OFF。ほかを選ぶ = ブラシ ON + その種類)----
        public bool IsToolSelect => !_viewport.TerrainBrush.Enabled;
        private bool IsHeightTool => _viewport.TerrainBrush.Enabled && _viewport.TerrainBrush.Target == 0;
        public bool IsToolRaise => IsHeightTool && _viewport.TerrainBrush.Mode == 0;
        public bool IsToolLower => IsHeightTool && _viewport.TerrainBrush.Mode == 1;
        public bool IsToolFlatten => IsHeightTool && _viewport.TerrainBrush.Mode == 2;
        public bool IsToolSmooth => IsHeightTool && _viewport.TerrainBrush.Mode == 3;
        public bool IsToolErase => IsHeightTool && _viewport.TerrainBrush.Mode == 4;
        /// <summary>塗る = WorldData ペイント(§13.5)。属性は <see cref="SelectedPaintAttribute"/>。</summary>
        public bool IsToolPaint => _viewport.TerrainBrush.Enabled && _viewport.TerrainBrush.Target != 0
            && _viewport.TerrainBrush.Target != ZenEditor.App.Plugins.Contributions.FoliageBrushContribution.Target;
        /// <summary>植生 = インスタンスブラシ(§13.9。置く / Shift で消す)。対象は選択中の Foliage Painted。</summary>
        public bool IsToolFoliage => _viewport.TerrainBrush.Enabled
            && _viewport.TerrainBrush.Target == ZenEditor.App.Plugins.Contributions.FoliageBrushContribution.Target;

        /// <summary>WorldData ペイント層 0..3 の名前(地形の TerrainAsset.WorldDataPaintNames)。</summary>
        public ObservableCollection<string> PaintAttributes { get; } = new();

        private int _selectedPaintAttribute;
        private bool _showPaintOverlay;

        /// <summary>塗った値の熱図を地形に重ねる(表示モード 38 = Terrain WorldData + r.Terrain.WorldDataView。§13.7)。オフで Lit に戻す。</summary>
        public bool ShowPaintOverlay
        {
            get => _showPaintOverlay;
            set
            {
                if (_showPaintOverlay == value)
                {
                    return;
                }
                _showPaintOverlay = value;
                OnPropertyChanged();
                if (value)
                {
                    _viewport.SetTerrainWorldDataView(10 + _selectedPaintAttribute);
                    _viewport.SetViewMode(38);
                }
                else
                {
                    _viewport.SetViewMode(0);
                }
            }
        }

        /// <summary>塗る属性(0..3)。塗るツール中に変えると書き込み先(Target)も変わる。</summary>
        public int SelectedPaintAttribute
        {
            get => _selectedPaintAttribute;
            set
            {
                value = Math.Clamp(value, 0, TerrainAsset.WorldDataPaintCount - 1);
                if (_selectedPaintAttribute == value)
                {
                    return;
                }
                _selectedPaintAttribute = value;
                OnPropertyChanged();
                if (IsToolPaint)
                {
                    _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Target = (byte)(value + 1) });
                }
                if (_showPaintOverlay)
                {
                    _viewport.SetTerrainWorldDataView(10 + value); // 熱図も選んだ属性に追従
                }
            }
        }

        /// <summary>CommandParameter = "select" / "0" 盛る / "1" 削る / "2" 均す / "3" 滑らか / "4" 消す / "paint" 塗る(WorldData)。</summary>
        [RelayCommand]
        private void SelectTool(string? tool)
        {
            if (tool == "select")
            {
                _viewport.SetTerrainBrushEnabled(false);
                return;
            }
            if (tool == "paint")
            {
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Target = (byte)(SelectedPaintAttribute + 1) });
                return;
            }
            if (tool == "foliage")
            {
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Target = ZenEditor.App.Plugins.Contributions.FoliageBrushContribution.Target });
                return;
            }
            if (byte.TryParse(tool, out byte mode))
            {
                _viewport.SetTerrainBrush(_viewport.TerrainBrush with { Enabled = true, Mode = mode, Target = 0 });
            }
        }

        // ---- スプライン(道・川。§13.8)----
        [RelayCommand]
        private void AddRoadSpline() => _commands.TryInvoke("Terrain.AddRoadSpline", new CommandContext());

        [RelayCommand]
        private void AddRiverSpline() => _commands.TryInvoke("Terrain.AddRiverSpline", new CommandContext());

        // ---- レイヤー(見出しの操作は編集中のレイヤーに効く)----
        [RelayCommand]
        private void AddPaintLayer() => _commands.TryInvoke("Terrain.AddPaintLayer", new CommandContext());

        /// <summary>編集中(選択中)のレイヤーを消す(Undo 1 段)。</summary>
        [RelayCommand]
        private void DeleteTarget()
        {
            if (_shownLayer != null)
            {
                _state.RequestLayerOp(AssetId.FromGuid(_shownLayer.Id), TerrainLayerOp.Delete);
            }
        }

        [RelayCommand]
        private void MoveTargetUp() => _state.RequestLayerOp(_viewport.TerrainBrush.LayerId, TerrainLayerOp.MoveUp);

        [RelayCommand]
        private void MoveTargetDown() => _state.RequestLayerOp(_viewport.TerrainBrush.LayerId, TerrainLayerOp.MoveDown);

        /// <summary>編集中のレイヤーの行(無ければ null)。F2 / 見出しの操作の対象。</summary>
        public TerrainLayerRowViewModel? TargetRow
        {
            get
            {
                foreach (TerrainLayerRowViewModel row in Layers)
                {
                    if (row.IsTarget)
                    {
                        return row;
                    }
                }
                return null;
            }
        }

        /// <summary>F2: 編集中のレイヤーの名前をその場編集する。</summary>
        public void BeginRenameTarget() => TargetRow?.BeginRename();

        /// <summary>
        /// 行のドラッグの落とし先。gap = 行と行のすき間(0 = 先頭の行の上 … Layers.Count = 最後の行の下)。
        /// 行は上ほど後に適用(EditLayers の逆順)なので、表示位置を EditLayers の添字へ直して要求する。動かないなら false。
        /// </summary>
        public bool MoveLayerToGap(TerrainLayerRowViewModel row, int gap)
        {
            int count = Layers.Count;
            int from = Layers.IndexOf(row);
            if (from < 0 || count < 2)
            {
                return false;
            }
            gap = Math.Clamp(gap, 0, count);
            int to = gap > from ? gap - 1 : gap; // 自分を抜いた後の表示位置
            if (to == from)
            {
                return false;
            }
            _state.RequestMoveLayerTo(row.Id, count - 1 - to);
            return true;
        }

        // ---- 生成・ベイク ----
        /// <summary>侵食ベイク(ドラッグ操作ではない。結果は Procedural レイヤー "Erosion"・Undo 1 段)。</summary>
        [RelayCommand]
        private void BakeErosion() => _state.RequestErosionBake(_erosionSettings.ToOptions());

        private void OnBrushDetailsChanged()
        {
            bool fromStartChanged = _brushSettings.FlattenFromStart != _viewport.TerrainBrush.FlattenFromStart;
            _applyingBrushFromDetails = true;
            try
            {
                _viewport.SetTerrainBrush(_brushSettings.ApplyTo(_viewport.TerrainBrush));
            }
            finally
            {
                _applyingBrushFromDetails = false;
            }
            if (fromStartChanged)
            {
                // 目標高さの出し分けが変わる(編集イベントの中で行を作り直さないよう後で)。
                Dispatcher.UIThread.Post(BrushDetails.Refresh);
            }
        }

        private void OnLayerDetailsChanged()
        {
            if (_shownLayer != null)
            {
                _state.NotifyLayerEdited(_shownLayer);
            }
        }

        private void OnBrushChangedAnyThread() => Dispatcher.UIThread.Post(OnBrushChanged);
        private void OnTargetChangedAnyThread() => Dispatcher.UIThread.Post(OnTargetChanged);
        private void OnStateChangedAnyThread() => Dispatcher.UIThread.Post(OnStateChanged);

        internal void OnBrushChanged()
        {
            OnPropertyChanged(nameof(IsToolSelect));
            OnPropertyChanged(nameof(IsToolRaise));
            OnPropertyChanged(nameof(IsToolLower));
            OnPropertyChanged(nameof(IsToolFlatten));
            OnPropertyChanged(nameof(IsToolSmooth));
            OnPropertyChanged(nameof(IsToolErase));
            OnPropertyChanged(nameof(IsToolPaint));
            OnPropertyChanged(nameof(IsToolFoliage));
            if (IsToolPaint && _viewport.TerrainBrush.Target - 1 != _selectedPaintAttribute)
            {
                _selectedPaintAttribute = _viewport.TerrainBrush.Target - 1; // 外(コマンド等)からの変更を写す
                OnPropertyChanged(nameof(SelectedPaintAttribute));
            }
            if (!_applyingBrushFromDetails)
            {
                _brushSettings.CopyFrom(_viewport.TerrainBrush); // ショートカット([ ])など外からの変更を写す
                BrushDetails.RefreshValues();
            }
            if (IsToolFlatten != _lastFlatten)
            {
                _lastFlatten = IsToolFlatten;
                BrushDetails.Refresh(); // 目標高さの出し分け(customization)を走らせ直す
            }
        }

        private void OnTargetChanged()
        {
            OnPropertyChanged(nameof(TargetText));
            OnPropertyChanged(nameof(IsTargetWritable));
        }

        internal void OnStateChanged()
        {
            IReadOnlyList<TerrainLayerInfo> layers = _state.Layers;
            bool sameOrder = layers.Count == Layers.Count;
            for (int i = 0; sameOrder && i < layers.Count; i++)
            {
                sameOrder = Layers[i].Info.Id == layers[i].Id;
            }
            if (sameOrder)
            {
                for (int i = 0; i < layers.Count; i++)
                {
                    Layers[i].Info = layers[i];
                }
            }
            else
            {
                Layers.Clear();
                foreach (TerrainLayerInfo info in layers)
                {
                    Layers.Add(new TerrainLayerRowViewModel(info, _state));
                }
            }

            TerrainEditLayer? target = _state.TargetLayer;
            if (!ReferenceEquals(target, _shownLayer))
            {
                _shownLayer = target;
                _shownLayerName = target?.Name;
                if (target != null)
                {
                    LayerDetails.SetObject(_layerSchema.Root, new NativeTarget(new TerrainLayerProperties(target)));
                }
                OnPropertyChanged(nameof(HasTargetLayer));
            }
            else if (target != null)
            {
                // 行を組み直すのは見出し(レイヤー名)が変わったときだけ(customization を走らせ直す)。
                // 値だけの変化(不透明度のドラッグ・Undo・一覧のアイコン操作)は既存の行へ読み直させる = 編集中の欄を作り直さない
                // (組み直すとドラッグ中の数値欄が消えてドラッグが途中で止まる。不透明度はブラシ状態にも載るので毎回ここへ来る)。
                if (target.Name != _shownLayerName)
                {
                    _shownLayerName = target.Name;
                    LayerDetails.Refresh();
                }
                else
                {
                    LayerDetails.RefreshValues();
                }
            }
            IReadOnlyList<string> names = _state.PaintAttributeNames;
            if (names.Count != PaintAttributes.Count || !PaintAttributes.SequenceEqual(names))
            {
                int keep = SelectedPaintAttribute;
                PaintAttributes.Clear();
                foreach (string n in names)
                {
                    PaintAttributes.Add(n);
                }
                if (PaintAttributes.Count > 0)
                {
                    _selectedPaintAttribute = Math.Clamp(keep, 0, PaintAttributes.Count - 1);
                    OnPropertyChanged(nameof(SelectedPaintAttribute)); // ComboBox が空の並びで選択を落とすので再通知
                }
            }
            OnPropertyChanged(nameof(TerrainName));
            OnPropertyChanged(nameof(ErosionStatus));
        }

        public void Dispose()
        {
            _viewport.TerrainBrushChanged -= OnBrushChangedAnyThread;
            _viewport.TerrainBrushTargetChanged -= OnTargetChangedAnyThread;
            _state.Changed -= OnStateChangedAnyThread;
            BrushDetails.Dispose();
            LayerDetails.Dispose();
            ErosionDetails.Dispose();
        }
    }
}
