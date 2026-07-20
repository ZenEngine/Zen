using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using Nodify;
using Nodify.Compatibility;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Material.Model;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.UI;
using ZenEditor.Controls;

using ZenEditor.Material;
using ZenEditor.DetailPanel;
namespace ZenEditor.MaterialEditor.Views
{
    public partial class MaterialEditorView : UserControl
    {
        private MaterialGraphViewModel? _graph;
        private DetailPanelViewModel? _detailVm;

        /// <summary>ノードのアセット参照(テクスチャ等)を選ぶピッカー編集子。ランチャが注入する。</summary>
        public AssetReferencePropertyEditor? AssetEditor { get; set; }

        private MaterialNode? _selectedNode;          // 詳細表示中のノード(INPC 購読解除用)
        private int _detailWriteDepth;                // 詳細編集起点の書き込み中(外部変更→再表示と区別)
        private ContextMenu? _paletteMenu;

        // 右ドラッグでパンしたとみなす移動量(px)。これ未満の右クリックはコンテキストメニュー。
        private const double RightClickPanThreshold = 4.0;

        static MaterialEditorView()
        {
            // NodifyAvalonia 6.x のジェスチャは EditorGestures.Mappings(静的シングルトン)経由。
            // 右ボタンドラッグ=パン。右クリック単発はコンテキストメニュー(下で判定)。
            EditorGestures.Mappings.Editor.Pan.Value = new MouseGesture(MouseAction.RightClick);
            // 接続線は Alt+左クリックで切断 / ダブルクリックで Reroute 挿入(Split)。
            EditorGestures.Mappings.Connection.Disconnect.Value =
                new MouseGesture(MouseAction.LeftClick, KeyModifiers.Alt);
            EditorGestures.Mappings.Connection.Split.Value =
                new MouseGesture(MouseAction.LeftDoubleClick);
        }

        public MaterialEditorView()
        {
            InitializeComponent();
            UI.Controls.NodifyEditorStateRecovery.Attach(this.FindControl<Nodify.NodifyEditor>("Editor")!); // 固着した選択/パン状態の回収

            this.FindControl<Button>("CompileButton")!.Click += (_, _) => Recompile();
            this.DataContextChanged += OnDataContextChanged;

            // 右ドラッグのパン中はカーソルを「移動」アイコンにして分かりやすくする。
            WirePanCursor();

            // C キーでコメント枠を追加(選択中ノードを内包)。グラフにフォーカスがある時のみ。
            var editor = this.FindControl<NodifyEditor>("Editor")!;
            editor.AddHandler(KeyDownEvent, OnEditorKeyDown, handledEventsToo: true);

            // コメント枠リサイズ用グリップ(Tag=B/BR/BL)のドラッグを捌く。
            editor.AddHandler(Thumb.DragDeltaEvent, OnGripDragDelta, handledEventsToo: true);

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

        // C キー: コメント枠を追加(マウス位置を追加先に、選択ノードを内包)。
        // TextBox 等の文字入力中は無視する。
        private void OnEditorKeyDown(object? sender, KeyEventArgs e)
        {
            if (_graph == null || e.Source is TextBox)
            {
                return; // 文字入力中は無視(コピペや C 入力を妨げない)。
            }
            var editor = this.FindControl<NodifyEditor>("Editor")!;

            // Ctrl+V: 今見ている画面の中心へ貼り付ける(ViewportLocation + ViewportSize/2 = 表示中心)。
            if (e.Key == Key.V && e.KeyModifiers == KeyModifiers.Control)
            {
                Point center = editor.ViewportLocation + new Vector(editor.ViewportSize.Width, editor.ViewportSize.Height) / 2;
                _graph.PasteAt(center);
                e.Handled = true;
                return;
            }

            // 修飾キー無しの C: コメント枠を追加(Ctrl+C のコピーとは衝突させない)。
            if (e.Key == Key.C && e.KeyModifiers == KeyModifiers.None)
            {
                _graph.OpenPaletteAt(editor.MouseLocation);
                _graph.AddCommentCommand.Execute(null);
                e.Handled = true;
                return;
            }

            // F2: 選択中のコメント枠のヘッダをインライン編集する。
            if (e.Key == Key.F2 && e.KeyModifiers == KeyModifiers.None
                && _graph.SelectedNodes.Count == 1
                && _graph.SelectedNodes[0] is CommentNodeViewModel comment)
            {
                EditableLabel? label = editor.GetVisualDescendants().OfType<EditableLabel>()
                    .FirstOrDefault(l => ReferenceEquals(l.DataContext, comment));
                label?.BeginEdit();
                e.Handled = true;
            }
        }

        // コメント枠の自前リサイズ。グリップの向き(Tag)に応じて幅/高さ/位置を更新する。
        // ドラッグ量(e.Vector)はエディタのズーム解除後=グラフ単位なのでそのまま加算できる。
        private void OnGripDragDelta(object? sender, VectorEventArgs e)
        {
            if (e.Source is not Thumb thumb || thumb.DataContext is not CommentNodeViewModel vm)
            {
                return;
            }
            // サイズ/色などのデータはモデル(observable)が単一の真実。位置(Location)はグラフ構造で VM 側。
            ZenEditor.Material.Model.Nodes.CommentNode comment = vm.Comment;
            const double minW = 80, minH = 50;
            double dx = e.Vector.X, dy = e.Vector.Y;
            switch (thumb.Tag as string)
            {
                case "T":
                    double newH = Math.Max(minH, comment.Height - dy);
                    double shiftY = comment.Height - newH; // 縮んだ分だけ上辺を移動
                    comment.Height = newH;
                    vm.Location = new Point(vm.Location.X, vm.Location.Y + shiftY);
                    break;
                case "B":
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                case "BR":
                    comment.Width = Math.Max(minW, comment.Width + dx);
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                case "BL":
                    double newW = Math.Max(minW, comment.Width - dx);
                    double shift = comment.Width - newW; // 実際に縮んだ分だけ左辺を移動
                    comment.Width = newW;
                    vm.Location = new Point(vm.Location.X + shift, vm.Location.Y);
                    comment.Height = Math.Max(minH, comment.Height + dy);
                    break;
                default:
                    return;
            }
            e.Handled = true;
        }

        private void OnDataContextChanged(object? sender, EventArgs e)
        {
            if (_graph != null)
            {
                _graph.SelectedNodeChanged -= OnSelectedNodeChanged;
                _graph.SelectedNodeChanged -= OnSelectionChangedRebuildMenu;
                _graph.CommentCreated -= OnCommentCreated;
            }
            _graph = DataContext as MaterialGraphViewModel;
            if (_graph != null)
            {
                _graph.SelectedNodeChanged += OnSelectedNodeChanged;
                // 選択が変われば Edit > Delete の活性表示を更新する。
                _graph.SelectedNodeChanged += OnSelectionChangedRebuildMenu;
                _graph.CommentCreated += OnCommentCreated;
                BuildPaletteMenu(_graph);
                BuildMenuBar();
            }
        }

        private void OnSelectionChangedRebuildMenu(MaterialNode? _) => BuildMenuBar();

        // コメント枠を作ったら、コンテナ生成後にヘッダの EditableLabel を編集状態にする。
        private void OnCommentCreated(CommentNodeViewModel comment)
        {
            // レイアウト(コンテナ/テンプレート適用)完了後に探す必要があるため Post で遅延。
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                var editor = this.FindControl<NodifyEditor>("Editor");
                EditableLabel? label = editor?.GetVisualDescendants().OfType<EditableLabel>()
                    .FirstOrDefault(l => ReferenceEquals(l.DataContext, comment));
                label?.BeginEdit();
            }, Avalonia.Threading.DispatcherPriority.Loaded);
        }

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

