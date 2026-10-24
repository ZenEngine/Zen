using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Placement.Model;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Terrain;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.PlacementEditor.ViewModels
{
    /// <summary>バイオームの選択肢(<see cref="Name"/> = 植生セットに保存する名前。空 = どこでも)。</summary>
    public sealed record BiomeChoice(string Name, string Display);

    /// <summary>レイヤー表の 1 行(<see cref="PlacementLayerDefinition"/> の表示用スナップショット。編集後は <see cref="Refresh"/>)。</summary>
    public sealed partial class VegetationLayerItem : ObservableObject
    {
        public VegetationLayerItem(PlacementLayerDefinition layer)
        {
            Layer = layer;
            Refresh();
        }

        public PlacementLayerDefinition Layer { get; }

        [ObservableProperty] public partial string Name { get; set; } = string.Empty;
        [ObservableProperty] public partial string Tier { get; set; } = string.Empty;
        [ObservableProperty] public partial bool Essential { get; set; }
        /// <summary>候補セル一辺(m)= 128 / 2^footprintLog2。</summary>
        [ObservableProperty] public partial double FootprintMeters { get; set; }
        [ObservableProperty] public partial float Density { get; set; }
        [ObservableProperty] public partial int SpeciesCount { get; set; }
        [ObservableProperty] public partial string Viability { get; set; } = string.Empty;
        [ObservableProperty] public partial string Summary { get; set; } = string.Empty;

        public void Refresh()
        {
            Name = string.IsNullOrWhiteSpace(Layer.Name) ? "(unnamed)" : Layer.Name;
            Tier = Layer.Tier.ToString();
            Essential = Layer.Essential;
            FootprintMeters = 128.0 / (1 << Math.Clamp(Layer.FootprintLog2, 0, 8));
            Density = Layer.Density;
            SpeciesCount = Layer.Species.Count;
            Viability = Layer.UsesGraph ? "Graph" : "Preset";
            Summary = $"{Tier}{(Essential ? " · essential" : string.Empty)} · {FootprintMeters:0.##} m · {Density:0.##}/100m² · {SpeciesCount} species · {Viability}";
        }
    }

    /// <summary>「子レイヤー」チェックリストの 1 行(選択レイヤーの <c>Children</c> に含めるか)。</summary>
    public sealed partial class VegetationChildToggle : ObservableObject
    {
        private readonly Action<VegetationChildToggle, bool> _apply;

        public VegetationChildToggle(VegetationLayerItem target, bool isChild, Action<VegetationChildToggle, bool> apply)
        {
            Target = target;
            _apply = apply;
            _isChild = isChild;
        }

        public VegetationLayerItem Target { get; }
        public string Name => Target.Name;

        private bool _isChild;
        public bool IsChild
        {
            get => _isChild;
            set
            {
                if (SetProperty(ref _isChild, value))
                {
                    _apply(this, value);
                }
            }
        }

        /// <summary>外部(Undo)からの同期。apply を呼ばない。</summary>
        internal void SetSilently(bool value) => SetProperty(ref _isChild, value, nameof(IsChild));
    }

    /// <summary>
    /// 植生セットエディタの VM(Docs/Design/ProceduralLandscape.md §5.1 / §8。旧「バイオームエディタ」)。
    /// 左 = レイヤー表(追加/削除/複製/並べ替え)、右 = 選択レイヤーの詳細(reflection DetailPanel。種・プリセット/グラフ・規則・予算)
    /// + 子レイヤーのチェックリスト、上 = バイオーム自体のフィールド。モデル(<see cref="VegetationSetAsset"/>)が単一の真実で、
    /// リスト操作は Undo へ前後を積み、AssetManager の dirty を明示する(List は INPC を飛ばさない)。
    /// </summary>
    public sealed partial class VegetationSetEditorViewModel : ObservableObject, IEditorTabDocument
    {
        private readonly VegetationSetAsset _biome;
        private readonly IUndoRedo? _undo;
        private readonly IAssetManager? _assets;
        private readonly IPropertyEditorRegistry? _editors;
        private readonly IClipboardService? _clipboard;
        private bool _syncingChildren;

        public VegetationSetEditorViewModel(VegetationSetAsset biome, IUndoRedo? undo, IAssetManager? assets, IPropertyEditorRegistry? editors,
            IClipboardService? clipboard = null)
        {
            _biome = biome;
            _undo = undo;
            _assets = assets;
            _editors = editors;
            _clipboard = clipboard;

            foreach (PlacementLayerDefinition layer in biome.Layers)
            {
                Layers.Add(new VegetationLayerItem(layer));
            }
            if (_assets != null && biome.AssetId.IsValid)
            {
                IsDirty = _assets.IsDirty(biome.AssetId);
                _assets.DirtyChanged += OnAssetDirtyChanged;
            }
            SelectedLayer = Layers.FirstOrDefault();
            RebuildBiomeChoices();
            TerrainBiomes.Changed += OnBiomeTableChanged;
        }

        public VegetationSetAsset Set => _biome;

        // ---- 生えるバイオーム(プロジェクトのバイオーム表から名前で選ぶ)----

        /// <summary>選択肢 = 「どこでも」+ 表の名前(表に無い名前が保存されていれば「未定義」として残す = 黙って消さない)。</summary>
        public ObservableCollection<BiomeChoice> BiomeChoices { get; } = new();

        private void OnBiomeTableChanged() => Avalonia.Threading.Dispatcher.UIThread.Post(RebuildBiomeChoices);

        private void RebuildBiomeChoices()
        {
            BiomeChoices.Clear();
            BiomeChoices.Add(new BiomeChoice(string.Empty, "(どこでも)"));
            TerrainBiomeTable table = TerrainBiomes.Current;
            foreach (BiomeDefinition b in table.Biomes)
            {
                BiomeChoices.Add(new BiomeChoice(b.Name, string.IsNullOrEmpty(b.Description) ? $"{b.Name}  (ID {b.Id})" : $"{b.Name}  (ID {b.Id} · {b.Description})"));
            }
            if (!string.IsNullOrEmpty(_biome.Biome) && table.Find(_biome.Biome) == null)
            {
                BiomeChoices.Add(new BiomeChoice(_biome.Biome, $"{_biome.Biome}  (未定義: バイオーム表に無い = 焼き / cook はエラー)"));
            }
            OnPropertyChanged(nameof(SelectedBiome));
        }

        /// <summary>選択中のバイオーム(Undo 1 段)。</summary>
        public BiomeChoice? SelectedBiome
        {
            get => BiomeChoices.FirstOrDefault(c => string.Equals(c.Name, _biome.Biome, StringComparison.Ordinal));
            set
            {
                if (value == null || string.Equals(value.Name, _biome.Biome, StringComparison.Ordinal))
                {
                    return;
                }
                string before = _biome.Biome;
                string after = value.Name;
                void Set(string name)
                {
                    _biome.Biome = name;
                    MarkEdited();
                    OnPropertyChanged(nameof(SelectedBiome));
                }
                Set(after);
                _undo?.Push("Set Vegetation Set Biome", undo: () => Set(before), redo: () => Set(after));
            }
        }
        public AssetId AssetId => _biome.AssetId;
        public IUndoRedo? Undo => _undo;

        public ObservableCollection<VegetationLayerItem> Layers { get; } = new();
        public ObservableCollection<VegetationChildToggle> ChildCandidates { get; } = new();

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(RemoveLayerCommand), nameof(DuplicateLayerCommand), nameof(MoveLayerUpCommand), nameof(MoveLayerDownCommand))]
        public partial VegetationLayerItem? SelectedLayer { get; set; }

        [ObservableProperty] public partial bool IsDirty { get; set; }
        [ObservableProperty] public partial string TabTitle { get; set; } = "Vegetation Set";
        [ObservableProperty] public partial string StatusText { get; set; } = string.Empty;

        public bool HasSelection => SelectedLayer != null;

        // ---- IEditorTabDocument ----
        System.Collections.IEnumerable? IEditorTabDocument.TabMenuItems => null;
        Action? IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void IEditorTabDocument.OnTabClosed() => Detach();
        public Action? CloseWindow { get; private set; }

        public void Detach()
        {
            if (_assets != null)
            {
                _assets.DirtyChanged -= OnAssetDirtyChanged;
            }
            TerrainBiomes.Changed -= OnBiomeTableChanged;
        }

        private void OnAssetDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id == _biome.AssetId)
            {
                Avalonia.Threading.Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
            }
        }

        // ---- 保存 / dirty ----

        [RelayCommand]
        private async System.Threading.Tasks.Task SaveAsync()
        {
            if (_assets != null && _biome.AssetId.IsValid)
            {
                await _assets.SaveAsync(_biome);
            }
        }

        /// <summary>モデルが変わった(List 操作・DetailPanel 編集)。dirty を明示し、行の表示を引き直す。</summary>
        public void MarkEdited()
        {
            IsDirty = true;
            if (_assets != null && _biome.AssetId.IsValid)
            {
                _assets.MarkDirty(_biome.AssetId);
            }
            SelectedLayer?.Refresh();
        }

        // ---- 詳細パネル(遅延構築 = ヘッドレス VM テストが Avalonia に触れない)----

        private DetailPanelViewModel? _biomeDetails;
        private DetailPanelViewModel? _layerDetails;
        private VegetationLayerItem? _layerDetailsFor;

        /// <summary>植生セット自体のフィールド(Layers と Biome を除く。Biome はバイオーム表から選ぶ <see cref="BiomeChoices"/>)。</summary>
        public DetailPanelViewModel? SetDetails
        {
            get
            {
                if (_biomeDetails == null && _editors != null)
                {
                    ConfigSchema schema = ConfigReflector.BuildSchema(typeof(VegetationSetAsset));
                    var root = new ZnClass
                    {
                        Id = schema.Root.Id,
                        Name = schema.Root.Name,
                        BaseId = schema.Root.BaseId,
                        Fields = schema.Root.Fields.Where(f => f.Name != nameof(VegetationSetAsset.Layers) && f.Name != nameof(VegetationSetAsset.Biome)).ToList(),
                    };
                    _biomeDetails = new DetailPanelViewModel(_undo, schema.Registry, new SelectionService(), _clipboard, editors: _editors);
                    _biomeDetails.SetObject(root, new NativeTarget(_biome));
                    _biomeDetails.ValueChanged += MarkEdited;
                }
                return _biomeDetails;
            }
        }

        /// <summary>選択レイヤーの詳細(種・viability・規則・予算・根元パッチ)。</summary>
        public DetailPanelViewModel? LayerDetails
        {
            get
            {
                if (_editors == null || SelectedLayer == null)
                {
                    return null;
                }
                if (_layerDetails == null || !ReferenceEquals(_layerDetailsFor, SelectedLayer))
                {
                    if (_layerDetails != null)
                    {
                        _layerDetails.ValueChanged -= MarkEdited;
                    }
                    ConfigSchema schema = ConfigReflector.BuildSchema(typeof(PlacementLayerDefinition));
                    _layerDetails = new DetailPanelViewModel(_undo, schema.Registry, new SelectionService(), _clipboard, editors: _editors);
                    _layerDetails.SetObject(schema.Root, new NativeTarget(SelectedLayer.Layer));
                    _layerDetails.ValueChanged += MarkEdited;
                    _layerDetailsFor = SelectedLayer;
                }
                return _layerDetails;
            }
        }

        partial void OnSelectedLayerChanged(VegetationLayerItem? value)
        {
            OnPropertyChanged(nameof(LayerDetails));
            OnPropertyChanged(nameof(HasSelection));
            RebuildChildCandidates();
        }

        // ---- 子レイヤー ----

        private void RebuildChildCandidates()
        {
            _syncingChildren = true;
            try
            {
                ChildCandidates.Clear();
                if (SelectedLayer == null)
                {
                    return;
                }
                foreach (VegetationLayerItem item in Layers)
                {
                    if (ReferenceEquals(item, SelectedLayer))
                    {
                        continue;
                    }
                    bool isChild = SelectedLayer.Layer.Children.Contains(item.Layer.LayerGuid);
                    ChildCandidates.Add(new VegetationChildToggle(item, isChild, ApplyChildToggle));
                }
            }
            finally
            {
                _syncingChildren = false;
            }
        }

        private void ApplyChildToggle(VegetationChildToggle toggle, bool isChild)
        {
            if (_syncingChildren || SelectedLayer == null)
            {
                return;
            }
            PlacementLayerDefinition parent = SelectedLayer.Layer;
            Guid child = toggle.Target.Layer.LayerGuid;
            void Set(bool on)
            {
                if (on && !parent.Children.Contains(child)) parent.Children.Add(child);
                if (!on) parent.Children.Remove(child);
                toggle.SetSilently(on);
                MarkEdited();
            }
            Set(isChild);
            _undo?.Push(isChild ? "Add Child Layer" : "Remove Child Layer", undo: () => Set(!isChild), redo: () => Set(isChild));
        }

        // ---- レイヤー表の操作(モデル + 行 + Undo)----

        [RelayCommand]
        private void AddLayer()
        {
            var layer = new PlacementLayerDefinition { Name = UniqueName("Layer") };
            int index = Layers.Count;
            void Apply() { InsertAt(index, layer); SelectedLayer = Layers[index]; }
            void Revert() { RemoveAt(index); }
            Apply();
            _undo?.Push("Add Placement Layer", undo: Revert, redo: Apply);
        }

        [RelayCommand(CanExecute = nameof(HasSelection))]
        private void RemoveLayer()
        {
            if (SelectedLayer == null) return;
            int index = Layers.IndexOf(SelectedLayer);
            PlacementLayerDefinition layer = SelectedLayer.Layer;
            // 他レイヤーの children から自分を外す(復元用に控える)。
            var referrers = Layers.Where(l => l.Layer.Children.Contains(layer.LayerGuid)).Select(l => l.Layer).ToList();
            void Apply()
            {
                RemoveAt(index);
                foreach (PlacementLayerDefinition r in referrers) r.Children.Remove(layer.LayerGuid);
                SelectedLayer = Layers.Count > 0 ? Layers[Math.Min(index, Layers.Count - 1)] : null;
            }
            void Revert()
            {
                InsertAt(index, layer);
                foreach (PlacementLayerDefinition r in referrers) r.Children.Add(layer.LayerGuid);
                SelectedLayer = Layers[index];
            }
            Apply();
            _undo?.Push("Remove Placement Layer", undo: Revert, redo: Apply);
        }

        [RelayCommand(CanExecute = nameof(HasSelection))]
        private void DuplicateLayer()
        {
            if (SelectedLayer == null) return;
            PlacementLayerDefinition copy = CloneLayer(SelectedLayer.Layer);
            copy.Name = UniqueName(SelectedLayer.Layer.Name);
            int index = Layers.IndexOf(SelectedLayer) + 1;
            void Apply() { InsertAt(index, copy); SelectedLayer = Layers[index]; }
            void Revert() { RemoveAt(index); }
            Apply();
            _undo?.Push("Duplicate Placement Layer", undo: Revert, redo: Apply);
        }

        [RelayCommand(CanExecute = nameof(HasSelection))]
        private void MoveLayerUp() => MoveSelected(-1);

        [RelayCommand(CanExecute = nameof(HasSelection))]
        private void MoveLayerDown() => MoveSelected(+1);

        private void MoveSelected(int delta)
        {
            if (SelectedLayer == null) return;
            int from = Layers.IndexOf(SelectedLayer);
            int to = from + delta;
            if (to < 0 || to >= Layers.Count) return;
            void Apply() { Move(from, to); SelectedLayer = Layers[to]; }
            void Revert() { Move(to, from); SelectedLayer = Layers[from]; }
            Apply();
            _undo?.Push("Reorder Placement Layer", undo: Revert, redo: Apply);
        }

        private void InsertAt(int index, PlacementLayerDefinition layer)
        {
            _biome.Layers.Insert(index, layer);
            Layers.Insert(index, new VegetationLayerItem(layer));
            MarkEdited();
            RebuildChildCandidates();
        }

        private void RemoveAt(int index)
        {
            _biome.Layers.RemoveAt(index);
            Layers.RemoveAt(index);
            MarkEdited();
            RebuildChildCandidates();
        }

        private void Move(int from, int to)
        {
            PlacementLayerDefinition layer = _biome.Layers[from];
            _biome.Layers.RemoveAt(from);
            _biome.Layers.Insert(to, layer);
            Layers.Move(from, to);
            MarkEdited();
            RebuildChildCandidates();
        }

        private string UniqueName(string stem)
        {
            var names = new HashSet<string>(Layers.Select(l => l.Layer.Name));
            if (!names.Contains(stem)) return stem;
            for (int i = 2; ; i++)
            {
                string candidate = $"{stem} {i}";
                if (!names.Contains(candidate)) return candidate;
            }
        }

        /// <summary>複製(新しい LayerGuid。子参照は同じ = 同じ子を共有。種/規則/予算/プリセットは値コピー)。</summary>
        internal static PlacementLayerDefinition CloneLayer(PlacementLayerDefinition src)
        {
            var dst = new PlacementLayerDefinition
            {
                LayerGuid = Guid.NewGuid(),
                Name = src.Name,
                LatticeVersion = src.LatticeVersion,
                Tier = src.Tier,
                Essential = src.Essential,
                FootprintLog2 = src.FootprintLog2,
                Density = src.Density,
                ExclusionGroup = src.ExclusionGroup,
                PriorityRadius = src.PriorityRadius,
                Priority = src.Priority,
                Graph = src.Graph,
                ChildCount = src.ChildCount,
                ChildOffsetMax = src.ChildOffsetMax,
                RootPatchRadius = src.RootPatchRadius,
                RootPatchHeight = src.RootPatchHeight,
                Children = new List<Guid>(src.Children),
                Preset = new PlacementPresetViability
                {
                    SlopeMinDeg = src.Preset.SlopeMinDeg, SlopeMaxDeg = src.Preset.SlopeMaxDeg, SlopeFalloffDeg = src.Preset.SlopeFalloffDeg,
                    HeightMin = src.Preset.HeightMin, HeightMax = src.Preset.HeightMax, HeightFalloff = src.Preset.HeightFalloff,
                    DensityLayer = src.Preset.DensityLayer,
                },
                Rules = new PlacementRulesDefinition
                {
                    AlignToNormal = src.Rules.AlignToNormal, Yaw = src.Rules.Yaw, Collision = src.Rules.Collision, Attempts = src.Rules.Attempts,
                    ScaleMin = src.Rules.ScaleMin, ScaleMax = src.Rules.ScaleMax, Sink = src.Rules.Sink, MaxProtrusion = src.Rules.MaxProtrusion,
                    SlopeLimitDeg = src.Rules.SlopeLimitDeg,
                },
                Budget = new PlacementBudgetDefinition { MaxPerSector = src.Budget.MaxPerSector, QualityTier = src.Budget.QualityTier },
            };
            foreach (PlacementSpeciesDefinition s in src.Species)
            {
                dst.Species.Add(new PlacementSpeciesDefinition
                {
                    Mesh = s.Mesh, Weight = s.Weight, Collider = s.Collider, ColliderRadius = s.ColliderRadius, ColliderHalfHeight = s.ColliderHalfHeight,
                    SizeByViabilityMin = s.SizeByViabilityMin, SizeByViabilityMax = s.SizeByViabilityMax,
                });
            }
            return dst;
        }
    }
}
