using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Reactive;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Markup.Xaml;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Input;
using ZenEditor.Controls;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.App
{
    public partial class MainWindow : Window
    {
        private static bool s_dockDragHooked;
        private Menu _mainMenu = null!;
        private UI.EditorTabHostPanel _editorTabs = null!;
        private InputManager? _input;

        public MainWindow()
        {
            InitializeComponent();
            // タブ/ペインのドラッグ中はネイティブビューポートを隠す(airspace 回避: ビューポートの上へも
            // ドロップできる)。浮き窓の移動ドラッグは DockFactory.OnWindowMoveDrag* が同じスイッチを叩く。
            // ドラッグはメインではなく「浮き窓側の DockControl」から始まることが多い(IsDraggingDock はドラッグ元に立つ)
            // ので、特定インスタンスではなくプロパティのグローバル変更ストリームで全 DockControl を拾う。
            if (!s_dockDragHooked)
            {
                s_dockDragHooked = true;
                Dock.Avalonia.Controls.DockControl.IsDraggingDockProperty.Changed.Subscribe(
                    new AnonymousObserver<AvaloniaPropertyChangedEventArgs<bool>>(e =>
                        NativeHostSuppression.Set("DockControl#" + e.Sender.GetHashCode(), e.NewValue.GetValueOrDefault())));
            }
            // タイトルバー(ドラッグ/最大化/キャプションボタン)は共有 EditorTitleBar が担う。
            _mainMenu = this.FindControl<EditorTitleBar>("TitleBar")!.Menu;

            // ドッキングされたアセットタブがアクティブな間は、タイトルバーのメニューを
            // そのタブのメニュー(EditorTab.MenuItems)へ差し替える(Level タブで本体メニューに戻る)。
            // **同期で**処理すること: タブのドラッグ分離は detach → 新窓 attach を同一イベント内で行うため、
            // ここを Post にするとタイトルバーが MenuItem 群を握ったまま新窓側が同じインスタンスを
            // 取り込み、二重親付け(visual parent 例外)でクラッシュする。
            _editorTabs = this.FindControl<UI.EditorTabHostPanel>("EditorTabs")!;
            _editorTabs.ChromeChanged += BuildMenu;

            BuildMenu();
            if (EditorUI.Menus != null)
            {
                EditorUI.Menus.Changed += () => Dispatcher.UIThread.Post(BuildMenu);
            }

            // フォーカス不可な背景(空白・ラベル等)をクリックしたら、
            // 入力中の TextBox 等からフォーカスを外す。トンネルで最初に見て、子が
            // Handled にしても拾えるよう handledEventsToo を付ける。
            AddHandler(
                PointerPressedEvent,
                OnGlobalPointerPressedClearFocus,
                Avalonia.Interactivity.RoutingStrategies.Tunnel,
                handledEventsToo: true);
        }

        /// <summary>composition root が構築した入力ルータを装着する(窓に locator を持たせない)。</summary>
        public void AttachInput(InputManager input) => _input = input;

        /// <summary>メニューの活性表示を更新する(Undo/Redo の可否変化など)。</summary>
        public void RebuildMenu() => Dispatcher.UIThread.Post(BuildMenu);

        // クリック先(とその祖先)に focusable な要素が無い=背景クリックならフォーカス解除。
        private void OnGlobalPointerPressedClearFocus(object? sender, PointerPressedEventArgs e)
        {
            for (Visual? v = e.Source as Visual; v != null; v = v.GetVisualParent())
            {
                if (v is InputElement { Focusable: true })
                {
                    return; // ボタン・TextBox・行など focusable 上のクリックは通常処理に任せる。
                }
            }
            FocusManager?.ClearFocus();
        }

        private void BuildMenu()
        {
            // アセットタブ(Material/Prefab 等)がアクティブ: タイトルバーのメニュー=そのタブのメニュー。
            // タブ側の項目コントロールをそのまま載せる(タブが別窓へ出て行けば向こうのメニュー行が引き取る)。
            // メニューを持たないタブでも本体メニューは出さない(Level 以外の文脈で Level 用コマンドを
            // 見せると誤操作の元。Level タブへ戻れば本体メニューが復帰する)。
            if (_editorTabs.ActiveTab is { IsPermanent: false } activeTab)
            {
                _mainMenu.ItemsSource = activeTab.MenuItems;
                return;
            }
            IMenuService? menus = EditorUI.Menus;
            if (menus == null)
            {
                return;
            }

            var ctx = new CommandContext
            {
                Keys = EditorUI.ContextKeys?.Snapshot() ?? ContextSnapshot.Empty,
            };
            IReadOnlyList<MenuNode> nodes = menus.Build(MenuIds.MainMenu, ctx);
            // トップレベルのメニューバーでは区切り線は描画しない（横並びで不自然なため）。
            var topLevel = new List<MenuNode>();
            foreach (MenuNode n in nodes)
            {
                if (!n.IsSeparator) { topLevel.Add(n); }
            }
            _mainMenu.ItemsSource = AvaloniaMenuFactory.BuildItems(topLevel);
        }

        private void InitializeComponent()
        {
            AvaloniaXamlLoader.Load(this);
        }
    }
}
