using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.EffectEditor.Properties;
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

    /// <summary>参照先の Input 1 つの結び付けの編集子。定数の欄は共通の詳細パネルの部品(参照先の Input の型と見せ方)。</summary>
    public sealed partial class EffectReferenceInputItem : ObservableObject
    {
        private readonly EffectDocument _document;
        private readonly Guid _referenceId;
        private bool _syncing;

        public EffectReferenceInputItem(EffectDocument document, EffectFieldFactory fields, Guid referenceId, EffectInput declaration)
        {
            _document = document;
            _referenceId = referenceId;
            Declaration = declaration;
            ValueField = fields.Create(declaration.Name, declaration.Type, declaration.Display, declaration.Default,
                () => Binding is { Source: EffectReferenceInputSource.Constant } b ? b.Value : Declaration.Default,
                v => _document.EditReferenceInput(_referenceId, Name, b => b.Value = v));
        }

        /// <summary>参照先の Input の宣言(名前・型・既定値・見せ方)。</summary>
        public EffectInput Declaration { get; }

        /// <summary>定数の欄。</summary>
        public EffectValueField ValueField { get; }

        public string Name => Declaration.Name;

        public string TypeName => EffectTypes.SlangName(Declaration.Type);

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

        [ObservableProperty] public partial string? ParentInput { get; set; }

        private EffectReferenceInput? Binding => _document.FindReference(_referenceId)?.Inputs.FirstOrDefault(i => i.Name == Name);

        public void Sync(EffectReference reference)
        {
            _syncing = true;
            try
            {
                EffectReferenceInput? binding = reference.Inputs.FirstOrDefault(i => i.Name == Name);
                Source = binding == null ? EffectReferenceInputChoice.Default
                    : binding.Source == EffectReferenceInputSource.Input ? EffectReferenceInputChoice.ParentInput
                    : EffectReferenceInputChoice.Constant;
                ParentInput = binding?.Input;
                ValueField.Refresh();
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
        private readonly EffectFieldFactory _fields;
        private AssetId _resolvedFor;
        private EffectReferenceTarget? _target;

        public EffectReferenceDetails(EffectDocument document, EffectFieldFactory fields, Guid referenceId) : base(document)
        {
            _referenceId = referenceId;
            _fields = fields;
            // 配置も共通の詳細パネルの部品(位置 / 回転 = VectorBox、スケール = 数値)。
            PositionField = fields.Create("Position", EffectValueType.Float3, EffectValueDisplay.Value, default,
                () => Reference is { } r ? new Vector4(r.Position.X, r.Position.Y, r.Position.Z, 0f) : default,
                v => Document.EditReference(_referenceId, r => r.Position = new Vector3(v.X, v.Y, v.Z)));
            RotationField = fields.Create("Rotation", EffectValueType.Float3, EffectValueDisplay.Value, default,
                () => Reference is { } r ? new Vector4(r.Rotation.X, r.Rotation.Y, r.Rotation.Z, 0f) : default,
                v => Document.EditReference(_referenceId, r => r.Rotation = new Vector3(v.X, v.Y, v.Z)));
            ScaleField = fields.Create("Scale", EffectValueType.Float, EffectValueDisplay.Value, new Vector4(1f, 0f, 0f, 0f),
                () => new Vector4(Reference?.Scale ?? 1f, 0f, 0f, 0f),
                v => Document.EditReference(_referenceId, r => r.Scale = Math.Max(0.001f, v.X)));
            Sync();
        }

        public EffectValueField PositionField { get; }

        public EffectValueField RotationField { get; }

        public EffectValueField ScaleField { get; }

        private EffectReference? Reference => Document.FindReference(_referenceId);

        public Guid ReferenceId => _referenceId;

        public override string Header => "Reference";

        public override bool IsAlive => Reference != null;

        [ObservableProperty] public partial string Name { get; set; } = string.Empty;
        [ObservableProperty] public partial bool Enabled { get; set; }

        /// <summary>参照先の Effect(保存済みのソースを読む。編集中の未保存の内容は保存するまで映らない)。</summary>
        [ObservableProperty] public partial AssetId EffectId { get; set; }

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
            PositionField.Refresh();
            RotationField.Refresh();
            ScaleField.Refresh();

            if (_resolvedFor != r.Effect || _target == null)
            {
                _resolvedFor = r.Effect;
                _target = Document.ResolveReference(r); // 参照先が変わったときだけ読む(ディスク)
                Inputs.Clear();
                if (_target != null)
                {
                    foreach (EffectInput input in _target.Asset.Inputs)
                    {
                        Inputs.Add(new EffectReferenceInputItem(Document, _fields, _referenceId, input));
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
