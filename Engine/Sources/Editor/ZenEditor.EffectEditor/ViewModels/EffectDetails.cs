using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Controls;
using ZenEditor.EffectEditor.Properties;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.Mathematics;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>
    /// 右の列(選択行の詳細)の基底。値は Document から読み、書き込みは Document の操作(= Undo 1 件 / ジェスチャ)を通す。
    /// Undo/Redo や別の場所の編集のあとは <see cref="Sync"/> で読み直す(作り直さない = 編集中のコントロールを壊さない)。
    /// </summary>
    public abstract partial class EffectDetails : ObservableObject
    {
        private int _syncing;

        protected EffectDetails(EffectDocument document) => Document = document;

        public EffectDocument Document { get; }

        public abstract string Header { get; }

        /// <summary>対象がまだ資産の中にあるか(Undo で消えたら false = 詳細を閉じる)。</summary>
        public abstract bool IsAlive { get; }

        protected bool Syncing => _syncing > 0;

        public void Sync()
        {
            _syncing++;
            try
            {
                OnSync();
            }
            finally
            {
                _syncing--;
            }
        }

        protected abstract void OnSync();

        protected static Vector4 With(Vector4 v, int index, double value)
        {
            v[index] = (float)value;
            return v;
        }
    }

    // ---------------------------------------------------------------------------------------------
    // Effect 全体
    // ---------------------------------------------------------------------------------------------

    public sealed partial class EffectInputItem : ObservableObject
    {
        private readonly EffectDocument _document;
        private readonly EffectFieldFactory _fields;
        private bool _syncing;

        public EffectInputItem(EffectDocument document, EffectFieldFactory fields, EffectInput input)
        {
            _document = document;
            _fields = fields;
            Name = input.Name;
            Sync(input);
        }

        public string Name { get; }

        public IReadOnlyList<EffectValueType> TypeChoices { get; } = new[]
        {
            EffectValueType.Float, EffectValueType.Float2, EffectValueType.Float3, EffectValueType.Float4,
            EffectValueType.Int, EffectValueType.Uint, EffectValueType.Bool,
        };

        public IReadOnlyList<EffectValueDisplay> DisplayChoices { get; } = Enum.GetValues<EffectValueDisplay>();

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(CanBeColor))]
        public partial EffectValueType Type { get; set; }

        [ObservableProperty] public partial EffectValueDisplay Display { get; set; }

        /// <summary>既定値の欄(共通の詳細パネルの部品。型か見せ方が変わったら作り直す)。</summary>
        [ObservableProperty] public partial EffectValueField? DefaultField { get; set; }

        /// <summary>色の選択肢を出せる型か。</summary>
        public bool CanBeColor => Type is EffectValueType.Float3 or EffectValueType.Float4;

        private EffectInput? Input => _document.Asset.Inputs.FirstOrDefault(i => i.Name == Name);

        public void Sync(EffectInput input)
        {
            _syncing = true;
            try
            {
                Type = input.Type;
                Display = input.Display;
                if (DefaultField == null || DefaultField.Type != input.Type || DefaultField.Display != input.Display)
                {
                    DefaultField = _fields.Create(Name, input.Type, input.Display, default,
                        () => Input?.Default ?? default,
                        v => _document.EditInput(Name, i => i.Default = v));
                }
                else
                {
                    DefaultField.Refresh();
                }
            }
            finally
            {
                _syncing = false;
            }
        }

        partial void OnDisplayChanged(EffectValueDisplay value)
        {
            if (!_syncing)
            {
                _document.EditInput(Name, i => i.Display = value);
            }
        }

        partial void OnTypeChanged(EffectValueType value)
        {
            if (!_syncing)
            {
                _document.EditInput(Name, i => i.Type = value);
            }
        }

        [RelayCommand]
        private void Remove() => _document.RemoveInput(Name);
    }

    public sealed partial class EffectChannelItem : ObservableObject
    {
        private readonly EffectDocument _document;

        public EffectChannelItem(EffectDocument document, string name)
        {
            _document = document;
            Name = name;
        }

        public string Name { get; }

        [RelayCommand]
        private void Remove() => _document.RemoveChannel(Name);
    }

    public sealed partial class EffectRootDetails : EffectDetails
    {
        private readonly EffectFieldFactory _fields;

        public EffectRootDetails(EffectDocument document, EffectFieldFactory fields) : base(document)
        {
            _fields = fields;
            Sync();
        }

        public override string Header => "Effect";

        public override bool IsAlive => true;

        public ObservableCollection<EffectInputItem> Inputs { get; } = new();

        public ObservableCollection<EffectChannelItem> Channels { get; } = new();

        [ObservableProperty] public partial double MinX { get; set; }
        [ObservableProperty] public partial double MinY { get; set; }
        [ObservableProperty] public partial double MinZ { get; set; }
        [ObservableProperty] public partial double MaxX { get; set; }
        [ObservableProperty] public partial double MaxY { get; set; }
        [ObservableProperty] public partial double MaxZ { get; set; }
        [ObservableProperty] public partial double ChannelCapacity { get; set; }
        [ObservableProperty] public partial double MaxGeneration { get; set; }
        [ObservableProperty] public partial string NewInputName { get; set; } = "Strength";
        [ObservableProperty] public partial string NewChannelName { get; set; } = "Events";

        public bool HasChannels => Channels.Count > 0;

        protected override void OnSync()
        {
            EffectAsset a = Document.Asset;
            MinX = a.BoundsMin.X; MinY = a.BoundsMin.Y; MinZ = a.BoundsMin.Z;
            MaxX = a.BoundsMax.X; MaxY = a.BoundsMax.Y; MaxZ = a.BoundsMax.Z;
            ChannelCapacity = a.ChannelCapacity;
            MaxGeneration = a.MaxGeneration;

            if (Inputs.Select(i => i.Name).SequenceEqual(a.Inputs.Select(i => i.Name)))
            {
                for (int i = 0; i < Inputs.Count; i++)
                {
                    Inputs[i].Sync(a.Inputs[i]);
                }
            }
            else
            {
                Inputs.Clear();
                foreach (EffectInput input in a.Inputs)
                {
                    Inputs.Add(new EffectInputItem(Document, _fields, input));
                }
            }
            if (!Channels.Select(c => c.Name).SequenceEqual(a.Channels.Select(c => c.Name)))
            {
                Channels.Clear();
                foreach (EffectChannelDef c in a.Channels)
                {
                    Channels.Add(new EffectChannelItem(Document, c.Name));
                }
            }
            OnPropertyChanged(nameof(HasChannels));
        }

        partial void OnMinXChanged(double value) => PushBounds();
        partial void OnMinYChanged(double value) => PushBounds();
        partial void OnMinZChanged(double value) => PushBounds();
        partial void OnMaxXChanged(double value) => PushBounds();
        partial void OnMaxYChanged(double value) => PushBounds();
        partial void OnMaxZChanged(double value) => PushBounds();

        private void PushBounds()
        {
            if (Syncing)
            {
                return;
            }
            Document.SetBounds(
                new Vector3((float)MinX, (float)MinY, (float)MinZ),
                new Vector3((float)MaxX, (float)MaxY, (float)MaxZ));
        }

        partial void OnChannelCapacityChanged(double value)
        {
            if (!Syncing)
            {
                Document.Mutate("Set channel capacity", () => Document.Asset.ChannelCapacity = Math.Max(1, (int)value));
            }
        }

        partial void OnMaxGenerationChanged(double value)
        {
            if (!Syncing)
            {
                Document.Mutate("Set max generation", () => Document.Asset.MaxGeneration = Math.Max(1, (int)value));
            }
        }

        [RelayCommand]
        private void AddInput() => Document.AddInput(NewInputName, EffectValueType.Float);

        [RelayCommand]
        private void AddChannel() => Document.AddChannel(NewChannelName);
    }

    // ---------------------------------------------------------------------------------------------
    // Part / Look / Spawner
    // ---------------------------------------------------------------------------------------------

    public sealed partial class EffectPartDetails : EffectDetails
    {
        private readonly Guid _partId;

        public EffectPartDetails(EffectDocument document, Guid partId) : base(document)
        {
            _partId = partId;
            Sync();
        }

        private EffectPart? Part => Document.FindPart(_partId);

        public override string Header => "Part";

        public override bool IsAlive => Part != null;

        [ObservableProperty] public partial string Name { get; set; } = string.Empty;
        [ObservableProperty] public partial double Capacity { get; set; }
        [ObservableProperty] public partial bool Enabled { get; set; }

        protected override void OnSync()
        {
            if (Part is not { } part)
            {
                return;
            }
            Name = part.Name;
            Capacity = part.Capacity;
            Enabled = part.Enabled;
        }

        partial void OnNameChanged(string value)
        {
            if (!Syncing && Part != null)
            {
                Document.RenamePart(_partId, value);
            }
        }

        partial void OnCapacityChanged(double value)
        {
            if (!Syncing && Part != null)
            {
                Document.SetPartCapacity(_partId, (int)value);
            }
        }

        partial void OnEnabledChanged(bool value)
        {
            if (!Syncing && Part != null)
            {
                Document.SetPartEnabled(_partId, value);
            }
        }
    }

    /// <summary>Renderer 1 つ(Look 欄の行。EffectSystem.md §3-2)。Part の粒を読んで描く方法の設定だけを持つ。</summary>
    public sealed partial class EffectRendererDetails : EffectDetails
    {
        private readonly Guid _partId;
        private readonly Guid _rendererId;

        public EffectRendererDetails(EffectDocument document, Guid partId, Guid rendererId) : base(document)
        {
            _partId = partId;
            _rendererId = rendererId;
            Sync();
        }

        private EffectRenderer? Renderer => Document.FindRenderer(_partId, _rendererId);

        public Guid PartId => _partId;

        public Guid RendererId => _rendererId;

        public override string Header => Kind switch
        {
            EffectRendererKind.Mesh => "Mesh",
            EffectRendererKind.Ribbon => "Ribbon",
            EffectRendererKind.WaterDisplacement => "Water displacement",
            _ => "Sprite",
        };

        public override bool IsAlive => Renderer != null;

        public EffectRendererKind Kind => Renderer?.Kind ?? EffectRendererKind.Sprite;

        public IReadOnlyList<EffectSpriteFacing> FacingChoices { get; } = Enum.GetValues<EffectSpriteFacing>();

        /// <summary>Mesh Renderer が置くメッシュ(無効 = 描かない)。</summary>
        [ObservableProperty] public partial AssetId MeshId { get; set; }

        [ObservableProperty] public partial EffectMeshOrientation Orientation { get; set; }

        /// <summary>ライティング(Unlit / 粒ごと / 画素ごと)。</summary>
        [ObservableProperty] public partial EffectLightingMode Lighting { get; set; }

        /// <summary>Ribbon: 帯 1 本あたりのテクスチャの繰り返し数。</summary>
        [ObservableProperty] public partial double UvTiles { get; set; }

        /// <summary>WaterDisplacement: 粒の形(盛り上がり / 輪)。</summary>
        [ObservableProperty] public partial EffectWaterProfile WaterProfile { get; set; }

        /// <summary>WaterDisplacement: 振幅(m。粒の高さ = Color.a × これ)。</summary>
        [ObservableProperty] public partial double WaterAmplitude { get; set; }

        /// <summary>WaterDisplacement: 泡の濃度(Color.a × これ。負 = 泡を消す)。</summary>
        [ObservableProperty] public partial double WaterFoam { get; set; }

        /// <summary>粒を奥行きで遠い順に描く(Sprite / Mesh)。</summary>
        [ObservableProperty] public partial bool SortByDepth { get; set; }

        [ObservableProperty] public partial bool Enabled { get; set; }
        [ObservableProperty] public partial EffectSpriteFacing Facing { get; set; }
        [ObservableProperty] public partial double SoftFade { get; set; }

        /// <summary>粒のサイズに掛ける倍率(同じ粒を小さな芯と大きな光芒で描くなど)。</summary>
        [ObservableProperty] public partial double SizeScale { get; set; }

        /// <summary>粒を描くマテリアル(無効 = 組み込みの丸いスプライト)。Translucent / Additive のマテリアルで、粒の色は Particle Color ノード。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(HasMaterial))]
        public partial AssetId MaterialId { get; set; }

        public bool HasMaterial => MaterialId.IsValid;

        [ObservableProperty] public partial double SubUVColumns { get; set; }
        [ObservableProperty] public partial double SubUVRows { get; set; }

        protected override void OnSync()
        {
            if (Renderer is not { } renderer)
            {
                return;
            }
            Enabled = renderer.Enabled;
            Facing = renderer.Facing;
            Orientation = renderer.Orientation;
            MeshId = renderer.Mesh.Value;
            Lighting = renderer.Lighting;
            UvTiles = renderer.RibbonUvTiles;
            WaterProfile = renderer.WaterProfile;
            WaterAmplitude = renderer.WaterAmplitude;
            WaterFoam = renderer.WaterFoam;
            SortByDepth = renderer.SortByDepth;
            SoftFade = renderer.SoftFade;
            SizeScale = renderer.SizeScale;
            MaterialId = renderer.Material.Value;
            SubUVColumns = renderer.SubUVColumns;
            SubUVRows = renderer.SubUVRows;
        }

        private void Edit(Action<EffectRenderer> edit)
        {
            if (!Syncing && Renderer != null)
            {
                Document.EditRenderer(_partId, _rendererId, edit);
            }
        }

        partial void OnEnabledChanged(bool value) => Edit(r => r.Enabled = value);

        partial void OnMaterialIdChanged(AssetId value) =>
            Edit(r => r.Material = new ZenEditor.Core.Assets.HardAssetId<ZenEditor.Material.MaterialAsset>(value));

        partial void OnSubUVColumnsChanged(double value) => Edit(r => r.SubUVColumns = Math.Clamp((int)value, 1, 64));

        partial void OnSubUVRowsChanged(double value) => Edit(r => r.SubUVRows = Math.Clamp((int)value, 1, 64));

        partial void OnFacingChanged(EffectSpriteFacing value) => Edit(r => r.Facing = value);

        partial void OnSoftFadeChanged(double value) => Edit(r => r.SoftFade = (float)Math.Max(0.0, value));

        partial void OnSizeScaleChanged(double value) => Edit(r => r.SizeScale = (float)Math.Max(0.0, value));

        partial void OnOrientationChanged(EffectMeshOrientation value) => Edit(r => r.Orientation = value);

        partial void OnLightingChanged(EffectLightingMode value) => Edit(r => r.Lighting = value);

        partial void OnUvTilesChanged(double value) => Edit(r => r.RibbonUvTiles = (float)Math.Max(0.0, value));

        partial void OnSortByDepthChanged(bool value) => Edit(r => r.SortByDepth = value);

        partial void OnWaterProfileChanged(EffectWaterProfile value) => Edit(r => r.WaterProfile = value);

        partial void OnWaterAmplitudeChanged(double value) => Edit(r => r.WaterAmplitude = (float)value);

        partial void OnWaterFoamChanged(double value) => Edit(r => r.WaterFoam = (float)value);

        partial void OnMeshIdChanged(AssetId value) =>
            Edit(r => r.Mesh = new ZenEditor.Core.Assets.HardAssetId<ZenEditor.Core.Assets.StaticMeshAsset>(value));
    }

    public sealed partial class EffectSpawnerDetails : EffectDetails
    {
        private readonly Guid _partId;
        private readonly Guid _spawnerId;

        public EffectSpawnerDetails(EffectDocument document, Guid partId, Guid spawnerId) : base(document)
        {
            _partId = partId;
            _spawnerId = spawnerId;
            Sync();
        }

        private EffectSpawner? Spawner => Document.FindPart(_partId)?.Spawn.FirstOrDefault(s => s.Id == _spawnerId);

        public override string Header => "Spawner";

        public override bool IsAlive => Spawner != null;

        public IReadOnlyList<EffectSpawnerKind> KindChoices { get; } = Enum.GetValues<EffectSpawnerKind>();

        public IReadOnlyList<string> ChannelChoices => Document.Asset.Channels.Select(c => c.Name).ToList();

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(IsRate), nameof(IsBurst), nameof(IsPerDistance), nameof(IsFromChannel), nameof(UsesCount))]
        public partial EffectSpawnerKind Kind { get; set; }

        [ObservableProperty] public partial double Rate { get; set; }
        [ObservableProperty] public partial double Count { get; set; }
        [ObservableProperty] public partial double Time { get; set; }
        [ObservableProperty] public partial double Interval { get; set; }
        [ObservableProperty] public partial double Spacing { get; set; }
        [ObservableProperty] public partial string? Channel { get; set; }

        public bool IsRate => Kind == EffectSpawnerKind.Rate;
        public bool IsBurst => Kind == EffectSpawnerKind.Burst;
        public bool IsPerDistance => Kind == EffectSpawnerKind.PerDistance;
        public bool IsFromChannel => Kind == EffectSpawnerKind.FromChannel;
        public bool UsesCount => IsBurst || IsFromChannel;

        protected override void OnSync()
        {
            if (Spawner is not { } s)
            {
                return;
            }
            Kind = s.Kind;
            Rate = s.Rate;
            Count = s.Count;
            Time = s.Time;
            Interval = s.Interval;
            Spacing = s.Spacing;
            Channel = s.Channel;
            OnPropertyChanged(nameof(ChannelChoices));
        }

        private void Edit(Action<EffectSpawner> edit)
        {
            if (!Syncing && Spawner != null)
            {
                Document.EditSpawner(_partId, _spawnerId, edit);
            }
        }

        partial void OnKindChanged(EffectSpawnerKind value) => Edit(s => s.Kind = value);
        partial void OnRateChanged(double value) => Edit(s => s.Rate = (float)Math.Max(0.0, value));
        partial void OnCountChanged(double value) => Edit(s => s.Count = Math.Max(0, (int)value));
        partial void OnTimeChanged(double value) => Edit(s => s.Time = (float)Math.Max(0.0, value));
        partial void OnIntervalChanged(double value) => Edit(s => s.Interval = (float)Math.Max(0.0, value));
        partial void OnSpacingChanged(double value) => Edit(s => s.Spacing = (float)Math.Max(0.001, value));
        partial void OnChannelChanged(string? value) => Edit(s => s.Channel = value ?? string.Empty);
    }

    // ---------------------------------------------------------------------------------------------
    // モジュール(行)とパラメータ
    // ---------------------------------------------------------------------------------------------

    public sealed partial class EffectModuleDetails : EffectDetails
    {
        private readonly Guid _partId;
        private readonly Guid _instanceId;

        public EffectModuleDetails(EffectDocument document, Guid partId, Guid instanceId) : base(document)
        {
            _partId = partId;
            _instanceId = instanceId;
            EffectModuleInstance? instance = Instance;
            EffectModuleSource? source = instance != null ? document.SourceOf(instance) : null;
            ModuleId = instance?.Module ?? string.Empty;
            FilePath = source?.FilePath;
            Stage = source?.Stage;
            Reads = source == null ? string.Empty : string.Join(", ", source.Reads.Where(r => !source.Writes.Contains(r)));
            Writes = source == null ? string.Empty : string.Join(", ", source.Writes);
            ParamCount = source?.Params.Count ?? 0;
            Sync();
        }

        private EffectModuleInstance? Instance => Document.FindModule(_partId, _instanceId);

        public override string Header => ModuleId;

        public override bool IsAlive => Instance != null;

        public string ModuleId { get; }

        public string? FilePath { get; }

        public EffectStage? Stage { get; }

        public bool IsMissing => FilePath == null;

        public string Reads { get; }

        public string Writes { get; }

        /// <summary>パラメータの数(編集はスタックの行の中で行う)。</summary>
        public int ParamCount { get; }

        protected override void OnSync()
        {
        }
    }

    /// <summary>ランプの制御点 1 つ。</summary>
    public sealed partial class EffectRampStopItem : ObservableObject
    {
        private readonly EffectParamEditor _owner;
        private bool _syncing;

        public EffectRampStopItem(EffectParamEditor owner, int index, EffectRampStop stop)
        {
            _owner = owner;
            Index = index;
            Sync(stop);
        }

        public int Index { get; }

        public int Dimension => _owner.RampDimension;

        [ObservableProperty] public partial double Time { get; set; }
        [ObservableProperty] public partial double X { get; set; }
        [ObservableProperty] public partial double Y { get; set; }
        [ObservableProperty] public partial double Z { get; set; }
        [ObservableProperty] public partial double W { get; set; }

        public void Sync(EffectRampStop stop)
        {
            _syncing = true;
            try
            {
                Time = stop.Time;
                X = stop.Value.X;
                Y = stop.Value.Y;
                Z = stop.Value.Z;
                W = stop.Value.W;
            }
            finally
            {
                _syncing = false;
            }
        }

        partial void OnTimeChanged(double value) => Push(s => s.Time = (float)Math.Clamp(value, 0.0, 1.0));
        partial void OnXChanged(double value) => Push(s => s.Value = Component(s.Value, 0, value));
        partial void OnYChanged(double value) => Push(s => s.Value = Component(s.Value, 1, value));
        partial void OnZChanged(double value) => Push(s => s.Value = Component(s.Value, 2, value));
        partial void OnWChanged(double value) => Push(s => s.Value = Component(s.Value, 3, value));

        private Vector4 Component(Vector4 v, int index, double value)
        {
            if (Dimension == 1)
            {
                return new Vector4((float)value); // FloatRamp は X だけを使うが、全成分に入れておく(TOML の読みと同じ)
            }
            v[index] = (float)value;
            return v;
        }

        private void Push(Action<EffectRampStop> edit)
        {
            if (!_syncing)
            {
                _owner.EditStop(Index, edit);
            }
        }

        [RelayCommand]
        private void Remove() => _owner.RemoveStop(Index);
    }

    /// <summary>
    /// パラメータ 1 つの編集子。値の出どころ(定数 / 乱数範囲 / Input)を選び、型に合った欄を出す。ランプは制御点の並び、
    /// Channel は Channel 名。上書きが無い = モジュールの既定値(薄く表示し、触ると上書きが作られる)。
    /// </summary>
    public sealed partial class EffectParamEditor : ObservableObject
    {
        private readonly EffectDocument _document;
        private readonly Guid _partId;
        private readonly Guid _instanceId;
        private bool _syncing;

        public EffectParamEditor(EffectDocument document, EffectFieldFactory fields, Guid partId, Guid instanceId, EffectModuleParam declaration)
        {
            _document = document;
            _partId = partId;
            _instanceId = instanceId;
            Declaration = declaration;
            if (EffectPropertyModel.HasValueField(declaration.Type))
            {
                // 定数(乱数範囲なら下限)と上限。部品は型と [LinearColor] で決まる(共通の詳細パネル)。
                ValueField = fields.Create(declaration.Name, declaration.Type, declaration.Display, declaration.Default,
                    () => Override?.Value ?? Declaration.Default,
                    v => _document.EditParam(_partId, _instanceId, Name, p => p.Value = v));
                MaxField = fields.Create(declaration.Name + " (max)", declaration.Type, declaration.Display, declaration.Default,
                    () => Override?.Max ?? Declaration.Default,
                    v => _document.EditParam(_partId, _instanceId, Name, p => p.Max = v));
            }
            if (IsColorRamp)
            {
                Gradient = new ColorGradient();
                Gradient.Changed += OnGradientChanged;
            }
            Sync();
        }

        public EffectModuleParam Declaration { get; }

        /// <summary>定数(乱数範囲なら下限)の欄。ランプ / Channel は null。</summary>
        public EffectValueField? ValueField { get; }

        /// <summary>乱数範囲の上限の欄。</summary>
        public EffectValueField? MaxField { get; }

        public bool IsColorRamp => Declaration.Type == EffectValueType.ColorRamp;

        /// <summary>ColorRamp のグラデーション(制御点と同じ中身。<see cref="EffectRampGradient"/>)。</summary>
        public ColorGradient? Gradient { get; }

        public string Name => Declaration.Name;

        public string TypeName => EffectTypes.SlangName(Declaration.Type);

        public int Dimension => EffectTypes.ComponentCount(Declaration.Type);

        public int RampDimension => Declaration.Type == EffectValueType.FloatRamp ? 1 : 4;

        public bool IsRamp => EffectTypes.IsRamp(Declaration.Type);

        public bool IsChannel => Declaration.Type == EffectValueType.Channel;

        public bool IsBool => Declaration.Type == EffectValueType.Bool;

        public bool IsInteger => Declaration.Type is EffectValueType.Int or EffectValueType.Uint;

        /// <summary>数値の欄を出す型(ランプ / Channel / bool 以外)。</summary>
        public bool IsNumeric => !IsRamp && !IsChannel && !IsBool;

        public IReadOnlyList<EffectParamSource> SourceChoices { get; } = Enum.GetValues<EffectParamSource>();

        public IReadOnlyList<EffectInputCapture> CaptureChoices { get; } = Enum.GetValues<EffectInputCapture>();

        public IReadOnlyList<string> InputChoices => _document.Asset.Inputs.Select(i => i.Name).ToList();

        public IReadOnlyList<string> ChannelChoices => _document.Asset.Channels.Select(c => c.Name).ToList();

        public ObservableCollection<EffectRampStopItem> Stops { get; } = new();

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(Tip))]
        public partial bool IsOverridden { get; set; }

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(ShowsValue), nameof(ShowsRange), nameof(ShowsValueOrRange), nameof(IsInput), nameof(InputSummary))]
        public partial EffectParamSource Source { get; set; }

        /// <summary>1 つの値の欄を出す(定数。bool は乱数範囲でも 1 つ)。</summary>
        public bool ShowsValue => ValueField != null && (Source == EffectParamSource.Constant || IsBool && Source == EffectParamSource.RandomRange);

        /// <summary>乱数範囲(下限と上限の 2 つの欄。行の値の列に「min – max」で並べ、入らなければ折り返す)。</summary>
        public bool ShowsRange => ValueField != null && !IsBool && Source == EffectParamSource.RandomRange;

        public bool ShowsValueOrRange => ShowsValue || ShowsRange;

        public bool IsInput => !IsRamp && !IsChannel && Source == EffectParamSource.Input;
        public bool CanChooseSource => !IsRamp && !IsChannel;

        /// <summary>乱数範囲を選べる型(数値。bool / ランプ / Channel は選べない)。</summary>
        public bool CanUseRange => IsNumeric;

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(InputSummary))]
        public partial string? InputName { get; set; }

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(InputSummary))]
        public partial EffectInputCapture Capture { get; set; }

        /// <summary>Input に結び付いているときの値の列の札(「→ Strength (Birth)」)。</summary>
        public string InputSummary => string.IsNullOrEmpty(InputName)
            ? "→ (choose an input)"
            : Capture == EffectInputCapture.Default ? $"→ {InputName}" : $"→ {InputName} ({Capture})";

        /// <summary>名前のツールチップ(型と、既定値のままか)。</summary>
        public string Tip => IsOverridden ? $"{Name} : {TypeName}" : $"{Name} : {TypeName} (module default)";

        /// <summary>ランプの編集子を行の下に開いているか。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(RampSummary), nameof(ShowsRampEditor))]
        public partial bool IsRampOpen { get; set; }

        public bool ShowsRampEditor => IsRamp && IsRampOpen;

        /// <summary>ランプの行の要約(押すと下に編集子が開く)。</summary>
        public string RampSummary => (Stops.Count == 0 ? "module default" : $"{Stops.Count} keys") + (IsRampOpen ? "  ▾" : "  ▸");

        /// <summary>値の出どころを選ぶ(行の「⋯」メニュー)。Input は <see cref="BindInput"/>。</summary>
        public void ChooseSource(EffectParamSource source) => Source = source;

        /// <summary>Input に結び付ける(出どころと Input 名を 1 回の編集で)。</summary>
        public void BindInput(string input) => Edit(p =>
        {
            p.Source = EffectParamSource.Input;
            p.Input = input;
        });
        [ObservableProperty] public partial string? ChannelName { get; set; }

        private EffectParamValue? Override =>
            _document.FindModule(_partId, _instanceId)?.Params.FirstOrDefault(p => p.Name == Name);

        public void Sync()
        {
            _syncing = true;
            try
            {
                EffectParamValue? value = Override;
                IsOverridden = value != null;
                Source = value?.Source ?? EffectParamSource.Constant;
                InputName = value?.Input;
                Capture = value?.Capture ?? EffectInputCapture.Default;
                ChannelName = value?.Channel;
                ValueField?.Refresh();
                MaxField?.Refresh();
                SyncGradient(value);

                List<EffectRampStop> stops = value?.Stops.OrderBy(s => s.Time).ToList() ?? new List<EffectRampStop>();
                if (Stops.Count == stops.Count)
                {
                    for (int i = 0; i < stops.Count; i++)
                    {
                        Stops[i].Sync(stops[i]);
                    }
                }
                else
                {
                    Stops.Clear();
                    for (int i = 0; i < stops.Count; i++)
                    {
                        Stops.Add(new EffectRampStopItem(this, i, stops[i]));
                    }
                }
                OnPropertyChanged(nameof(InputChoices));
                OnPropertyChanged(nameof(ChannelChoices));
                OnPropertyChanged(nameof(HasDefaultRamp));
                OnPropertyChanged(nameof(RampSummary));
            }
            finally
            {
                _syncing = false;
            }
        }

        /// <summary>制御点 → グラデーション(同じ中身なら作り直さない = 選択中のストップを保つ)。</summary>
        private void SyncGradient(EffectParamValue? value)
        {
            if (Gradient == null)
            {
                return;
            }
            List<EffectRampStop> stops = value?.Stops.OrderBy(s => s.Time).ToList() ?? new List<EffectRampStop>();
            if (stops.Count > 0 && EffectRampGradient.SameStops(stops, EffectRampGradient.ToStops(Gradient)))
            {
                return;
            }
            Gradient.Restore(EffectRampGradient.ToGradient(stops, EffectModuleParser.DefaultFor(Declaration.Type)));
        }

        /// <summary>グラデーションの編集 → 制御点(ランプは線形補間だけ。ステップ補間を選ばれたら線形へ戻す)。</summary>
        private void OnGradientChanged(GradientStopRef? _)
        {
            if (_syncing || Gradient == null)
            {
                return;
            }
            if (Gradient.Interpolation != GradientInterpolation.Linear)
            {
                _syncing = true;
                try
                {
                    Gradient.Interpolation = GradientInterpolation.Linear;
                }
                finally
                {
                    _syncing = false;
                }
            }
            List<EffectRampStop> stops = EffectRampGradient.ToStops(Gradient);
            Edit(p => p.Stops = stops);
        }

        /// <summary>ランプの上書きが無い(= モジュールの既定のランプを使う)。</summary>
        public bool HasDefaultRamp => IsRamp && Stops.Count == 0;

        private void Edit(Action<EffectParamValue> edit)
        {
            if (_syncing)
            {
                return;
            }
            _document.EditParam(_partId, _instanceId, Name, edit);
        }

        partial void OnSourceChanged(EffectParamSource value)
        {
            Edit(p =>
            {
                p.Source = value;
                if (value == EffectParamSource.Input && string.IsNullOrEmpty(p.Input) && _document.Asset.Inputs.Count > 0)
                {
                    p.Input = _document.Asset.Inputs[0].Name;
                }
            });
        }

        partial void OnInputNameChanged(string? value) => Edit(p => p.Input = value ?? string.Empty);
        partial void OnCaptureChanged(EffectInputCapture value) => Edit(p => p.Capture = value);
        partial void OnChannelNameChanged(string? value) => Edit(p => p.Channel = value ?? string.Empty);

        internal void EditStop(int index, Action<EffectRampStop> edit) => Edit(p =>
        {
            List<EffectRampStop> ordered = p.Stops.OrderBy(s => s.Time).ToList();
            if (index < ordered.Count)
            {
                edit(ordered[index]);
            }
        });

        internal void RemoveStop(int index) => Edit(p =>
        {
            List<EffectRampStop> ordered = p.Stops.OrderBy(s => s.Time).ToList();
            if (index < ordered.Count)
            {
                p.Stops.Remove(ordered[index]);
            }
        });

        /// <summary>制御点を足す。上書きが無ければ 0 と 1 の 2 点(白・不透明)から始める。</summary>
        [RelayCommand]
        private void AddStop() => Edit(p =>
        {
            if (p.Stops.Count == 0)
            {
                p.Stops.Add(new EffectRampStop { Time = 0f, Value = new Vector4(1f) });
                p.Stops.Add(new EffectRampStop { Time = 1f, Value = new Vector4(1f) });
                return;
            }
            EffectRampStop last = p.Stops.OrderBy(s => s.Time).Last();
            p.Stops.Add(new EffectRampStop { Time = Math.Min(1f, last.Time + 0.1f), Value = last.Value });
        });

        [RelayCommand]
        private void Reset() => _document.ResetParam(_partId, _instanceId, Name);
    }
}
