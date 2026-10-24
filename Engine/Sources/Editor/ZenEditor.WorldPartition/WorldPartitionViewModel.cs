using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;

namespace ZenEditor.WorldPartition
{
    /// <summary>ロード領域リストの 1 行。</summary>
    public sealed class LoadedRegionItem
    {
        public LoadedRegionItem(CellRect rect)
        {
            Rect = rect;
            Label = $"({rect.MinX}, {rect.MinZ}) - ({rect.MaxX}, {rect.MaxZ})";
            Detail = $"{rect.Width} × {rect.Height} cells";
        }

        public CellRect Rect { get; }
        public string Label { get; }
        public string Detail { get; }
    }

    /// <summary>
    /// World Partition タブ。アクティブレベルの配置物を地図(<see cref="Map"/>)へ流し、セル設定を
    /// レベル拡張(<see cref="WorldPartitionLevelExtension"/>)、ロード領域をユーザー状態(<see cref="LoadedRegionStore"/>)と同期する。
    /// レベル切替にはタブが追従する(タブは 1 つ)。
    /// </summary>
    public sealed partial class WorldPartitionViewModel : ObservableObject, IEditorTabDocument, IDisposable
    {
        private readonly ISceneService _scene;
        private readonly ISelectionService _selection;
        private readonly WorldPartitionLevelExtension _settings;
        private readonly LoadedRegionStore _store;
        private readonly IEntityFootprintProvider _footprints;
        private readonly IAssetRegistry? _registry; // レベル名の補完(LevelAsset.Name が空のときパスから)

        private EntityDocument? _document;
        private AssetId _levelId;
        private bool _syncingSelection;
        private bool _applyingGrid;
        private bool _disposed;

        private string _tabTitle = "World Partition";
        private double _cellSize = WorldPartitionGrid.Default.CellSize;
        private double _originX;
        private double _originZ;
        private bool _streamingEnabled;
        private string _statusText = string.Empty;
        private string _selectionText = "No cells selected";
        private bool _hasCellSelection;

        public WorldPartitionViewModel(
            ISceneService scene,
            ISelectionService selection,
            WorldPartitionLevelExtension settings,
            LoadedRegionStore store,
            IEntityFootprintProvider footprints,
            IAssetRegistry? registry = null,
            IPlacementMapSource? placement = null)
        {
            _scene = scene;
            _selection = selection;
            _settings = settings;
            _store = store;
            _footprints = footprints;
            _registry = registry;

            LoadSelectionCommand = new RelayCommand(() => Map.LoadSelectedCells(), () => Map.SelectedCells != null);
            UnloadSelectionCommand = new RelayCommand(() => Map.UnloadSelectedCells(), () => Map.SelectedCells != null);
            ClearSelectionCommand = new RelayCommand(Map.ClearCellSelection, () => Map.SelectedCells != null);
            LoadAllCommand = new RelayCommand(() => Map.Regions.Load(Map.ContentCells()));
            UnloadAllCommand = new RelayCommand(Map.Regions.Clear, () => Map.Regions.Regions.Count > 0);
            FitViewCommand = new RelayCommand(Map.FitToContent);
            RemoveRegionCommand = new RelayCommand<LoadedRegionItem>(item =>
            {
                if (item != null)
                {
                    Map.Regions.Remove(item.Rect);
                }
            });
            FocusRegionCommand = new RelayCommand<LoadedRegionItem>(item =>
            {
                if (item != null)
                {
                    (double x0, double z0, double x1, double z1) = Map.Grid.WorldBounds(item.Rect);
                    Map.Camera.Fit(x0, z0, x1, z1);
                }
            });

            Map.SelectedCellsChanged += OnSelectedCellsChanged;
            Map.Regions.Changed += OnRegionsChanged;
            Map.EntitySelectionRequested += OnEntitySelectionRequested;
            Map.Invalidated += UpdateStatus;

            _scene.ActiveSceneChanged += OnActiveSceneChanged;
            _scene.SceneContentChanged += OnSceneContentChanged;
            _selection.Changed += OnSelectionChanged;
            _settings.Changed += OnSettingsChanged;
            _footprints.Changed += OnSceneContentChanged;

            InitializePlacement(placement);
            OnActiveSceneChanged();
        }

