using System.Linq;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless.XUnit;
using Avalonia.Interactivity;
using Avalonia.Styling;
using Avalonia.Threading;
using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// ネスト式表示モードメニューの **ItemContainerTheme 束縛**が実コントロールで効くことのヘッドレステスト
    /// (VM テストは状態規約のみ = XAML の Header/ToggleType/IsChecked/Command/ネストの自己参照が
    /// 生成 MenuItem に実際に流れるかはここでしか検証できない)。
    /// </summary>
    public sealed class ViewModeDropDownTests
    {
        private static (ViewModeMenuViewModel Menu, Menu Host, Window Window, ControlTheme Theme) Build()
        {
            ViewModeMenuViewModel vm = new(ViewModeMenuViewModel.BuildSceneModes(includePathTracer: true), _ => { });
            ViewModeDropDown dropDown = new() { DataContext = vm };
            // ドロップダウンの Resources から本番と同じテーマを取り、生成経路が同じ Menu(ItemsControl)へ適用する
            // (MenuFlyout/サブメニューのポップアップはヘッドレスで実体化されないため、コンテナ生成は
            // トップレベルで検証し、ネストは「テーマの自己参照が親コンテナへ伝播した」ことで担保する)。
            ControlTheme theme = Assert.IsType<ControlTheme>(dropDown.Resources["ViewModeMenuItemTheme"]);
            Menu host = new() { ItemsSource = vm.Roots, ItemContainerTheme = theme, DataContext = vm };
            Window window = new() { Content = new StackPanel { Children = { dropDown, host } } };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            return (vm, host, window, theme);
        }

        private static MenuItem Container(ItemsControl owner, string header)
        {
            for (int i = 0; i < owner.ItemCount; ++i)
            {
                if (owner.ContainerFromIndex(i) is MenuItem item && Equals(item.Header, header))
                {
                    return item;
                }
            }
            Assert.Fail($"MenuItem '{header}' が生成されていない");
            return null!;
        }

        [AvaloniaFact]
        public void ThemeBindsHeaderRadioAndParentCheck()
        {
            (ViewModeMenuViewModel vm, Menu host, Window window, _) = Build();
            try
            {
                MenuItem mph = Container(host, "MPH");
                Assert.Equal(MenuItemToggleType.Radio, mph.ToggleType);
                Assert.False(mph.IsChecked);
                Assert.Equal(vm.Roots.First(r => r.Name == "MPH").Children.Count, mph.ItemCount); // Children が ItemsSource に束縛 // Children が ItemsSource に束縛されている

                // VM 側で子孫を選択 → 親 MenuItem の IsChecked(●)が OneWay で立つ。
                vm.SetCurrent(16);
                Dispatcher.UIThread.RunJobs();
                Assert.True(mph.IsChecked);
                Assert.False(Container(host, "Lit").IsChecked);

                // 別枝へ → 親の●が消える。
                vm.SetCurrent(0);
                Dispatcher.UIThread.RunJobs();
                Assert.False(mph.IsChecked);
                Assert.True(Container(host, "Lit").IsChecked);
            }
            finally
            {
                window.Close();
            }
        }

        /// <summary>右クリックメニューと同じく、区分(View Mode / Material / Buffers / Visualize)の変わり目に見出しが入る。</summary>
        [AvaloniaFact]
        public void FlyoutItems_HaveSectionHeadersAtEachSection()
        {
            ViewModeMenuViewModel vm = new(ViewModeMenuViewModel.BuildSceneModes(includePathTracer: true), _ => { });
            ViewModeDropDown dropDown = new() { DataContext = vm };
            var flyout = Assert.IsType<MenuFlyout>(dropDown.FindControl<DropDownButton>("Button")!.Flyout);

            string[] layout = flyout.ItemsSource!.Cast<object>()
                .Select(i => i is ZenEditor.UI.MenuSectionHeader h ? $"[{h.Title}]" : ((ViewModeNode)i).Name).ToArray();
            Assert.Equal(new[]
            {
                "[View Mode]", "Lit", "Unlit", "Wireframe", "Path Traced",
                "[Material]", "Albedo", "Normal", "Roughness", "Metallic", "Emissive", "Material AO",
                "[Buffers]", "Depth", "SSAO", "SceneColorHDR", "Buffers",
                "[Visualize]", "Lighting", "Assets", "Diagnostics", "MPH", "Terrain",
            }, layout);
        }

        [AvaloniaFact]
        public void NestedThemePropagatesAndClickSelects()
        {
            (ViewModeMenuViewModel vm, Menu host, Window window, ControlTheme theme) = Build();
            try
            {
                // ネスト: テーマ内の自己参照 `ItemContainerTheme={DynamicResource ViewModeMenuItemTheme}` が
                // 解決され、グループ(親)コンテナが**同じテーマ**を子コンテナ用に持つ = 子も同じ束縛で生成される。
                MenuItem mph = Container(host, "MPH");
                Assert.Same(theme, mph.ItemContainerTheme);
                Assert.Equal(vm.Roots.First(r => r.Name == "MPH").Children.Count, mph.ItemCount); // Children が ItemsSource に束縛

                // クリック(Click ルーティングイベント → Command(CommandParameter=ノード)実行)で選択が VM に流れる。
                MenuItem wireframe = Container(host, "Wireframe");
                Assert.NotNull(wireframe.Command);
                Assert.Same(wireframe.DataContext, wireframe.CommandParameter);
                wireframe.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
                Dispatcher.UIThread.RunJobs();
                Assert.Equal(6, vm.Current);
                Assert.Equal("Wireframe", vm.CurrentLabel);
                Assert.True(wireframe.IsChecked);
                Assert.False(Container(host, "Lit").IsChecked);
            }
            finally
            {
                window.Close();
            }
        }
    }
}
