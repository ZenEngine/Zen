using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Globalization;
using System.Linq;
using System.Windows.Input;
using Avalonia;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;

namespace ZenEditor.PlacementEditor.ViewModels
{
    /// <summary>ピン(コネクタ)の VM。<see cref="Anchor"/> は Nodify がレイアウト時に設定する。</summary>
    public sealed partial class PlacementConnectorViewModel : ObservableObject
    {
        public PlacementConnectorViewModel(PlacementNodeViewModel node, int pin, bool isInput, string title)
        {
            Node = node;
            Pin = pin;
            IsInput = isInput;
            Title = title;
        }

        public PlacementNodeViewModel Node { get; }
        /// <summary>入力ピン番号(出力は 0)。</summary>
        public int Pin { get; }
        public bool IsInput { get; }
        public string Title { get; }

        [ObservableProperty] public partial bool IsConnected { get; set; }
        [ObservableProperty] public partial Point Anchor { get; set; }
    }

    /// <summary>接続の VM。線は <c>Output.Anchor → Input.Anchor</c>。</summary>
    public sealed class PlacementConnectionViewModel
    {
        public PlacementConnectionViewModel(PlacementConnectorViewModel output, PlacementConnectorViewModel input, ICommand disconnect)
        {
            Output = output;
            Input = input;
            Disconnect = disconnect;
        }

        public PlacementConnectorViewModel Output { get; }
        public PlacementConnectorViewModel Input { get; }
        public ICommand Disconnect { get; }
    }

    /// <summary>パラメータ側パネルの 1 行(float か、WorldData/Distance の層 enum)。</summary>
    public sealed partial class PlacementParameterRow : ObservableObject
    {
        private readonly PlacementNodeViewModel _owner;
        private readonly int _index;

        public PlacementParameterRow(PlacementNodeViewModel owner, int index, string label, bool isLayer)
        {
            _owner = owner;
            _index = index;
            Label = label;
            IsLayer = isLayer;
        }

        public string Label { get; }
        public bool IsLayer { get; }
        public bool IsNumber => !IsLayer;

        public IReadOnlyList<PlacementWorldDataLayer> LayerChoices { get; } =
            Enum.GetValues<PlacementWorldDataLayer>().Where(l => l != PlacementWorldDataLayer.None).ToArray();

        public double Value
        {
            get => _owner.Model.Param(_index);
            set
            {
                if (Math.Abs(_owner.Model.Param(_index) - value) < 1e-9) return;
                _owner.SetParameter(_index, (float)value);
                OnPropertyChanged();
                OnPropertyChanged(nameof(Layer));
            }
        }

        /// <summary>モデル側が変わった(Undo 等)ときに表示を引き直す。</summary>
        internal void NotifyExternalChange()
        {
            OnPropertyChanged(nameof(Value));
            OnPropertyChanged(nameof(Layer));
        }

        public PlacementWorldDataLayer Layer
        {
            get
            {
                int v = (int)Math.Round(_owner.Model.Param(_index));
                return v >= 0 && v < (int)PlacementWorldDataLayer.None ? (PlacementWorldDataLayer)v : PlacementWorldDataLayer.Height;
            }
            set => Value = (int)value;
        }
    }

    /// <summary>ノードの VM。モデル <see cref="PlacementGraphNode"/> を Nodify 向けに橋渡しする。</summary>
    public sealed partial class PlacementNodeViewModel : ObservableObject
    {
        private static readonly IBrush InputBrush = new SolidColorBrush(Color.Parse("#3E6B8A"));
        private static readonly IBrush MathBrush = new SolidColorBrush(Color.Parse("#4F7A4A"));
        private static readonly IBrush ShapeBrush = new SolidColorBrush(Color.Parse("#7A6A3A"));
        private static readonly IBrush OutputBrush = new SolidColorBrush(Color.Parse("#8A3E3E"));

        public PlacementNodeViewModel(PlacementGraphNode model)
        {
            Model = model;
            Spec = PlacementNodeCatalog.Of(model.Kind);
            Title = Spec.DisplayName;
            Location = new Point(model.EditorX, model.EditorY);
            for (int i = 0; i < Spec.InputNames.Length; i++)
            {
                Input.Add(new PlacementConnectorViewModel(this, i, true, Spec.InputNames[i]));
            }
            if (Spec.HasOutput)
            {
                Output.Add(new PlacementConnectorViewModel(this, 0, false, "Out"));
            }
            for (int i = 0; i < Spec.ParameterNames.Length; i++)
            {
                Parameters.Add(new PlacementParameterRow(this, i, Spec.ParameterNames[i], Spec.HasLayerParameter && i == 0));
            }
        }

