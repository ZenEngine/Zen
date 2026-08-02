using System.Windows.Input;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Material.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>接続の VM。線は <c>Output.Anchor → Input.Anchor</c> を結ぶ。</summary>
    public sealed partial class ConnectionViewModel : ObservableObject
    {
        public ConnectionViewModel(ConnectorViewModel output, ConnectorViewModel input, MaterialConnection model,
            ICommand disconnect, ICommand split)
        {
            Output = output;
            Input = input;
            Model = model;
            Disconnect = disconnect;
            Split = split;
        }

        /// <summary>接続元(出力ピンのコネクタ)。</summary>
        public ConnectorViewModel Output { get; }

        /// <summary>接続先(入力ピンのコネクタ)。</summary>
        public ConnectorViewModel Input { get; }

        [ObservableProperty]
        public partial MaterialConnection Model { get; private set; }

        /// <summary>削除→Undo で復帰させる際、張り直したモデル接続に貼り替える。</summary>
        public void RebindModel(MaterialConnection model) => Model = model;

        /// <summary>配線色(出力ピンの値型に応じる)。</summary>
        public IBrush StrokeBrush => Output.TypeBrush;

        /// <summary>
        /// 線の切断(Nodify の Disconnect ジェスチャ=Alt+左クリックから呼ばれる)。
        /// 線コントロールの DataContext は ConnectionViewModel なので、テンプレートから
        /// <c>{Binding Disconnect}</c> で確実に解決できる(editor の DataContext を継承しない問題を回避)。
        /// </summary>
        public ICommand Disconnect { get; }

        /// <summary>
        /// 線の分割(Nodify の Split ジェスチャ=ダブルクリックから呼ばれる)。引数は分割位置(Point)。
        /// 間に Reroute ノードを挿入する。
        /// </summary>
        public ICommand Split { get; }
    }
}
