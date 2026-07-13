using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.UI;
using ZenEditor.UiLayoutEditor.Model;
using ZenEditor.UiLayoutEditor.ViewModels;

namespace ZenEditor.UiLayoutEditor.Views
{
    /// <summary>
    /// 階層パネル(ウィジェットツリー)+ 詳細パネル(選択ウィジェットのプロパティ)。
    ///
    /// 詳細パネルは本体の reflection DetailPanel をそのまま使う ── ウィジェットの型/フィールドは
    /// C++ の TypeInfo から出たスキーマ(ZnClass)、値は <see cref="StructValue"/> なので、
    /// UI ウィジェット専用の編集コードは 1 行も要らない(新しいプロパティは自動で行が増える)。
    /// </summary>
    public partial class UiLayoutEditorView : UserControl
    {
        private UiLayoutEditorViewModel? _vm;
        private DetailPanelViewModel? _detailVm;

        public UiLayoutEditorView()
        {
            InitializeComponent();

            this.FindControl<Button>("AddButton")!.Click += (_, _) =>
            {
                if (this.FindControl<ComboBox>("PaletteBox")!.SelectedItem is string type)
                {
                    _vm?.AddChild(type);
                }
            };
            this.FindControl<Button>("DeleteButton")!.Click += (_, _) => _vm?.DeleteSelected();
            this.FindControl<Button>("SaveButton")!.Click += (_, _) => _ = _vm?.SaveAsync();

            KeyDown += (_, e) =>
            {
                if (e.Key == Key.S && e.KeyModifiers == KeyModifiers.Control)
                {
                    _ = _vm?.SaveAsync();
                    e.Handled = true;
                }
            };

            DataContextChanged += (_, _) => Bind(DataContext as UiLayoutEditorViewModel);
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);

        private void Bind(UiLayoutEditorViewModel? vm)
        {
            if (_vm != null)
            {
                _vm.SelectionChanged -= ShowNode;
            }
            _vm = vm;
            if (_vm == null)
            {
                return;
            }
            _vm.SelectionChanged += ShowNode;
            ShowNode(_vm.SelectedNode);
        }

        private void ShowNode(UiWidgetNode? node)
        {
            var host = this.FindControl<ContentControl>("DetailHost")!;
            if (node == null || _vm == null)
            {
                host.Content = null;
                _detailVm = null;
                return;
            }

            // 窓ローカルの選択サービス(本体の選択=シーンとは無関係なので共有しない)。
            _detailVm = new DetailPanelViewModel(
                registry: _vm.Registry,
                selection: new SelectionService(),
                clipboard: new AvaloniaClipboard(() => TopLevel.GetTopLevel(this)?.Clipboard));

            // 値は StructValue ドキュメントを直接編集する(write-through)。
            _detailVm.SetObject(node.Type, node.Properties);

            // 編集 → ツリーからマークアップを作り直す(= アセットが dirty になる/将来のライブプレビュー送出点)。
            _detailVm.ValueChanged += () =>
            {
                node.NotifyDisplayNameChanged();
                _vm.CommitMarkup();
            };

            host.Content = new DetailPanel.Views.DetailPanel { DataContext = _detailVm };
        }
    }
}
