using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.VisualTree;
using Nodify;
using Nodify.Compatibility;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.UI;
using ZenEditor.Controls;

namespace ZenEditor.MaterialEditor.Views
{
    /// <summary>
    /// マテリアルエディタの View。状態とグラフ操作は <see cref="MaterialGraphViewModel"/> が持ち
    /// (メニュー/コンパイル/パレット項目も VM)、ここは Nodify の入力ジェスチャと
    /// ビジュアルツリー依存の配線(インライン編集フォーカス・パレット表示・カーソル)のみ担う。
    /// </summary>
    public partial class MaterialEditorView : UserControl
    {
        private MaterialGraphViewModel? _graph;

        /// <summary>プレビュー埋め込み枠(ランタイム第 2 窓の親)。x:Name 生成フィールドを公開する。</summary>
        public ExternalHwndHost? ViewportHost => PreviewHost;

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
            UI.Controls.NodifyEditorStateRecovery.Attach(Editor); // 固着した選択/パン状態の回収
            UI.Controls.NodifyAnchorRefresh.Attach(Editor); // 再ドック後の接続線アンカーずれの回収

            this.DataContextChanged += OnDataContextChanged;

            // 右ドラッグのパン中はカーソルを「移動」アイコンにして分かりやすくする。
            WirePanCursor();

            // C キーでコメント枠を追加(選択中ノードを内包)。グラフにフォーカスがある時のみ。
            Editor.AddHandler(KeyDownEvent, OnEditorKeyDown, handledEventsToo: true);

            // コメント枠リサイズ用グリップ(Tag=B/BR/BL)のドラッグを捌く。
            Editor.AddHandler(Thumb.DragDeltaEvent, OnGripDragDelta, handledEventsToo: true);

            // 右ボタン: ドラッグ=パン / 単発クリック=追加パレット(検索付き)。
            // 押下位置を覚え、離した位置との移動量が小さいときだけパレットを開く(パンでは出さない)。
            // editor.ContextMenu にするとノード上でも出る&Nodify が ContextRequested を出さないため自前で捌く。
            Editor.AddHandler(PointerPressedEvent, OnEditorPointerPressed, handledEventsToo: true);
            Editor.AddHandler(PointerReleasedEvent, OnEditorPointerReleased, handledEventsToo: true);
        }

        // C キー: コメント枠を追加(マウス位置を追加先に、選択ノードを内包)。
        // TextBox 等の文字入力中は無視する。
        private void OnEditorKeyDown(object? sender, KeyEventArgs e)
        {
            if (_graph == null || e.Source is TextBox)
            {
                return; // 文字入力中は無視(コピペや C 入力を妨げない)。
            }

            // Ctrl+V: 今見ている画面の中心へ貼り付ける(ViewportLocation + ViewportSize/2 = 表示中心)。
            if (e.Key == Key.V && e.KeyModifiers == KeyModifiers.Control)
            {
                Point center = Editor.ViewportLocation + new Vector(Editor.ViewportSize.Width, Editor.ViewportSize.Height) / 2;
                _graph.PasteAt(center);
                e.Handled = true;
                return;
            }

            // 修飾キー無しの C: コメント枠を追加(Ctrl+C のコピーとは衝突させない)。
            if (e.Key == Key.C && e.KeyModifiers == KeyModifiers.None)
            {
                _graph.SetSpawnLocation(Editor.MouseLocation);
                _graph.AddCommentCommand.Execute(null);
                e.Handled = true;
                return;
            }

            // F2: 選択中のコメント枠のヘッダをインライン編集する。
            if (e.Key == Key.F2 && e.KeyModifiers == KeyModifiers.None
                && _graph.SelectedNodes.Count == 1
                && _graph.SelectedNodes[0] is CommentNodeViewModel comment)
            {
                EditableLabel? label = Editor.GetVisualDescendants().OfType<EditableLabel>()
                    .FirstOrDefault(l => ReferenceEquals(l.DataContext, comment));
                label?.BeginEdit();
                e.Handled = true;
            }
        }

        // コメント枠の自前リサイズ。寸法計算は VM(CommentNodeViewModel.ResizeFrom)側。
        // ビューはグリップの向き(Tag)とドラッグ量(e.Vector)を渡すだけ。
        private void OnGripDragDelta(object? sender, VectorEventArgs e)
        {
            if (e.Source is Thumb thumb && thumb.DataContext is CommentNodeViewModel vm
                && vm.ResizeFrom(thumb.Tag as string, e.Vector.X, e.Vector.Y))
            {
                e.Handled = true;
            }
        }

        private void OnDataContextChanged(object? sender, EventArgs e)
        {
            if (_graph != null)
            {
                _graph.CommentCreated -= OnCommentCreated;
            }
            _graph = DataContext as MaterialGraphViewModel;
            if (_graph != null)
            {
                // クリップボードは TopLevel 依存(=ビューしか辿れない)ため、遅延解決アダプタを VM へ注入する。
                _graph.Clipboard = new AvaloniaClipboard(() => TopLevel.GetTopLevel(this)?.Clipboard);
                // File > Close 用のクローズ操作(実行時にホスト Window を解決する)。
                _graph.CloseWindow = () => (TopLevel.GetTopLevel(this) as Window)?.Close();
                _graph.CommentCreated += OnCommentCreated;
            }
        }

        // コメント枠を作ったら、コンテナ生成後にヘッダの EditableLabel を編集状態にする。
        private void OnCommentCreated(CommentNodeViewModel comment)
        {
            // レイアウト(コンテナ/テンプレート適用)完了後に探す必要があるため Post で遅延。
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                EditableLabel? label = Editor.GetVisualDescendants().OfType<EditableLabel>()
                    .FirstOrDefault(l => ReferenceEquals(l.DataContext, comment));
                label?.BeginEdit();
            }, Avalonia.Threading.DispatcherPriority.Loaded);
        }

        // 接続は Nodify 正規の経路で行う: NodifyEditor 自身がコネクタイベントを購読し、
        // editor 直属の ConnectionCompletedCommand を (Source, Target) タプルで実行する。
        // これは editor の DataContext を継承するので XAML で {Binding CompleteConnectionCommand} で配線済み。

        // 右ドラッグのパン中だけカーソルを「移動(SizeAll)」に切り替える。
        private void WirePanCursor()
        {
            var panCursor = new Cursor(StandardCursorType.SizeAll);
            Editor.PropertyChanged += (_, e) =>
            {
                if (e.Property == NodifyEditor.IsPanningProperty)
                {
                    Editor.Cursor = Editor.IsPanning ? panCursor : Cursor.Default;
                }
            };
        }

        // ===== 追加パレット(グラフ背景の右クリック: 検索付き SearchPalette)=====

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
        /// 項目と実行は VM(BuildPaletteItems)、ここは表示(Flyout)だけ。
        /// テスト容易化のため source を受け取り、開いたら true を返す。
        /// </summary>
        internal bool TryOpenBackgroundPalette(Visual? source)
        {
            if (_graph == null)
            {
                return false;
            }
            // ノード上(ItemContainer の中)なら背景メニューは出さない。
            if (source != null && source.GetSelfAndVisualAncestors().OfType<ItemContainer>().Any())
            {
                return false;
            }

            _graph.SetSpawnLocation(Editor.MouseLocation); // 追加先=右クリックしたグラフ座標
            SearchPalette.ShowAt(Editor, _graph.BuildPaletteItems());
            return true;
        }

        // 選択ノード → DetailPanel は VM(MaterialGraphViewModel.NodeDetails)が担い、
        // XAML の DataTemplate(DetailPanelViewModel → DetailPanel)で表示する。
    }
}
