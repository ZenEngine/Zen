using Avalonia.Controls;

namespace ZenEditor.MaterialInstanceEditor.Views
{
    /// <summary>
    /// Material Instance エディタ(窓)のビュー。ロジックは全て
    /// <see cref="ViewModels.MaterialInstanceEditorViewModel"/> にあり、配線は XAML バインドのみ。
    /// ViewportHost(ネイティブ埋め込み枠)は x:Name 生成フィールドを起動側(Launcher)が参照する。
    /// 注意: InitializeComponent は**生成版**(x:Name フィールドを代入する)を呼ぶこと。手書きの
    /// AvaloniaXamlLoader.Load 直呼びで置き換えると ViewportHost が null のままになり、
    /// プレビュー埋め込みが無言で外れる(Prefab エディタで実際に起きた事故)。
    /// </summary>
    public partial class MaterialInstanceEditorView : UserControl
    {
        public MaterialInstanceEditorView()
        {
            InitializeComponent();
        }
    }
}
