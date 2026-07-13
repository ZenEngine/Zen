using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.PrefabEditor.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.PrefabEditor.Views
{
    /// <summary>
    /// Prefab Mode: 階層(エンティティ + コンポーネント)+ 詳細パネル。
    ///
    /// 詳細パネルは本体の reflection DetailPanel をそのまま使う(コンポーネントは ZnClass + StructValue なので
    /// Prefab 専用の編集コードは要らない)。窓ローカルの <see cref="SelectionService"/> を使い、本体シーンの
    /// 選択とは混ざらないようにする。
    /// </summary>
    public partial class PrefabEditorView : UserControl
    {
        /// <summary>アセット参照ピッカー(未注入なら候補なしの "None" 表示になる)。</summary>
        public AssetReferencePropertyEditor? AssetEditor { get; set; }

        private PrefabEditorViewModel? _vm;
        private DetailPanelViewModel? _detailVm;

        public PrefabEditorView()
        {
            InitializeComponent();

            this.FindControl<Button>("AddEntityButton")!.Click += (_, _) => _vm?.AddEntity();
            this.FindControl<Button>("AddComponentButton")!.Click += (_, _) =>
            {
                if (this.FindControl<ComboBox>("ComponentBox")!.SelectedItem is string type)
                {
                    _vm?.AddComponent(type);
                }
            };
            this.FindControl<Button>("DeleteButton")!.Click += (_, _) => _vm?.DeleteSelected();
            this.FindControl<Button>("SaveButton")!.Click += (_, _) => _ = _vm?.SaveAsync();

            KeyDown += (_, e) =>
            {
                if (e.KeyModifiers != KeyModifiers.Control)
                {
                    return;
                }
                switch (e.Key)
                {
                    case Key.S:
                        _ = _vm?.SaveAsync();
                        e.Handled = true;
                        break;
                    case Key.Z:
                        _vm?.Undo.Undo();
                        e.Handled = true;
                        break;
                    case Key.Y:
                        _vm?.Undo.Redo();
                        e.Handled = true;
                        break;
                }
            };

            DataContextChanged += (_, _) => Bind(DataContext as PrefabEditorViewModel);
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);

        private void Bind(PrefabEditorViewModel? vm)
        {
            if (_vm != null)
            {
                _vm.SelectionChanged -= Show;
            }
            _vm = vm;
            if (_vm == null)
            {
                return;
            }
            _vm.SelectionChanged += Show;
            Show(_vm.Selected);
        }

        private void Show(PrefabTreeNode? node)
        {
            var host = this.FindControl<ContentControl>("DetailHost")!;
            if (_vm == null || node?.Component is not { } component)
            {
                host.Content = null;
                _detailVm = null;
                return;
            }

            var editors = new PropertyEditorRegistry();
            editors.RegisterEditor((AssetEditor ?? new AssetReferencePropertyEditor(null, null)).Create);

            _detailVm = new DetailPanelViewModel(
                _vm.Undo,
                _vm.Registry,
                new SelectionService(), // 窓ローカル(本体の選択と混ざらない)
                new AvaloniaClipboard(() => TopLevel.GetTopLevel(this)?.Clipboard),
                editors: editors);

            // コンポーネントの値(StructValue)を直接編集する。詳細パネルは document を通らないので、
            // 未保存マークだけ明示的に立てる(レベル側の ScenePropertyDirtyContribution と同じ役回り)。
            _detailVm.SetObject(component.Type, component.Values);
            _detailVm.ValueChanged += () => _vm.MarkDirty();

            host.Content = new DetailPanel.Views.DetailPanel { DataContext = _detailVm };
        }
    }
}
