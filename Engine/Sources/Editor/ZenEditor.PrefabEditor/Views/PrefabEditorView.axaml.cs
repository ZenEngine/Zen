using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.VisualTree;
using ZenEditor.Core.Services;
using ZenEditor.PrefabEditor.ViewModels;

namespace ZenEditor.PrefabEditor.Views
{
    /// <summary>
    /// Prefab エディタ(窓)のビュー。ロジックは全て <see cref="ViewModels.PrefabEditorViewModel"/> にあり、
    /// 配線は XAML(Command/KeyBinding/Content バインド)。コードビハインドは XAML ロードのみ。
    /// ViewportHost(ネイティブ埋め込み枠)は x:Name 生成フィールドを起動側(Launcher)が参照する。
    /// 注意: InitializeComponent は**生成版**(x:Name フィールドを代入する)を呼ぶこと。手書きの
    /// AvaloniaXamlLoader.Load 直呼びで置き換えると ViewportHost が null のままになり、
    /// プレビュー埋め込みが無言で外れる(実際に起きた事故)。
    /// 例外は階層ツリーへのアセットドロップ(コンテンツブラウザの Prefab → ネスト配置)。DragOver/Drop は
    /// ルーティングイベントなので XAML バインドできず、ここで AddHandler する(ViewportView と同型)。
    /// </summary>
    public partial class PrefabEditorView : UserControl
    {
        public PrefabEditorView()
        {
            InitializeComponent();
            Hierarchy.AddHandler(DragDrop.DragOverEvent, OnAssetDragOver);
            Hierarchy.AddHandler(DragDrop.DropEvent, OnAssetDrop);
            // 行ダブルクリック = アクティベート(ネスト Prefab を開く)。エクスパンダ上は対象外。
            Hierarchy.AddHandler(Gestures.DoubleTappedEvent, OnRowDoubleTapped);
        }

        private void OnRowDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (e.Handled || e.Source is not Visual source
                || source.FindAncestorOfType<Avalonia.Controls.Primitives.ToggleButton>(includeSelf: true) != null)
            {
                return;
            }
            (DataContext as PrefabEditorViewModel)?.ActivateSelected();
        }

        private void OnAssetDragOver(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(AssetDragPayload.Format))
            {
                return;
            }
            string? payload = e.Data.Get(AssetDragPayload.Format) as string;
            bool ok = DataContext is PrefabEditorViewModel vm && vm.CanPlacePrefabs(payload);
            // 受理時は入ってくる値(=ドラッグ源の許可集合)を保つ。上書きすると許可外=×になる。
            e.DragEffects = ok ? e.DragEffects : DragDropEffects.None;
            e.Handled = true;
        }

        private void OnAssetDrop(object? sender, DragEventArgs e)
        {
            if (!e.Data.Contains(AssetDragPayload.Format) || DataContext is not PrefabEditorViewModel vm)
            {
                return;
            }
            e.Handled = true;
            string? payload = e.Data.Get(AssetDragPayload.Format) as string;
            // ドロップ先の行(無ければルート直下)。行の DataContext は PrefabTreeNode。
            PrefabTreeNode? node = (e.Source as StyledElement)?.DataContext as PrefabTreeNode;
            if (vm.PlacePrefabs(payload, node?.Entity))
            {
                Hierarchy.Focus();
            }
        }
    }
}
