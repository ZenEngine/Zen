using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.VisualTree;
using Nodify;
using Nodify.Compatibility;
using ZenEditor.PlacementEditor.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.PlacementEditor.Views
{
    /// <summary>
    /// 配置グラフエディタの View。状態とグラフ操作は <see cref="PlacementGraphViewModel"/>、ここは Nodify の入力ジェスチャと
    /// 追加パレット(グラフ背景の右クリック / シェルフの Add Node)の表示だけを担う(MaterialEditor と同じ切り分け)。
    /// </summary>
    public partial class PlacementGraphEditorView : UserControl
    {
        private const double RightClickPanThreshold = 4.0;
        private Point? _rightPressPoint;

        private PlacementGraphViewModel? Graph => DataContext as PlacementGraphViewModel;

        static PlacementGraphEditorView()
        {
            // 右ボタンドラッグ = パン(MaterialEditor と同じ。EditorGestures は静的シングルトン = 両エディタで同じ値)。
            EditorGestures.Mappings.Editor.Pan.Value = new MouseGesture(MouseAction.RightClick);
            // 左押下系をクリック回数非依存へ(2 回目の押下で配線ドラッグ/選択が始まらない問題。NodifyPressGestures 参照)。
            ZenEditor.UI.Controls.NodifyPressGestures.Apply();
            if (!NodifyEditor.CuttingConnectionTypes.Contains(typeof(CircuitConnection)))
            {
                NodifyEditor.CuttingConnectionTypes.Add(typeof(CircuitConnection));
            }
        }

        public PlacementGraphEditorView()
        {
            InitializeComponent();
            UI.Controls.NodifyEditorStateRecovery.Attach(Editor);
            UI.Controls.NodifyAnchorRefresh.Attach(Editor);
            Editor.AddHandler(PointerPressedEvent, OnEditorPointerPressed, handledEventsToo: true);
            Editor.AddHandler(PointerReleasedEvent, OnEditorPointerReleased, handledEventsToo: true);
            AddButton.Click += (_, _) =>
            {
                if (Graph is { } g)
                {
                    g.SetSpawnLocation(Editor.ViewportLocation + new Vector(Editor.ViewportSize.Width, Editor.ViewportSize.Height) / 2);
                    SearchPalette.ShowAt(AddButton, g.BuildPaletteItems(), showAtPointer: false);
                }
            };
        }

        private void OnEditorPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            _rightPressPoint = e.GetCurrentPoint(this).Properties.IsRightButtonPressed ? e.GetPosition(this) : null;
        }

        private void OnEditorPointerReleased(object? sender, PointerReleasedEventArgs e)
        {
            if (e.InitialPressMouseButton != MouseButton.Right)
            {
                return;
            }
            Point? press = _rightPressPoint;
            _rightPressPoint = null;
            if (press is { } p)
            {
                Point now = e.GetPosition(this);
                double dx = now.X - p.X, dy = now.Y - p.Y;
                if (Math.Sqrt(dx * dx + dy * dy) > RightClickPanThreshold)
                {
                    return; // 右ドラッグ(パン)後はメニューを出さない
                }
            }
            if (TryOpenBackgroundPalette(e.Source as Visual))
            {
                e.Handled = true;
            }
        }

        /// <summary>グラフ背景の右クリックで追加パレットを開く(ノード上では開かない)。</summary>
        internal bool TryOpenBackgroundPalette(Visual? source)
        {
            if (Graph is not { } g)
            {
                return false;
            }
            if (source != null && source.GetSelfAndVisualAncestors().OfType<ItemContainer>().Any())
            {
                return false;
            }
            g.SetSpawnLocation(Editor.MouseLocation);
            SearchPalette.ShowAt(Editor, g.BuildPaletteItems());
            return true;
        }
    }
}
