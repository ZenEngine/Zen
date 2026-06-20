using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using Nodify.Avalonia;
using Nodify.Avalonia.Connections;
using Nodify.Avalonia.Events;
using Nodify.Avalonia.Helpers.Gestures;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.MaterialEditor.Model;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;

namespace ZenEditor.MaterialEditor.Views
{
    public partial class MaterialEditorView : UserControl
    {
        private MaterialGraphViewModel? _graph;
        private MaterialNode? _selectedNode;
        private StructValue? _selectedValues;
        private ContextMenu? _paletteMenu;

        // 右ドラッグでパンしたとみなす移動量(px)。これ未満の右クリックはコンテキストメニュー。
        private const double RightClickPanThreshold = 4.0;

        static MaterialEditorView()
        {
            // 右ボタンドラッグ=パン(Unreal/Blueprint と同じ操作感)。中ボタンパンは廃止。
            // 右クリック単発(ドラッグなし)はコンテキストメニュー(下の PointerReleased 判定で出す)。
            EditorGestures.Pan = new PointerGesture(MouseAction.RightClick);
            // 接続線は Alt+左クリックで切断(UE のリンク切断に近い操作)。
            EditorGestures.Connection.Disconnect = new PointerGesture(MouseAction.LeftClick, KeyModifiers.Alt);
        }

        public MaterialEditorView()
        {
            InitializeComponent();

            this.FindControl<Button>("CompileButton")!.Click += (_, _) => Recompile();
            this.DataContextChanged += OnDataContextChanged;

            // 右ドラッグのパン中はカーソルを「移動」アイコンにして分かりやすくする。
            WirePanCursor();

            // ウィンドウへ載った後にメニューを組む(Close 用にホスト Window が必要なため)。
            AttachedToVisualTree += (_, _) => BuildMenuBar();
            if (EditorUI.Menus is { } menus)
            {
                menus.Changed += OnMenusChanged;
                DetachedFromVisualTree += (_, _) => menus.Changed -= OnMenusChanged;
            }
        }

        private void OnMenusChanged() =>
            Avalonia.Threading.Dispatcher.UIThread.Post(BuildMenuBar);

        private void OnDataContextChanged(object? sender, EventArgs e)
        {
            if (_graph != null)
            {
                _graph.SelectedNodeChanged -= OnSelectedNodeChanged;
                _graph.SelectedNodeChanged -= OnSelectionChangedRebuildMenu;
            }
            _graph = DataContext as MaterialGraphViewModel;
            if (_graph != null)
            {
                _graph.SelectedNodeChanged += OnSelectedNodeChanged;
                // 選択が変われば Edit > Delete の活性表示を更新する。
                _graph.SelectedNodeChanged += OnSelectionChangedRebuildMenu;
                BuildPaletteMenu(_graph);
                BuildMenuBar();
            }
        }

        private void OnSelectionChangedRebuildMenu(MaterialNode? _) => BuildMenuBar();

        // ===== MenuBar(本体 IMenuService から構築)=====