        public WorldMapState Map { get; } = new();

        public ObservableCollection<LoadedRegionItem> Regions { get; } = new();

        public RelayCommand LoadSelectionCommand { get; }
        public RelayCommand UnloadSelectionCommand { get; }
        public RelayCommand ClearSelectionCommand { get; }
        public RelayCommand LoadAllCommand { get; }
        public RelayCommand UnloadAllCommand { get; }
        public RelayCommand FitViewCommand { get; }
        public RelayCommand<LoadedRegionItem> RemoveRegionCommand { get; }
        public RelayCommand<LoadedRegionItem> FocusRegionCommand { get; }

        // ---- IEditorTabDocument ----

        public string TabTitle
        {
            get => _tabTitle;
            private set => SetProperty(ref _tabTitle, value);
        }

        public bool IsDirty => false; // レベル自体の dirty はレベルタブが示す。ここは表示専用。

        public void OnTabClosed() => Dispose();

        // ---- 表示 ----

        public bool HasLevel => _document != null;

        /// <summary>セル一辺(ワールド単位)。編集はレベルの設定へ書く(dirty)。</summary>
        public double CellSize
        {
            get => _cellSize;
            set
            {
                if (SetProperty(ref _cellSize, value))
                {
                    PushGrid();
                }
            }
        }

        /// <summary>
        /// セルに分けて流す(opt-in。レベルに保存される)。有効なレベルは cook がセル単位の塊へ分け、ランタイムが source の近くだけ出す
        /// (Docs/Design/WorldPartition.md §14)。無効なら全部が常時常駐(分割しないレベル)。
        /// </summary>
        public bool StreamingEnabled
        {
            get => _streamingEnabled;
            set
            {
                if (SetProperty(ref _streamingEnabled, value) && !_applyingGrid && _document != null)
                {
                    _settings.SetStreamingEnabled(_document, value);
                }
            }
        }

        public double OriginX
        {
            get => _originX;
            set
            {
                if (SetProperty(ref _originX, value))
                {
                    PushGrid();
                }
            }
        }

        public double OriginZ
        {
            get => _originZ;
            set
            {
                if (SetProperty(ref _originZ, value))
                {
                    PushGrid();
                }
            }
        }

        public string StatusText
        {
            get => _statusText;
            private set => SetProperty(ref _statusText, value);
        }

        public string SelectionText
        {
            get => _selectionText;
            private set => SetProperty(ref _selectionText, value);
        }

        public bool HasCellSelection
        {
            get => _hasCellSelection;
            private set => SetProperty(ref _hasCellSelection, value);
        }

        public int EntityCount => Map.Items.Count;

        public string LoadedSummary
        {
            get
            {
                long cells = 0;
                foreach (CellRect r in Map.Regions.Regions)
                {
                    cells += r.CellCount;
                }
                return $"{Map.Regions.Regions.Count} regions / {cells} cells loaded";
            }
        }

        // ---- レベル追従 ----

        private void OnActiveSceneChanged()
        {
            _document = _scene.ActiveDocument;
            _levelId = _scene.ActiveSceneId;
            string? name = _scene.ActiveScene?.Name;
            if (string.IsNullOrEmpty(name) && _registry != null && _registry.TryGetAsset(_levelId, out AssetRecord record))
            {
                name = System.IO.Path.GetFileNameWithoutExtension(record.Path);
            }
            TabTitle = string.IsNullOrEmpty(name) ? "World Partition" : $"World Partition - {name}";

            PullGrid();
            Map.Regions.Changed -= OnRegionsChanged;
            Map.Regions.Reset(_store.Load(_levelId));
            Map.Regions.Changed += OnRegionsChanged;
            Map.ClearCellSelection();
            RefreshEntities();
            SyncSelectionFromService();
            Map.FitToContent();
            SyncRegionList();
            OnPlacementLevelChanged();
            OnPropertyChanged(nameof(HasLevel));
        }

        private void OnSceneContentChanged() => RefreshEntities();

