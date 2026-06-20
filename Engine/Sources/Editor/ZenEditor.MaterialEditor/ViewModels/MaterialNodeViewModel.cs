using System.Collections.ObjectModel;
using Avalonia;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.MaterialEditor.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>ノードの VM。モデル <see cref="MaterialNode"/> を Nodify 向けに橋渡しする。</summary>
    public sealed partial class MaterialNodeViewModel : ObservableObject
    {
        public MaterialNodeViewModel(MaterialNode model)
        {
            Model = model;
            _title = model.Title;
            _location = new Point(model.EditorX, model.EditorY);

            foreach (NodePin pin in model.Inputs)
            {
                Input.Add(new ConnectorViewModel(this, pin));
            }
            foreach (NodePin pin in model.Outputs)
            {
                Output.Add(new ConnectorViewModel(this, pin));
            }
        }

        public MaterialNode Model { get; }

        [ObservableProperty]
        private string _title;

        /// <summary>エディタ上の位置。モデルの編集座標と双方向。</summary>
        [ObservableProperty]
        private Point _location;

        public ObservableCollection<ConnectorViewModel> Input { get; } = new();
        public ObservableCollection<ConnectorViewModel> Output { get; } = new();

        /// <summary>検証エラーのあるノード(エディタで強調表示する)。</summary>
        [ObservableProperty]
        private bool _isError;

        [ObservableProperty]
        private string? _errorMessage;

        /// <summary>出力ノード(ルート)は削除不可。</summary>
        public bool CanDelete => Model is not MaterialOutputNode;

        partial void OnLocationChanged(Point value)
        {
            Model.EditorX = value.X;
            Model.EditorY = value.Y;
        }

        public ConnectorViewModel? FindConnector(NodePin pin)
        {
            foreach (ConnectorViewModel c in Input)
            {
                if (c.Pin == pin) { return c; }
            }
            foreach (ConnectorViewModel c in Output)
            {
                if (c.Pin == pin) { return c; }
            }
            return null;
        }
    }
}