        public PlacementGraphNode Model { get; }
        public PlacementNodeSpec Spec { get; }
        public bool CanDelete => Model.Kind != PlacementNodeKind.Output;
        public bool HasParameters => Parameters.Count > 0 || Spec.HasCurve;
        public bool HasCurve => Spec.HasCurve;

        public IBrush HeaderBrush => Model.Kind switch
        {
            PlacementNodeKind.Output => OutputBrush,
            PlacementNodeKind.WorldData or PlacementNodeKind.Distance or PlacementNodeKind.ParentDistance
                or PlacementNodeKind.BiomeWeight or PlacementNodeKind.Const or PlacementNodeKind.Noise => InputBrush,
            PlacementNodeKind.Range or PlacementNodeKind.Curve or PlacementNodeKind.Remap or PlacementNodeKind.Smoothstep
                or PlacementNodeKind.Threshold or PlacementNodeKind.Invert => ShapeBrush,
            _ => MathBrush,
        };

        [ObservableProperty] public partial string Title { get; set; }

        /// <summary>エディタ上の位置。モデルの編集座標と双方向。</summary>
        [ObservableProperty] public partial Point Location { get; set; }

        partial void OnLocationChanged(Point value)
        {
            Model.EditorX = value.X;
            Model.EditorY = value.Y;
        }

        public ObservableCollection<PlacementConnectorViewModel> Input { get; } = new();
        public ObservableCollection<PlacementConnectorViewModel> Output { get; } = new();
        public ObservableCollection<PlacementParameterRow> Parameters { get; } = new();

        [ObservableProperty] public partial bool IsError { get; set; }
        [ObservableProperty] public partial string? ErrorMessage { get; set; }

        /// <summary>パラメータ/曲線が編集されたとき(グラフ VM が Undo・再コンパイル・dirty に繋ぐ)。引数 = (index, before, after)。</summary>
        public event Action<PlacementNodeViewModel, int, float, float>? ParameterEdited;
        public event Action<PlacementNodeViewModel, List<float>, List<float>>? CurveEdited;

        internal void SetParameter(int index, float value)
        {
            while (Model.Parameters.Count <= index) Model.Parameters.Add(0.0f);
            float before = Model.Parameters[index];
            Model.Parameters[index] = value;
            ParameterEdited?.Invoke(this, index, before, value);
        }

        /// <summary>Undo/Redo からの書き戻し(イベントを出さず表示だけ更新)。</summary>
        internal void RestoreParameter(int index, float value)
        {
            while (Model.Parameters.Count <= index) Model.Parameters.Add(0.0f);
            Model.Parameters[index] = value;
            RefreshParameters();
        }

        internal void RestoreCurve(List<float> points)
        {
            Model.CurvePoints.Clear();
            Model.CurvePoints.AddRange(points);
            OnPropertyChanged(nameof(CurveText));
        }

        /// <summary>モデルの値を側パネルへ引き直す(Undo/Redo・外部変更)。</summary>
        public void RefreshParameters()
        {
            foreach (PlacementParameterRow row in Parameters)
            {
                row.NotifyExternalChange();
            }
        }

        /// <summary>Curve ノードの (x, y) 対。"x,y; x,y; …" で編集する。</summary>
        public string CurveText
        {
            get
            {
                var parts = new List<string>();
                for (int i = 0; i + 1 < Model.CurvePoints.Count; i += 2)
                {
                    parts.Add(Model.CurvePoints[i].ToString("0.###", CultureInfo.InvariantCulture) + "," +
                              Model.CurvePoints[i + 1].ToString("0.###", CultureInfo.InvariantCulture));
                }
                return string.Join("; ", parts);
            }
            set
            {
                if (!TryParseCurve(value, out List<float> points)) return;
                if (points.SequenceEqual(Model.CurvePoints)) return;
                var before = new List<float>(Model.CurvePoints);
                Model.CurvePoints.Clear();
                Model.CurvePoints.AddRange(points);
                OnPropertyChanged();
                CurveEdited?.Invoke(this, before, points);
            }
        }

        public static bool TryParseCurve(string text, out List<float> points)
        {
            points = new List<float>();
            foreach (string pair in text.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                string[] xy = pair.Split(',', StringSplitOptions.TrimEntries);
                if (xy.Length != 2
                    || !float.TryParse(xy[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float x)
                    || !float.TryParse(xy[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float y))
                {
                    return false;
                }
                points.Add(x);
                points.Add(y);
            }
            return points.Count > 0;
        }
    }
}
