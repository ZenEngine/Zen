using System.Windows.Input;
using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>接続の VM。線は <c>Output.Anchor → Input.Anchor</c> を結ぶ。</summary>
    public sealed class ConnectionViewModel
    {
        public ConnectionViewModel(ConnectorViewModel output, ConnectorViewModel input, MaterialConnection model, ICommand disconnect)
        {
            Output = output;
            Input = input;
            Model = model;
            Disconnect = disconnect;
        }

        /// <summary>接続元(出力ピンのコネクタ)。</summary>
        public ConnectorViewModel Output { get; }

        /// <summary>接続先(入力ピンのコネクタ)。</summary>
        public ConnectorViewModel Input { get; }

        public MaterialConnection Model { get; }

        /// <summary>
        /// 線の切断(Nodify の Disconnect ジェスチャ=Alt+左クリックから呼ばれる)。
        /// 線コントロールの DataContext は ConnectionViewModel なので、テンプレートから
        /// <c>{Binding Disconnect}</c> で確実に解決できる(editor の DataContext を継承しない問題を回避)。
        /// </summary>
        public ICommand Disconnect { get; }
    }
}
