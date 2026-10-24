using System;
using System.Collections.Generic;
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
            // 動的ピンのノード(Custom の InputsSpec 等)はピン集合そのものが変わるため、先に再同期する。
            model.PropertyChanged += (_, _) =>
            {
                SyncConnectors();
                foreach (ConnectorViewModel connector in Input)
                {
                    connector.RefreshUsability();
                }
            };
        }

        /// <summary>
        /// ピン集合が変わった(コネクタ VM を作り直した)とき。グラフ VM が孤児接続の除去・
        /// 既定値編集コールバックの張り直し・再コンパイルを行う。
        /// </summary>
        public event Action<MaterialNodeViewModel>? ConnectorsChanged;

        /// <summary>コネクタ VM をモデルのピン集合へ追従させる(in-place 更新は表示だけ引き直す)。</summary>
        private void SyncConnectors()
        {
            bool changed = SyncList(Input, Model.Inputs);
            changed |= SyncList(Output, Model.Outputs);
            if (changed)
            {
                ConnectorsChanged?.Invoke(this);
            }
        }

        private bool SyncList(ObservableCollection<ConnectorViewModel> connectors, IReadOnlyList<NodePin> pins)
        {
            bool same = connectors.Count == pins.Count;
            if (same)
            {
                for (int i = 0; i < pins.Count; i++)
                {
                    if (!ReferenceEquals(connectors[i].Pin, pins[i]))
                    {
                        same = false;
                        break;
                    }
                }
            }
            if (same)
            {
                // ピン集合は同一(in-place のリネーム/型変更はあり得る)→ 表示だけ引き直す。
                foreach (ConnectorViewModel connector in connectors)
                {
                    connector.RefreshFromPin();
                }
                return false;
            }
            connectors.Clear();
            foreach (NodePin pin in pins)
            {
                var connector = new ConnectorViewModel(this, pin);
                connector.RefreshUsability();
                connectors.Add(connector);
            }
            return true;
        }

        public MaterialNode Model { get; }

        /// <summary>ノード種別(ヘッダ色の単位。モデル型から決まる)。</summary>
        public NodeCategory Category => NodeCategoryColors.Of(Model);

        /// <summary>ノード上部(ヘッダ)の色。種別ごとに色分けして一目で見分けられるようにする(<see cref="NodeCategoryColors"/>)。</summary>
        public virtual IBrush HeaderBrush => NodeCategoryColors.HeaderBrush(Model);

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
