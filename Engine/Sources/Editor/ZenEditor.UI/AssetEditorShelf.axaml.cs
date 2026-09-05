using System.Windows.Input;
using Avalonia;
using Avalonia.Controls;
using ZenEditor.Primitives;

namespace ZenEditor.UI
{
    /// <summary>
    /// アセットエディタ共通のシェルフ(最上段 34px)。固定部 = Save(<see cref="IsDirty"/> で活性。未保存印はタブ見出し側)と
    /// Browse(<see cref="EditorUI.RevealAsset"/> 経由でコンテンツブラウザ表示)。
    /// エディタ固有のボタンは <see cref="ShelfContent"/> に足す —— 全アセットエディタでこれを使い、
    /// 保存/表示の操作系を同型にする。
    /// </summary>
    public partial class AssetEditorShelf : UserControl
    {
        /// <summary>未保存編集があるか(Save の活性と ● 表示)。</summary>
        public static readonly StyledProperty<bool> IsDirtyProperty =
            AvaloniaProperty.Register<AssetEditorShelf, bool>(nameof(IsDirty));

        /// <summary>Save ボタンのコマンド(ホスト VM の SaveCommand)。</summary>
        public static readonly StyledProperty<ICommand?> SaveCommandProperty =
            AvaloniaProperty.Register<AssetEditorShelf, ICommand?>(nameof(SaveCommand));

        /// <summary>Browse(Show in Content Browser)の対象アセット。無効なら Browse は無効化。</summary>
        public static readonly StyledProperty<AssetId> TargetAssetProperty =
            AvaloniaProperty.Register<AssetEditorShelf, AssetId>(nameof(TargetAsset));

        /// <summary>固定部の右に並ぶエディタ固有のシェルフ内容(null なら区切りも出ない)。</summary>
        public static readonly StyledProperty<Control?> ShelfContentProperty =
            AvaloniaProperty.Register<AssetEditorShelf, Control?>(nameof(ShelfContent));

        public bool IsDirty { get => GetValue(IsDirtyProperty); set => SetValue(IsDirtyProperty, value); }
        public ICommand? SaveCommand { get => GetValue(SaveCommandProperty); set => SetValue(SaveCommandProperty, value); }
        public AssetId TargetAsset { get => GetValue(TargetAssetProperty); set => SetValue(TargetAssetProperty, value); }
        public Control? ShelfContent { get => GetValue(ShelfContentProperty); set => SetValue(ShelfContentProperty, value); }

        public AssetEditorShelf()
        {
            InitializeComponent();
            BrowseButton.Click += (_, _) =>
            {
                if (TargetAsset.IsValid)
                {
                    EditorUI.RevealAsset?.Invoke(TargetAsset);
                }
            };
            UpdateBrowseEnabled();
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == TargetAssetProperty)
            {
                UpdateBrowseEnabled();
            }
            else if (change.Property == ShelfContentProperty)
            {
                Separator.IsVisible = ShelfContent != null; // 固有ボタンがあるときだけ区切りを出す
            }
        }

        private void UpdateBrowseEnabled() =>
            BrowseButton.IsEnabled = TargetAsset.IsValid && EditorUI.RevealAsset != null;
    }
}
