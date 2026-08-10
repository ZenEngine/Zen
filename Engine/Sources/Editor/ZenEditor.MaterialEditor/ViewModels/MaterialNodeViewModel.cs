using System.Collections.ObjectModel;
using Avalonia;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>ノードの VM。モデル <see cref="MaterialNode"/> を Nodify 向けに橋渡しする(派生で
    /// Reroute=KnotNode / Comment=GroupingNode 等の見た目を型ごとに切り替える)。</summary>
    public partial class MaterialNodeViewModel : ObservableObject
    {
        public MaterialNodeViewModel(MaterialNode model)
        {
            Model = model;
            Title = model.Title;
            Location = new Point(model.EditorX, model.EditorY);

            foreach (NodePin pin in model.Inputs)
            {
                var connector = new ConnectorViewModel(this, pin);
                connector.RefreshUsability();
                Input.Add(connector);
            }
            foreach (NodePin pin in model.Outputs)
            {
                Output.Add(new ConnectorViewModel(this, pin));
            }

            // ノード設定(出力ノードの BlendMode 等)でピンの使用可否が変わる。モデルが単一の真実なので
            // 詳細パネル/Undo どちら経由の変更でもここで表示へ追従する(VM とモデルは同寿命 = 購読解除不要)。
            model.PropertyChanged += (_, _) =>
            {
                foreach (ConnectorViewModel connector in Input)
                {
                    connector.RefreshUsability();
                }
            };
        }

        public MaterialNode Model { get; }

        // 最終出力=茶系 / 演算ノード=緑系 / それ以外=テーマ既定のヘッダ色(#3A4148)。
        private static readonly IBrush OutputHeaderBrush = new SolidColorBrush(Color.Parse("#FF7A4A2A"));
        private static readonly IBrush MathHeaderBrush = new SolidColorBrush(Color.Parse("#FF2E6E3A"));
        private static readonly IBrush DefaultHeaderBrush = new SolidColorBrush(Color.Parse("#FF3A4148"));

        /// <summary>ノード上部(ヘッダ)の色。最終出力=茶, 演算ノード=緑で見分けやすくする。</summary>
        public virtual IBrush HeaderBrush => Model switch
        {
            MaterialOutputNode => OutputHeaderBrush,
            IMathNode => MathHeaderBrush,
            _ => DefaultHeaderBrush,
        };

        [ObservableProperty]
        public partial string Title { get; set; }

        /// <summary>エディタ上の位置。モデルの編集座標と双方向。</summary>
        [ObservableProperty]
        public partial Point Location { get; set; }

        public ObservableCollection<ConnectorViewModel> Input { get; } = new();
        public ObservableCollection<ConnectorViewModel> Output { get; } = new();

        /// <summary>検証エラーのあるノード(エディタで強調表示する)。</summary>
        [ObservableProperty]
        public partial bool IsError { get; set; }

        [ObservableProperty]
        public partial string? ErrorMessage { get; set; }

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
