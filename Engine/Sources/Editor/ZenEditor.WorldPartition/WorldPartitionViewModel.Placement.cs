using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Threading;
using System.Threading.Tasks;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;

namespace ZenEditor.WorldPartition
{
    /// <summary>
    /// 地図の手続き配置ツール(ProceduralLandscape.md §8): viability ヒートマップ・バジェット地図・焼き(全体 / 選択セルの領域焼き)。
    /// 実装は <see cref="IPlacementMapSource"/>(未登録なら <see cref="IsPlacementAvailable"/> = false でツールバーを隠す)。
    /// </summary>
    public sealed partial class WorldPartitionViewModel
    {
        private IPlacementMapSource? _placement;
        private MapVegetationSetChoice? _selectedVegetationSet;
        private int _selectedLayerIndex = -1;
        private string _placementStatus = string.Empty;
        private bool _placementBusy;
        private bool _forceBake;
        private CancellationTokenSource? _placementCancel;
        /** 実際にまだ走っている配置処理の数(キャンセル済みでも終わるまで数える)。 */
        private int _placementRunning;

        public bool IsPlacementAvailable => _placement != null;

        public ObservableCollection<MapVegetationSetChoice> VegetationSets { get; } = new();

        public ObservableCollection<string> Layers { get; } = new();

        public MapVegetationSetChoice? SelectedVegetationSet
        {
            get => _selectedVegetationSet;
            set
            {
                if (SetProperty(ref _selectedVegetationSet, value))
                {
                    Layers.Clear();
                    if (value != null)
                    {
                        foreach (string name in value.LayerNames)
                        {
                            Layers.Add(name);
                        }
                    }
                    SelectedLayerIndex = Layers.Count > 0 ? 0 : -1;
                    NotifyPlacementCommands();
                }
            }
        }

        public int SelectedLayerIndex
        {
            get => _selectedLayerIndex;
            set
            {
                if (SetProperty(ref _selectedLayerIndex, value))
                {
                    NotifyPlacementCommands();
                }
            }
        }

        public string PlacementStatus
        {
            get => _placementStatus;
            private set => SetProperty(ref _placementStatus, value);
        }

        public bool IsPlacementBusy
        {
            get => _placementBusy;
            private set
            {
                if (SetProperty(ref _placementBusy, value))
                {
                    NotifyPlacementCommands();
                }
            }
        }

        /// <summary>焼きで入力が変わっていないセクタも焼き直す。</summary>
        public bool ForceBake
        {
            get => _forceBake;
            set => SetProperty(ref _forceBake, value);
        }

        public AsyncRelayCommand ShowHeatmapCommand { get; private set; } = null!;
        public AsyncRelayCommand ShowBudgetCommand { get; private set; } = null!;
        public RelayCommand ClearOverlayCommand { get; private set; } = null!;
        public AsyncRelayCommand BakeAllCommand { get; private set; } = null!;
        public AsyncRelayCommand BakeSelectionCommand { get; private set; } = null!;

        private void InitializePlacement(IPlacementMapSource? placement)
        {
            _placement = placement;
            ShowHeatmapCommand = new AsyncRelayCommand(ShowHeatmapAsync,
                () => _placement != null && _document != null && !IsPlacementBusy && SelectedVegetationSet != null && SelectedLayerIndex >= 0);
            ShowBudgetCommand = new AsyncRelayCommand(ShowBudgetAsync, () => _placement != null && _document != null && !IsPlacementBusy);
            ClearOverlayCommand = new RelayCommand(() =>
            {
                Map.ClearOverlays();
                PlacementStatus = string.Empty;
            });
            BakeAllCommand = new AsyncRelayCommand(() => BakeAsync(selectionOnly: false),
                () => _placement != null && _document != null && !IsPlacementBusy && SelectedVegetationSet != null);
            BakeSelectionCommand = new AsyncRelayCommand(() => BakeAsync(selectionOnly: true),
                () => _placement != null && _document != null && !IsPlacementBusy && SelectedVegetationSet != null && Map.SelectedCells != null);
            Map.SelectedCellsChanged += NotifyPlacementCommands;
            OnPropertyChanged(nameof(IsPlacementAvailable));
        }

        private void OnPlacementLevelChanged()
        {
            if (_placement == null)
            {
                return;
            }
            _placementCancel?.Cancel();
            Map.ClearOverlays();
            AssetId previous = SelectedVegetationSet?.SetId ?? default;
            VegetationSets.Clear();
            try
            {
                foreach (MapVegetationSetChoice choice in _placement.ListVegetationSets())
                {
                    VegetationSets.Add(choice);
                }
            }
            catch (Exception e)
            {
                PlacementStatus = "Vegetation set list failed: " + e.Message;
            }
            MapVegetationSetChoice? keep = null;
            foreach (MapVegetationSetChoice choice in VegetationSets)
            {
                if (choice.SetId == previous) keep = choice;
            }
            SelectedVegetationSet = keep ?? (VegetationSets.Count > 0 ? VegetationSets[0] : null);
            NotifyPlacementCommands();
        }

        private void NotifyPlacementCommands()
        {
            if (ShowHeatmapCommand == null)
            {
                return;
            }
            ShowHeatmapCommand.NotifyCanExecuteChanged();
            ShowBudgetCommand.NotifyCanExecuteChanged();
            BakeAllCommand.NotifyCanExecuteChanged();
            BakeSelectionCommand.NotifyCanExecuteChanged();
        }