        private void BuildMenuBar()
        {
            var menu = this.FindControl<Menu>("MaterialMenu");
            if (menu == null)
            {
                return;
            }
            IMenuService? menus = EditorUI.Menus;
            if (menus == null || _graph == null)
            {
                menu.IsVisible = false; // 本体未設定(ヘッドレス等)ではメニュー無し。
                return;
            }

            var ctx = new CommandContext
            {
                Source = new MaterialEditorCommandContext(_graph, TopLevel.GetTopLevel(this) as Window),
                Services = EditorUI.Services!,
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            var top = menus.Build(MaterialEditorMenu.MenuId, ctx)
                .Where(n => !n.IsSeparator)
                .ToList();
            menu.ItemsSource = AvaloniaMenuFactory.BuildItems(top);
            menu.IsVisible = top.Count > 0;
        }

        // 接続は Nodify 正規の経路で行う: NodifyEditor 自身がコネクタイベントを購読し、
        // editor 直属の ConnectionCompletedCommand を (Source, Target) タプルで実行する。
        // これは editor の DataContext を継承するので XAML で {Binding CompleteConnectionCommand} で配線済み。

        // 右ドラッグのパン中だけカーソルを「移動(SizeAll)」に切り替える。
        private void WirePanCursor()
        {
            var editor = this.FindControl<NodifyEditor>("Editor")!;
            var panCursor = new Cursor(StandardCursorType.SizeAll);
            editor.PropertyChanged += (_, e) =>
            {
                if (e.Property == NodifyEditor.IsPanningProperty)
                {
                    editor.Cursor = editor.IsPanning ? panCursor : Cursor.Default;
                }
            };
        }

        // ===== 追加パレット(グラフ背景の右クリックメニュー)=====

        private void BuildPaletteMenu(MaterialGraphViewModel graph)
        {
            var editor = this.FindControl<NodifyEditor>("Editor")!;
            _paletteMenu = new ContextMenu
            {
                // ポインタ位置に開く。
                Placement = PlacementMode.Pointer,
                ItemsSource = graph.PaletteEntries.Select(entry => new MenuItem
                {
                    Header = entry.DisplayName,
                    Command = graph.AddNodeCommand,
                    CommandParameter = entry,
                }).ToList(),
            };

            // 右ボタン: ドラッグ=パン / 単発クリック=コンテキストメニュー。
            // 押下位置を覚え、離した位置との移動量が小さいときだけメニューを開く(パンでは出さない)。
            // editor.ContextMenu にするとノード上でも出る&Nodify が ContextRequested を出さないため自前で捌く。
            editor.AddHandler(PointerPressedEvent, OnEditorPointerPressed, handledEventsToo: true);
            editor.AddHandler(PointerReleasedEvent, OnEditorPointerReleased, handledEventsToo: true);
        }

        private Point? _rightPressPoint;

        private void OnEditorPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            _rightPressPoint = e.GetCurrentPoint(this).Properties.IsRightButtonPressed
                ? e.GetPosition(this)
                : null;
        }

        private void OnEditorPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            if (e.InitialPressMouseButton != MouseButton.Right)
            {
                return;
            }
            Point? press = _rightPressPoint;
            _rightPressPoint = null;
            // 右ドラッグ(パン)後の離しではメニューを出さない。
            if (press is { } p)
            {
                Point now = e.GetPosition(this);
                double dx = now.X - p.X, dy = now.Y - p.Y;
                if (Math.Sqrt(dx * dx + dy * dy) > RightClickPanThreshold)
                {
                    return;
                }
            }
            if (TryOpenBackgroundPalette(e.Source as Visual))
            {
                e.Handled = true;
            }
        }

        /// <summary>
        /// グラフ背景の右クリックで追加パレットを開く。ノード(ItemContainer)上では開かない。
        /// テスト容易化のため source を受け取り、開いたら true を返す。
        /// </summary>
        internal bool TryOpenBackgroundPalette(Visual? source)
        {
            if (_graph == null || _paletteMenu == null)
            {
                return false;
            }
            // ノード上(ItemContainer の中)なら背景メニューは出さない。
            if (source != null && source.GetSelfAndVisualAncestors().OfType<ItemContainer>().Any())
            {
                return false;
            }

            var editor = this.FindControl<NodifyEditor>("Editor")!;
            _graph.OpenPaletteAt(editor.MouseLocation); // 追加先=右クリックしたグラフ座標
            _paletteMenu.PlacementTarget = editor;
            _paletteMenu.Open(editor);
            return true;
        }

        // ===== 選択ノード → DetailPanel(ConfigReflector 経由) =====

        private void OnSelectedNodeChanged(MaterialNode? node)
        {
            ApplyDetailEdits(); // 切り替え前に直前ノードの編集を書き戻す
            _selectedNode = node;

            var host = this.FindControl<ContentControl>("DetailHost")!;
            if (node == null)
            {
                host.Content = null;
                _selectedValues = null;
                return;
            }

            ConfigSchema schema = ConfigReflector.BuildSchema(node.GetType());
            _selectedValues = ConfigReflector.ReadValues(node);

            var detailVm = new DetailPanelViewModel(
                EditorUI.Services?.GetService<IUndoService>(),
                schema.Registry,
                new SelectionService());
            detailVm.SetObject(schema.Root, _selectedValues);

            host.Content = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = detailVm };
        }

        private void ApplyDetailEdits()
        {
            if (_selectedNode != null && _selectedValues != null)
            {
                ConfigReflector.WriteValues(_selectedNode, _selectedValues);
            }
        }

        private void Recompile()
        {
            ApplyDetailEdits(); // DetailPanel の編集をモデルへ反映してから生成
            _graph?.CompileCommand.Execute(null);
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
