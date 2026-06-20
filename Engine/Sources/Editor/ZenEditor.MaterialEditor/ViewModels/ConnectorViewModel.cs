using Avalonia;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>ピン(コネクタ)の VM。<see cref="Anchor"/> は Nodify がレイアウト時に設定する。</summary>
    public sealed partial class ConnectorViewModel : ObservableObject
    {
        public ConnectorViewModel(MaterialNodeViewModel node, NodePin pin)
        {
            Node = node;
            Pin = pin;
            _title = pin.Name;
        }

        public MaterialNodeViewModel Node { get; }
        public NodePin Pin { get; }

        public bool IsInput => Pin.Direction == PinDirection.Input;

        [ObservableProperty]
        private string _title;

        [ObservableProperty]
        private bool _isConnected;

        /// <summary>コネクタのアンカー座標(接続線の端点)。Nodify が設定する。</summary>
        [ObservableProperty]
        private Point _anchor;
    }
}