        private void RefreshEntities()
        {
            if (_document == null)
            {
                Map.SetItems(Array.Empty<EntityMapItem>());
            }
            else
            {
                Map.SetItems(EntityMapCollector.Collect(_document.Asset, _footprints));
            }
            OnPropertyChanged(nameof(EntityCount));
        }

        // ---- セル設定 ----

        private void PullGrid()
        {
            WorldPartitionGrid grid = _document != null ? _settings.GridOf(_document) : WorldPartitionGrid.Default;
            _applyingGrid = true;
            try
            {
                CellSize = grid.CellSize;
                OriginX = grid.OriginX;
                OriginZ = grid.OriginZ;
                StreamingEnabled = _document != null && _settings.Get(_document).Enabled;
            }
            finally
            {
                _applyingGrid = false;
            }
            Map.SetGrid(grid);
        }

        private void PushGrid()
        {
            if (_applyingGrid)
            {
                return;
            }
            var grid = new WorldPartitionGrid(_cellSize, _originX, _originZ).Sanitized();
            Map.SetGrid(grid);
            if (_document != null)
            {
                _settings.Update(_document, grid);
            }
        }

        private void OnSettingsChanged(EntityDocument document)
        {
            if (ReferenceEquals(document, _document) && !_applyingGrid)
            {
                PullGrid();
            }
        }

        // ---- 選択 ----

        private void OnSelectionChanged(object? source)
        {
            if (ReferenceEquals(source, this))
            {
                return;
            }
            SyncSelectionFromService();
        }

        private void SyncSelectionFromService()
        {
            Map.SetSelectedEntities(_selection.Selection.OfType<Entity>().Select(e => e.Id));
        }

        private void OnEntitySelectionRequested(IReadOnlyList<EntityId> ids)
        {
            if (_document == null || _syncingSelection)
            {
                return;
            }
            var entities = new List<object>(ids.Count);
            foreach (EntityId id in ids)
            {
                if (_document.Index.TryGetEntity(id, out Entity entity))
                {
                    entities.Add(entity);
                }
            }
            _syncingSelection = true;
            try
            {
                _selection.SetSelection(entities, source: this);
            }
            finally
            {
                _syncingSelection = false;
            }
        }

        private void OnSelectedCellsChanged()
        {
            HasCellSelection = Map.SelectedCells != null;
            SelectionText = Map.SelectedCells is { } r
                ? $"Selected {r} ({r.Width} × {r.Height} = {r.CellCount} cells)"
                : "No cells selected";
            LoadSelectionCommand.NotifyCanExecuteChanged();
            UnloadSelectionCommand.NotifyCanExecuteChanged();
            ClearSelectionCommand.NotifyCanExecuteChanged();
        }

        // ---- ロード領域 ----

        private void OnRegionsChanged()
        {
            SyncRegionList();
            _store.Save(_levelId, Map.Regions.Regions);
        }

        private void SyncRegionList()
        {
            Regions.Clear();
            foreach (CellRect r in Map.Regions.Regions)
            {
                Regions.Add(new LoadedRegionItem(r));
            }
            OnPropertyChanged(nameof(LoadedSummary));
            UnloadAllCommand.NotifyCanExecuteChanged();
        }

        private void UpdateStatus()
        {
            if (!Map.HasHover)
            {
                StatusText = string.Empty;
                return;
            }
            (double wx, double wz) = Map.HoverWorld;
            (int cx, int cz) = Map.HoverCell;
            string state = Map.Regions.IsLoaded(cx, cz) ? "loaded" : "unloaded";
            StatusText = string.Format(CultureInfo.InvariantCulture,
                "X {0:0.0}  Z {1:0.0}   cell ({2}, {3}) {4}", wx, wz, cx, cz, state) + PlacementHoverText(wx, wz);
        }

        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            _scene.ActiveSceneChanged -= OnActiveSceneChanged;
            _scene.SceneContentChanged -= OnSceneContentChanged;
            _selection.Changed -= OnSelectionChanged;
            _settings.Changed -= OnSettingsChanged;
            _footprints.Changed -= OnSceneContentChanged;
        }
    }
}