        private async Task ShowHeatmapAsync()
        {
            if (_placement == null || SelectedVegetationSet is not { } biome || SelectedLayerIndex < 0)
            {
                return;
            }
            string layer = SelectedLayerIndex < Layers.Count ? Layers[SelectedLayerIndex] : SelectedLayerIndex.ToString(CultureInfo.InvariantCulture);
            await RunPlacementAsync($"Evaluating heat map ({biome.DisplayName} / {layer})…", async token =>
            {
                MapImageOverlay overlay = await _placement.BuildHeatmapAsync(_levelId, biome.SetId, SelectedLayerIndex, token);
                token.ThrowIfCancellationRequested(); // キャンセル済み(レベル切り替え後)の結果は地図へ載せない
                bool first = Map.ImageOverlay == null && Map.SectorOverlay == null;
                Map.SetImageOverlay(overlay);
                if (first)
                {
                    // 地形全体が見えるように合わせる(配置物は原点付近に数個だけのことが多い)。
                    Map.Camera.Fit(overlay.X0, overlay.Z0, overlay.X1, overlay.Z1);
                }
                return $"Heat map: {overlay.Title} ({overlay.Width}×{overlay.Height}). Blue = low viability, red = high.";
            });
        }

        private async Task ShowBudgetAsync()
        {
            if (_placement == null)
            {
                return;
            }
            await RunPlacementAsync("Reading bake budget…", async token =>
            {
                MapSectorOverlay? budget = await _placement.LoadBudgetAsync(_levelId, token);
                token.ThrowIfCancellationRequested();
                if (budget == null)
                {
                    Map.SetSectorOverlay(null);
                    return "No baked placement for this level yet (Bake first).";
                }
                bool first = Map.ImageOverlay == null && Map.SectorOverlay == null;
                Map.SetSectorOverlay(budget);
                if (first)
                {
                    Map.Camera.Fit(budget.OriginX, budget.OriginZ, budget.MaxX, budget.MaxZ);
                }
                return BudgetSummary(budget);
            });
        }

        private async Task BakeAsync(bool selectionOnly)
        {
            if (_placement == null || SelectedVegetationSet is not { } biome)
            {
                return;
            }
            (double, double, double, double)? region = null;
            if (selectionOnly)
            {
                if (Map.SelectedCells is not { } cells)
                {
                    return;
                }
                region = Map.Grid.WorldBounds(cells);
            }
            var biomes = new List<AssetId> { biome.SetId };
            bool force = ForceBake;
            await RunPlacementAsync(selectionOnly ? "Baking selected sectors…" : "Baking placement…", async token =>
            {
                PlacementMapBakeResult result = await _placement.BakeAsync(_levelId, biomes, region, force, token);
                token.ThrowIfCancellationRequested(); // 焼き自体は終わっている(ログ済み)。別レベルの地図へは載せない
                if (result.Budget != null)
                {
                    Map.SetSectorOverlay(result.Budget);
                }
                return result.Success && result.Budget != null ? result.Message + "  " + BudgetSummary(result.Budget) : result.Message;
            });
        }

        /// <summary>
        /// 手続き配置の処理を 1 本走らせる。キャンセル(レベル切り替え等)しても裏の処理(焼きは途中で止まらない)が
        /// 実際に終わるまで <see cref="IsPlacementBusy"/> を下ろさない = 同じファイルへ書く焼きを並走させない。
        /// work はキャンセル後に結果(オーバーレイ)を適用しないこと(await のたびにトークンを見る)。
        /// </summary>
        private async Task RunPlacementAsync(string busyText, Func<CancellationToken, Task<string>> work)
        {
            _placementCancel?.Cancel();
            var cancel = new CancellationTokenSource();
            _placementCancel = cancel;
            _placementRunning++;
            IsPlacementBusy = true;
            PlacementStatus = busyText;
            try
            {
                string done = await work(cancel.Token);
                if (!cancel.IsCancellationRequested)
                {
                    PlacementStatus = done;
                }
            }
            catch (OperationCanceledException)
            {
            }
            catch (Exception e)
            {
                if (!cancel.IsCancellationRequested)
                {
                    PlacementStatus = e.Message;
                }
            }
            finally
            {
                _placementRunning--;
                if (ReferenceEquals(_placementCancel, cancel))
                {
                    _placementCancel = null;
                }
                cancel.Dispose();
                if (_placementRunning == 0)
                {
                    IsPlacementBusy = false;
                }
            }
        }

        internal static string BudgetSummary(MapSectorOverlay budget)
        {
            long total = 0;
            int over = 0;
            for (int i = 0; i < budget.Values.Length; i++)
            {
                total += budget.Values[i];
                if (i < budget.Warn.Length && budget.Warn[i]) over++;
            }
            return string.Format(CultureInfo.InvariantCulture, "Budget: {0} instances in {1}×{2} sectors (max {3}/sector){4}",
                total, budget.SectorsX, budget.SectorsZ, budget.MaxValue, over > 0 ? $", {over} over budget" : string.Empty);
        }

        /// <summary>ホバー位置のセクタ情報(バジェット地図があるとき)。</summary>
        private string PlacementHoverText(double wx, double wz)
        {
            if (Map.SectorOverlay is not { } sectors || !sectors.TryGetSector(wx, wz, out int sx, out int sz, out int index))
            {
                return string.Empty;
            }
            string label = index < sectors.Labels.Length && sectors.Labels[index] is { } l ? l.Replace('\n', ' ') : sectors.Values[index].ToString(CultureInfo.InvariantCulture);
            string warn = index < sectors.Warn.Length && sectors.Warn[index] ? "  OVER BUDGET" : string.Empty;
            return string.Format(CultureInfo.InvariantCulture, "   sector ({0}, {1}): {2}{3}", sx, sz, label, warn);
        }
    }
}
