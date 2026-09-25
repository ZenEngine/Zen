using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Mathematics;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>参照先の Input 1 つへ渡す値の出どころ(画面の選択肢。Default = 結び付けなし = 参照先の既定値)。</summary>
    public enum EffectReferenceInputChoice
    {
        Default,
        Constant,
        ParentInput,
    }

    /// <summary>参照先の Input 1 つの結び付けの編集子。</summary>
    public sealed partial class EffectReferenceInputItem : ObservableObject
    {
        private readonly EffectDocument _document;
        private readonly Guid _referenceId;
        private bool _syncing;

        public EffectReferenceInputItem(EffectDocument document, Guid referenceId, EffectInput declaration)
        {
            _document = document;
            _referenceId = referenceId;
            Declaration = declaration;
        }

        /// <summary>参照先の Input の宣言(名前・型・既定値)。</summary>
        public EffectInput Declaration { get; }

        public string Name => Declaration.Name;

        public string TypeName => EffectTypes.SlangName(Declaration.Type);

        public int Dimension => EffectTypes.ComponentCount(Declaration.Type);

        public bool IsInteger => Declaration.Type is EffectValueType.Int or EffectValueType.Uint or EffectValueType.Bool;

        public IReadOnlyList<EffectReferenceInputChoice> SourceChoices { get; } = Enum.GetValues<EffectReferenceInputChoice>();

        /// <summary>結び付けられる親の Input(型が同じもの)。</summary>
        public IReadOnlyList<string> ParentInputChoices =>
            _document.Asset.Inputs.Where(i => i.Type == Declaration.Type).Select(i => i.Name).ToList();

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(IsConstant), nameof(IsParentInput), nameof(IsDefault))]
        public partial EffectReferenceInputChoice Source { get; set; }

        public bool IsConstant => Source == EffectReferenceInputChoice.Constant;
        public bool IsParentInput => Source == EffectReferenceInputChoice.ParentInput;
        public bool IsDefault => Source == EffectReferenceInputChoice.Default;

        [ObservableProperty] public partial double X { get; set; }
        [ObservableProperty] public partial double Y { get; set; }
        [ObservableProperty] public partial double Z { get; set; }
        [ObservableProperty] public partial double W { get; set; }
        [ObservableProperty] public partial string? ParentInput { get; set; }

        public void Sync(EffectReference reference)
        {
            _syncing = true;
            try
            {
                EffectReferenceInput? binding = reference.Inputs.FirstOrDefault(i => i.Name == Name);
                Source = binding == null ? EffectReferenceInputChoice.Default
                    : binding.Source == EffectReferenceInputSource.Input ? EffectReferenceInputChoice.ParentInput
                    : EffectReferenceInputChoice.Constant;
                Vector4 v = binding is { Source: EffectReferenceInputSource.Constant } ? binding.Value : Declaration.Default;
                X = v.X; Y = v.Y; Z = v.Z; W = v.W;
                ParentInput = binding?.Input;
                OnPropertyChanged(nameof(ParentInputChoices));
            }
            finally
            {
                _syncing = false;
            }
        }

        partial void OnSourceChanged(EffectReferenceInputChoice value)
        {
            if (_syncing)
            {
                return;
            }
            if (value == EffectReferenceInputChoice.Default)
            {
                _document.ResetReferenceInput(_referenceId, Name);
                return;
            }
            _document.EditReferenceInput(_referenceId, Name, b =>
            {
                if (value == EffectReferenceInputChoice.Constant)
                {
                    b.Source = EffectReferenceInputSource.Constant;
                    b.Value = Declaration.Default; // 参照先の既定値から始める
                    return;
                }
                b.Source = EffectReferenceInputSource.Input;
                if (string.IsNullOrEmpty(b.Input))
                {
                    b.Input = ParentInputChoices.FirstOrDefault() ?? string.Empty;
                }
            });
        }

        partial void OnXChanged(double value) => SetComponent(0, value);
        partial void OnYChanged(double value) => SetComponent(1, value);
        partial void OnZChanged(double value) => SetComponent(2, value);
        partial void OnWChanged(double value) => SetComponent(3, value);

        private void SetComponent(int index, double value)
        {
            if (_syncing || Source != EffectReferenceInputChoice.Constant)
            {
                return;
            }
            _document.EditReferenceInput(_referenceId, Name, b =>
            {
                Vector4 v = b.Value;
                v[index] = (float)value;
                b.Value = v;
            });
        }

        partial void OnParentInputChanged(string? value)
        {
            if (!_syncing && Source == EffectReferenceInputChoice.ParentInput)
            {
                _document.EditReferenceInput(_referenceId, Name, b => b.Input = value ?? string.Empty);
            }
        }
    }

    /// <summary>
    /// 参照の詳細(EffectSystem.md §1-1): 参照先・配置(位置 / 回転 / スケール)・参照先の Input の結び付け・切り離し。
    /// 参照先の中身(モジュール・値)はここでは変えない(参照先を開いて直すか、切り離す)。
    /// </summary>
    public sealed partial class EffectReferenceDetails : EffectDetails
    {
        private readonly Guid _referenceId;
        private AssetId _resolvedFor;
        private EffectReferenceTarget? _target;

        public EffectReferenceDetails(EffectDocument document, Guid referenceId) : base(document)
        {
            _referenceId = referenceId;
            Sync();
        }

        private EffectReference? Reference => Document.FindReference(_referenceId);

        public override string Header => "Reference";

        public override bool IsAlive => Reference != null;

        [ObservableProperty] public partial string Name { get; set; } = string.Empty;
        [ObservableProperty] public partial bool Enabled { get; set; }

        /// <summary>参照先の Effect(保存済みのソースを読む。編集中の未保存の内容は保存するまで映らない)。</summary>
        [ObservableProperty] public partial AssetId EffectId { get; set; }

        [ObservableProperty] public partial double PositionX { get; set; }
        [ObservableProperty] public partial double PositionY { get; set; }
        [ObservableProperty] public partial double PositionZ { get; set; }
        [ObservableProperty] public partial double RotationX { get; set; }
        [ObservableProperty] public partial double RotationY { get; set; }
        [ObservableProperty] public partial double RotationZ { get; set; }
        [ObservableProperty] public partial double Scale { get; set; }

        /// <summary>参照先の要約(Part の数など)か、読めない理由。</summary>
        [ObservableProperty] public partial string TargetSummary { get; set; } = string.Empty;

        /// <summary>切り離しの結果(できなかった理由)。</summary>
        [ObservableProperty] public partial string DetachStatus { get; set; } = string.Empty;

        public ObservableCollection<EffectReferenceInputItem> Inputs { get; } = new();

        public bool HasInputs => Inputs.Count > 0;

        protected override void OnSync()
        {
            if (Reference is not { } r)
            {
                return;
            }
            Name = r.Name;
            Enabled = r.Enabled;
            EffectId = r.Effect;
            PositionX = r.Position.X; PositionY = r.Position.Y; PositionZ = r.Position.Z;
            RotationX = r.Rotation.X; RotationY = r.Rotation.Y; RotationZ = r.Rotation.Z;
            Scale = r.Scale;

            if (_resolvedFor != r.Effect || _target == null)
            {
                _resolvedFor = r.Effect;
                _target = Document.ResolveReference(r); // 参照先が変わったときだけ読む(ディスク)
                Inputs.Clear();
                if (_target != null)
                {
                    foreach (EffectInput input in _target.Asset.Inputs)
                    {
                        Inputs.Add(new EffectReferenceInputItem(Document, _referenceId, input));
                    }
                }
                OnPropertyChanged(nameof(HasInputs));
            }
            TargetSummary = !r.Effect.IsValid ? "Pick an effect to reference."
                : _target == null ? "The referenced effect cannot be read (deleted, or not an effect)."
                : $"{_target.Name} · {_target.Asset.Parts.Count(p => p.Enabled)} part(s)"
                    + (_target.Asset.Channels.Count > 0 ? $" · {_target.Asset.Channels.Count} channel(s) (kept separate per reference)" : string.Empty);
            foreach (EffectReferenceInputItem item in Inputs)
            {
                item.Sync(r);
            }
        }

        private void Edit(Action<EffectReference> edit)
        {
            if (!Syncing && Reference != null)
            {
                Document.EditReference(_referenceId, edit);
            }
        }

        partial void OnNameChanged(string value)
        {
            string trimmed = value.Trim();
            if (trimmed.Length > 0)
            {
                Edit(r => r.Name = trimmed);
            }
        }

        partial void OnEnabledChanged(bool value) => Edit(r => r.Enabled = value);
        partial void OnEffectIdChanged(AssetId value) => Edit(r => r.Effect = value);
        partial void OnPositionXChanged(double value) => Edit(r => r.Position = new Vector3((float)value, r.Position.Y, r.Position.Z));
        partial void OnPositionYChanged(double value) => Edit(r => r.Position = new Vector3(r.Position.X, (float)value, r.Position.Z));
        partial void OnPositionZChanged(double value) => Edit(r => r.Position = new Vector3(r.Position.X, r.Position.Y, (float)value));
        partial void OnRotationXChanged(double value) => Edit(r => r.Rotation = new Vector3((float)value, r.Rotation.Y, r.Rotation.Z));
        partial void OnRotationYChanged(double value) => Edit(r => r.Rotation = new Vector3(r.Rotation.X, (float)value, r.Rotation.Z));
        partial void OnRotationZChanged(double value) => Edit(r => r.Rotation = new Vector3(r.Rotation.X, r.Rotation.Y, (float)value));
        partial void OnScaleChanged(double value) => Edit(r => r.Scale = (float)Math.Max(0.001, value));

        /// <summary>参照先の Part をこの Effect へコピーして参照を外す(Undo 1 件)。</summary>
        [RelayCommand]
        private void Detach()
        {
            if (Reference == null)
            {
                return;
            }
            DetachStatus = Document.DetachReference(_referenceId, out string? reason) ? string.Empty : reason ?? "Could not detach.";
        }
    }
}
