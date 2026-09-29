using System;
using System.Collections.ObjectModel;
using System.Linq;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Effect;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.Properties;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>スタックの欄(Part の中の区切り)。</summary>
    public enum EffectLane
    {
        Spawn,
        Init,
        Update,
        Evaluate,
        Unknown,
        Look,
    }

    /// <summary>
    /// スタック(左の列)の 1 行。平らな列で並べ、行の種類ごとにテンプレートを切り替える(木にしない = 行の位置が安定し、
    /// Part の開閉だけで済む)。<see cref="Key"/> は作り直しても同じ行を指す(選択の保持に使う)。
    /// </summary>
    public abstract partial class EffectStackNode : ObservableObject
    {
        protected EffectStackNode(EffectDocument document) => Document = document;

        public EffectDocument Document { get; }

        public abstract string Key { get; }

        /// <summary>行に出す文字。</summary>
        public abstract string Title { get; }

        /// <summary>この行に診断(エラー / 警告)が付いているか(行の印)。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(HasError), nameof(HasWarning))]
        public partial EffectDiagnosticMark Mark { get; set; }

        public bool HasError => Mark == EffectDiagnosticMark.Error;

        public bool HasWarning => Mark == EffectDiagnosticMark.Warning;

        [ObservableProperty]
        public partial bool IsSelected { get; set; }
    }

    public enum EffectDiagnosticMark
    {
        None,
        Warning,
        Error,
    }

    /// <summary>先頭の「Effect」行(Inputs / Channels / bounds)。</summary>
    public sealed class EffectRootNode : EffectStackNode
    {
        public EffectRootNode(EffectDocument document) : base(document) { }

        public override string Key => "root";

        public override string Title => "Effect";

        public string Summary
        {
            get
            {
                EffectAsset a = Document.Asset;
                string inputs = a.Inputs.Count == 0 ? "no inputs" : $"{a.Inputs.Count} input(s)";
                string channels = a.Channels.Count == 0 ? string.Empty : $" · {a.Channels.Count} channel(s)";
                return inputs + channels;
            }
        }
    }

    /// <summary>Part の見出し行(有効 / 名前 / 容量)。</summary>
    public sealed partial class EffectPartNode : EffectStackNode
    {
        private readonly EffectPreviewVisibility? _visibility;

        public EffectPartNode(EffectDocument document, EffectPart part, int index, EffectPreviewVisibility? visibility = null) : base(document)
        {
            Part = part;
            Index = index;
            _visibility = visibility;
        }

        public EffectPart Part { get; }

        public int Index { get; }

        /// <summary>プレビューで隠す(保存されない。シミュレーションは続く)。</summary>
        public bool IsHidden
        {
            get => _visibility?.IsHidden(Part.Id) ?? false;
            set => _visibility?.SetHidden(Part.Id, value);
        }

        /// <summary>プレビューでこれだけ描く。</summary>
        public bool IsSolo
        {
            get => _visibility?.IsSolo(Part.Id) ?? false;
            set => _visibility?.SetSolo(Part.Id, value);
        }

        /// <summary>Hide / Solo が変わった(他の行の操作でも変わる)。</summary>
        public void NotifyVisibilityChanged()
        {
            OnPropertyChanged(nameof(IsHidden));
            OnPropertyChanged(nameof(IsSolo));
        }

        public override string Key => $"part:{Part.Id}";

        public override string Title => Part.Name;

        public string Summary => $"{Part.Capacity} max";

        public bool IsEnabled
        {
            get => Part.Enabled;
            set
            {
                if (value != Part.Enabled)
                {
                    Document.SetPartEnabled(Part.Id, value);
                }
            }
        }

        [ObservableProperty]
        public partial bool IsExpanded { get; set; } = true;
    }

    /// <summary>別 Effect の参照の行(EffectSystem.md §1-1。有効 / 名前 / 参照先)。</summary>
    public sealed class EffectReferenceNode : EffectStackNode
    {
        private readonly EffectPreviewVisibility? _visibility;

        public EffectReferenceNode(EffectDocument document, EffectReference reference, string target, EffectPreviewVisibility? visibility = null)
            : base(document)
        {
            _visibility = visibility;
            Reference = reference;
            Target = target;
        }

        public EffectReference Reference { get; }

        /// <summary>参照先の名前(読めなければ理由)。</summary>
        public string Target { get; }

        public override string Key => $"reference:{Reference.Id}";

        /// <summary>プレビューで隠す(この参照から展開した Part 全部。保存されない)。</summary>
        public bool IsHidden
        {
            get => _visibility?.IsHidden(Reference.Id) ?? false;
            set => _visibility?.SetHidden(Reference.Id, value);
        }

        public bool IsSolo
        {
            get => _visibility?.IsSolo(Reference.Id) ?? false;
            set => _visibility?.SetSolo(Reference.Id, value);
        }

        public void NotifyVisibilityChanged()
        {
            OnPropertyChanged(nameof(IsHidden));
            OnPropertyChanged(nameof(IsSolo));
        }

        public override string Title => Reference.Name;

        public string Summary => Target;

        public bool IsEnabled
        {
            get => Reference.Enabled;
            set
            {
                if (value != Reference.Enabled)
                {
                    Document.EditReference(Reference.Id, r => r.Enabled = value);
                }
            }
        }
    }

    /// <summary>欄の見出し(「生まれたとき」など)。追加ボタンを持つ。</summary>
    public sealed class EffectLaneNode : EffectStackNode
    {
        public EffectLaneNode(EffectDocument document, EffectPart part, EffectLane lane, int count) : base(document)
        {
            Part = part;
            Lane = lane;
            Count = count;
        }

        public EffectPart Part { get; }

        public EffectLane Lane { get; }

        public int Count { get; }

        public override string Key => $"lane:{Part.Id}:{Lane}";

        /// <summary>欄の名前は「いつ動くか」で書く(Init / Update / Evaluate の区別は内部で正確に、画面は簡潔に)。</summary>
        public override string Title => Lane switch
        {
            EffectLane.Spawn => "Spawn",
            EffectLane.Init => "On birth",
            EffectLane.Update => "Every frame",
            EffectLane.Evaluate => "Display",
            EffectLane.Look => "Look",
            _ => "Unknown modules",
        };

        public string Tip => Lane switch
        {
            EffectLane.Spawn => "When particles are born",
            EffectLane.Init => "Runs once when a particle is born (Init modules)",
            EffectLane.Update => "Runs every frame and changes the particle's state (Update modules)",
            EffectLane.Evaluate => "Computes display values from the state; never fed back (Evaluate modules)",
            EffectLane.Look => "How the particles are drawn (one or more renderers; top draws first)",
            _ => "Modules that could not be found in the library",
        };

        public bool CanAdd => Lane is EffectLane.Spawn or EffectLane.Init or EffectLane.Update or EffectLane.Evaluate or EffectLane.Look;

        public EffectStage? Stage => Lane switch
        {
            EffectLane.Init => EffectStage.Init,
            EffectLane.Update => EffectStage.Update,
            EffectLane.Evaluate => EffectStage.Evaluate,
            _ => null,
        };
    }

    /// <summary>spawner 1 つ。</summary>
    public sealed class EffectSpawnerNode : EffectStackNode
    {
        public EffectSpawnerNode(EffectDocument document, EffectPart part, EffectSpawner spawner) : base(document)
        {
            Part = part;
            Spawner = spawner;
        }

        public EffectPart Part { get; }

        public EffectSpawner Spawner { get; }

        public override string Key => $"spawn:{Spawner.Id}";

        public override string Title => Spawner.Kind switch
        {
            EffectSpawnerKind.Rate => $"Rate  {Spawner.Rate:0.##}/s",
            EffectSpawnerKind.Burst => Spawner.Interval > 0f
                ? $"Burst  {Spawner.Count} every {Spawner.Interval:0.##}s"
                : $"Burst  {Spawner.Count} at {Spawner.Time:0.##}s",
            EffectSpawnerKind.PerDistance => $"Per distance  {Spawner.Spacing:0.###}m",
            _ => $"From channel  {Spawner.Channel} ×{Spawner.Count}",
        };

        public bool IsEnabled
        {
            get => Spawner.Enabled;
            set
            {
                if (value != Spawner.Enabled)
                {
                    Document.EditSpawner(Part.Id, Spawner.Id, s => s.Enabled = value);
                }
            }
        }
    }

    /// <summary>
    /// モジュールの行。開くとパラメータを行の中に並べる(1 列のインスペクター。値の欄は共通の詳細パネルの部品)。
    /// パラメータの編集子は開いたときに作る。
    /// </summary>
    public sealed partial class EffectModuleNode : EffectStackNode
    {
        private readonly EffectFieldFactory _fields;

        public EffectModuleNode(EffectDocument document, EffectFieldFactory fields, EffectPart part, EffectModuleInstance instance,
            bool expanded) : base(document)
        {
            _fields = fields;
            Part = part;
            Instance = instance;
            Source = document.SourceOf(instance);
            IsExpanded = expanded;
        }

        /// <summary>パラメータ(開いている間だけ中身がある)。</summary>
        public ObservableCollection<EffectParamEditor> Params { get; } = new();

        public bool HasParams => Source is { Params.Count: > 0 };

        /// <summary>行の中にパラメータを出しているか。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(ShowsParams))]
        public partial bool IsExpanded { get; set; }

        public bool ShowsParams => IsExpanded && HasParams;

        partial void OnIsExpandedChanged(bool value)
        {
            if (value && Params.Count == 0 && Source != null)
            {
                foreach (EffectModuleParam param in Source.Params)
                {
                    Params.Add(new EffectParamEditor(Document, _fields, Part.Id, Instance.Id, param));
                }
            }
        }

        /// <summary>Document が変わった → 開いているパラメータを読み直す(行は作り直さない)。</summary>
        public void SyncParams()
        {
            foreach (EffectParamEditor param in Params)
            {
                param.Sync();
            }
            OnPropertyChanged(nameof(Summary));
        }

        public EffectPart Part { get; }

        public EffectModuleInstance Instance { get; }

        public EffectModuleSource? Source { get; }

        public override string Key => $"module:{Instance.Id}";

        /// <summary>メニューのパスの最後(「Forces/Gravity」なら Gravity)。見つからないモジュールは id のまま。</summary>
        public override string Title => Source == null ? Instance.Module : Source.Menu.Split('/').Last();

        /// <summary>名前のツールチップ: モジュールの id とファイル(どのソースか知りたいときだけ見る情報なので詳細パネルには出さない)。</summary>
        public string Tip => Source == null
            ? $"{Instance.Module} (not found in the library)"
            : $"{Instance.Module}\n{ZenEditor.Effect.Modules.EffectModuleLibrary.DisplayPath(Source.FilePath)}";

        /// <summary>上書きしているパラメータの数(行の右に薄く出す)。</summary>
        public string Summary => Instance.Params.Count == 0 ? string.Empty : $"{Instance.Params.Count} set";

        public bool IsEnabled
        {
            get => Instance.Enabled;
            set
            {
                if (value != Instance.Enabled)
                {
                    Document.SetModuleEnabled(Part.Id, Instance.Id, value);
                }
            }
        }
    }

    /// <summary>Renderer の行(Look 欄。Part の粒を描く方法 1 つ。並び = 描画順)。</summary>
    public sealed class EffectRendererNode : EffectStackNode
    {
        public EffectRendererNode(EffectDocument document, EffectPart part, EffectRenderer renderer) : base(document)
        {
            Part = part;
            Renderer = renderer;
        }

        public EffectPart Part { get; }

        public EffectRenderer Renderer { get; }

        public override string Key => $"renderer:{Renderer.Id}";

        public override string Title
        {
            get
            {
                string material = Renderer.Material.IsValid ? ", material" : string.Empty;
                string lit = Renderer.Lighting != EffectLightingMode.Unlit ? ", lit" : string.Empty;
                if (Renderer.Kind == EffectRendererKind.WaterDisplacement)
                {
                    string profile = Renderer.WaterProfile == EffectWaterProfile.Ring ? "ring" : "bump";
                    string foam = Renderer.WaterFoam != 0f ? $", foam {Renderer.WaterFoam:0.##}" : string.Empty;
                    return $"Water displacement ({profile}, {Renderer.WaterAmplitude:0.###} m{foam})";
                }
                if (Renderer.Kind == EffectRendererKind.Ribbon)
                {
                    return $"Ribbon (trail{material}{lit})";
                }
                if (Renderer.Kind == EffectRendererKind.Mesh)
                {
                    string orientation = Renderer.Orientation switch
                    {
                        EffectMeshOrientation.World => "world axes",
                        EffectMeshOrientation.Camera => "camera facing",
                        _ => "velocity aligned",
                    };
                    return Renderer.Mesh.IsValid ? $"Mesh ({orientation}{material}{lit})" : "Mesh (no mesh)";
                }
                string facing = Renderer.Facing == EffectSpriteFacing.Velocity ? "velocity aligned" : "camera facing";
                return $"Sprite ({facing}{material}{lit})";
            }
        }

        /// <summary>無効 = 描かない(シミュレーションは続く)。</summary>
        public bool IsEnabled
        {
            get => Renderer.Enabled;
            set
            {
                if (value != Renderer.Enabled)
                {
                    Document.EditRenderer(Part.Id, Renderer.Id, r => r.Enabled = value);
                }
            }
        }
    }

    internal static class EffectStackNodeExtensions
    {
        public static Guid? PartId(this EffectStackNode node) => node switch
        {
            EffectPartNode p => p.Part.Id,
            EffectLaneNode l => l.Part.Id,
            EffectSpawnerNode s => s.Part.Id,
            EffectModuleNode m => m.Part.Id,
            EffectRendererNode k => k.Part.Id,
            _ => null,
        };
    }
}
