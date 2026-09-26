using System;
using Avalonia;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Material.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>値型ごとの配色(スカラ=緑, Float2=黄, Float3=シアン, Float4=紫)。</summary>
    public static class MaterialTypeColors
    {
        private static readonly IBrush Float1 = new SolidColorBrush(Color.Parse("#9FD356"));
        private static readonly IBrush Float2 = new SolidColorBrush(Color.Parse("#F2C94C"));
        private static readonly IBrush Float3 = new SolidColorBrush(Color.Parse("#56CCF2"));
        private static readonly IBrush Float4 = new SolidColorBrush(Color.Parse("#C77DFF"));

        public static IBrush Brush(MaterialValueType type) => type switch
        {
            MaterialValueType.Float2 => Float2,
            MaterialValueType.Float3 => Float3,
            MaterialValueType.Float4 => Float4,
            _ => Float1,
        };
    }

    /// <summary>ピン(コネクタ)の VM。<see cref="Anchor"/> は Nodify がレイアウト時に設定する。</summary>
    public sealed partial class ConnectorViewModel : ObservableObject
    {
        public ConnectorViewModel(MaterialNodeViewModel node, NodePin pin)
        {
            Node = node;
            Pin = pin;
            Title = pin.Name;
            IsUsable = true; // 出力ピンは常に true(RefreshUsability は入力ピンだけ更新する)
        }

        public MaterialNode Owner => Pin.Owner;
        public MaterialNodeViewModel Node { get; }
        public NodePin Pin { get; }

        public bool IsInput => Pin.Direction == PinDirection.Input;

        /// <summary>値型に応じたピン/配線の色。</summary>
        public IBrush TypeBrush => MaterialTypeColors.Brush(Pin.ValueType);

        /// <summary>未接続のスカラ入力ピンに既定値編集の TextBox を出すか。</summary>
        public bool ShowDefaultEditor =>
            IsInput && !IsConnected && Pin.ValueType == MaterialValueType.Float1;

        /// <summary>未接続入力の固定値(ピン既定値)。編集すると再コンパイルを促す。</summary>
        public float DefaultValue
        {
            get => Pin.DefaultValue;
            set
            {
                if (Pin.DefaultValue != value)
                {
                    float old = Pin.DefaultValue;
                    Pin.DefaultValue = value;
                    OnPropertyChanged();
                    DefaultValueEdited?.Invoke(this, old);
                }
            }
        }

        /// <summary>既定値が編集されたとき(引数=このコネクタと編集前の値。グラフ VM が Undo 記録+再コンパイルに繋ぐ)。</summary>
        public Action<ConnectorViewModel, float>? DefaultValueEdited { get; set; }

        [ObservableProperty]
        public partial string Title { get; set; }

        [ObservableProperty]
        public partial bool IsConnected { get; set; }

        /// <summary>
        /// 現在のノード設定でこのピンが消費されるか(モデル <see cref="MaterialNode.IsInputUsable"/> の写し)。
        /// false = グレーアウト表示(接続は許す = 設定を戻せば配線が復活する)。
        /// ノード VM がモデルの PropertyChanged(BlendMode 等)で <see cref="RefreshUsability"/> を呼ぶ。
        /// </summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(PinOpacity))]
        [NotifyPropertyChangedFor(nameof(UnusableHint))]
        [NotifyPropertyChangedFor(nameof(IsShown))]
        public partial bool IsUsable { get; set; }

        /// <summary>
        /// ピン行を表示するか。使われないピンは、ノードが <see cref="MaterialNode.HidesUnusableInputs"/> なら
        /// 未接続のとき隠す(接続済みはグレーアウトで残す = 配線の行き先を消さず、効いていないことに気づける)。
        /// </summary>
        public bool IsShown => IsUsable || IsConnected || !Pin.Owner.HidesUnusableInputs;

        /// <summary>グレーアウト用の行不透明度(ビューが NodeInput の Opacity にバインドする)。</summary>
        public double PinOpacity => IsUsable ? 1.0 : 0.35;

        /// <summary>グレーアウト時のツールチップ(usable なら null = ツールチップ無し)。</summary>
        public string? UnusableHint => IsUsable ? null : "現在のノード設定では使用されません";

        /// <summary>モデルから使用可否を引き直す(初期化とノード設定変更時)。</summary>
        public void RefreshUsability()
        {
            if (IsInput)
            {
                IsUsable = Pin.Owner.IsInputUsable(Pin);
            }
        }

        /// <summary>
        /// ピンの表示(名前/型色/既定値エディタ)をモデルから引き直す。動的ピンのノード(Custom)が
        /// ピンを in-place 更新(リネーム/型変更)したときにノード VM から呼ばれる。
        /// </summary>
        public void RefreshFromPin()
        {
            Title = Pin.Name;
            OnPropertyChanged(nameof(TypeBrush));
            OnPropertyChanged(nameof(ShowDefaultEditor));
            OnPropertyChanged(nameof(DefaultValue));
        }

        /// <summary>コネクタのアンカー座標(接続線の端点)。Nodify が設定する。</summary>
        [ObservableProperty]
        public partial Point Anchor { get; set; }

        // 接続状態が変われば「TextBox を出すか」も変わる。
        partial void OnIsConnectedChanged(bool value)
        {
            OnPropertyChanged(nameof(ShowDefaultEditor));
            OnPropertyChanged(nameof(IsShown));
        }
    }
}