        // ===== 選択ノード → DetailPanel(native 直結 write-through) =====
        //
        // モデル(observable)が単一の真実。詳細パネルは NativeTarget 経由でモデルを直接編集(write-through)し、
        // モデル側の外部変更(インライン編集/グリップ/Undo)は INPC を購読して詳細を再表示する。
        // 詳細編集起点の INPC は _detailWriteDepth で抑止し、入力中の不要な再構築を防ぐ。

        private void OnSelectedNodeChanged(MaterialNode? node)
        {
            // 直前ノードの INPC 購読を解除。
            if (_selectedNode != null)
            {
                _selectedNode.PropertyChanged -= OnSelectedModelChanged;
            }
            _selectedNode = node;
            _detailVm = null;

            var host = this.FindControl<ContentControl>("DetailHost")!;
            if (node == null)
            {
                host.Content = null;
                return;
            }

            ConfigSchema schema = ConfigReflector.BuildSchema(node.GetType());

            // アセット参照ピッカーは DetailPanel の拡張点(RegisterEditor)から差す。基盤は AssetId を知らない。
            // 未注入でも常に登録して「生 GUID 文字列」表示を防ぐ(その場合は候補無しの "None" 表示)。
            var editors = new ZenEditor.DetailPanel.PropertyEditorRegistry();
            AssetReferencePropertyEditor picker = AssetEditor ?? new AssetReferencePropertyEditor(null, null);
            editors.RegisterEditor(picker.Create);

            _detailVm = new DetailPanelViewModel(
                _graph?.Undo,
                schema.Registry,
                new SelectionService(),
                new AvaloniaClipboard(() => TopLevel.GetTopLevel(this)?.Clipboard),
                editors: editors);

            // 詳細編集はモデルへ直接書き込む。トップレベル書き込みを深度カウンタで括る。
            var target = new NativeTarget(node, active => _detailWriteDepth += active ? 1 : -1);
            _detailVm.SetObject(schema.Root, target);

            // 外部変更(自分の書き込み以外)でのみ詳細を再表示する。
            node.PropertyChanged += OnSelectedModelChanged;

            host.Content = new ZenEditor.DetailPanel.Views.DetailPanel { DataContext = _detailVm };
        }

        private void OnSelectedModelChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
        {
            if (_detailWriteDepth == 0)
            {
                _detailVm?.Refresh(); // インライン編集/グリップ/Undo 等の外部変更を反映
            }
        }

        // モデルが常に最新なので、コンパイルはそのまま実行するだけ。
        private void Recompile() => _graph?.CompileCommand.Execute(null);

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
