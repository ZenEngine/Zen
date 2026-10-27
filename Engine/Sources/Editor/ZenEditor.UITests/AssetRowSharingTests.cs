using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.App;
using ZenEditor.AssetTools.Controls;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.ContentBrowser.Views;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.UI.Panes;

namespace ZenEditor.UITests
{
    /// <summary>
    /// アセットの行表示はエディタで 1 つ(<see cref="AssetRow"/>): コンテンツブラウザのリスト表示と、詳細パネルの
    /// アセットピッカーが同じ行で並ぶ。ピッカーは矢印キーで候補を見て回れて(確定しない)、クリック / Enter で確定する。
    /// </summary>
    public sealed class AssetRowSharingTests
    {
        private sealed class FakeRegistry : IAssetRegistry
        {
            public List<AssetRecord> Records { get; } = new();
            public IEnumerable<AssetRecord> Enumerate() => Records;
            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.Path == virtualPath);
                return record.Path != null;
            }
            public bool TryGetAsset(AssetId id, out AssetRecord record)
            {
                record = Records.FirstOrDefault(r => r.AssetId == id);
                return record.Path != null;
            }
        }

        private static (AssetPickerButton Picker, AssetListView List, FakeRegistry Registry, Window Window) OpenPicker(int currentIndex)
        {
            var registry = new FakeRegistry();
            registry.Records.Add(new AssetRecord("/Game/A/M_Brick.znasset", AssetId.New(), new AssetTypeId(1)));
            registry.Records.Add(new AssetRecord("/Game/A/M_Stone.znasset", AssetId.New(), new AssetTypeId(1)));
            registry.Records.Add(new AssetRecord("/Game/B/M_Wood.znasset", AssetId.New(), new AssetTypeId(1)));
            var picker = new AssetPickerButton { Registry = registry, SelectedId = registry.Records[currentIndex].AssetId };
            var window = new Window { Width = 600, Height = 600, Content = new StackPanel { Children = { picker } } };
            window.Show();
            window.UpdateLayout();
            picker.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent)); // 候補の取り直し
            picker.Flyout!.ShowAt(picker);
            Dispatcher.UIThread.RunJobs();
            AssetListView list = ((Panel)((Flyout)picker.Flyout).Content!).Children.OfType<AssetListView>().Single();
            return (picker, list, registry, window);
        }

        [AvaloniaFact]
        public void Picker_ShowsCandidatesAsSharedRows_AndOpensOnTheCurrentValueWithoutCommitting()
        {
            (AssetPickerButton picker, AssetListView list, FakeRegistry registry, _) = OpenPicker(currentIndex: 1);

            Assert.Equal(AssetRow.DefaultIconSize, list.RowImageSize);
            Assert.NotEmpty(list.GetVisualDescendants().OfType<AssetRow>()); // 共有の行
            var current = Assert.IsType<AssetListItem>(list.SelectedItem);   // 今の値を選んで見せる
            Assert.Equal(registry.Records[1].AssetId, current.Id);
            Assert.Equal(registry.Records[1].AssetId, picker.SelectedId);    // 確定はしていない
            Assert.True(picker.Flyout!.IsOpen);
            Assert.Equal("M_Stone", current.Name);
            Assert.EndsWith("/Game/A", current.RowSubtitle);                   // 2 行目 = 型 · 場所
        }

        [AvaloniaFact]
        public void Picker_ArrowKeysBrowseWithoutCommitting_EnterCommits()
        {
            (AssetPickerButton picker, AssetListView list, FakeRegistry registry, Window window) = OpenPicker(currentIndex: 0);
            ListBoxItem selectedContainer = (ListBoxItem)list.ContainerFromItem(list.SelectedItem!)!;
            selectedContainer.Focus();

            window.KeyPressQwerty(PhysicalKey.ArrowDown, RawInputModifiers.None);
            Dispatcher.UIThread.RunJobs();
            Assert.Equal(registry.Records[1].AssetId, ((AssetListItem)list.SelectedItem!).Id); // 移動した
            Assert.Equal(registry.Records[0].AssetId, picker.SelectedId);                      // 確定していない
            Assert.True(picker.Flyout!.IsOpen);

            window.KeyPressQwerty(PhysicalKey.Enter, RawInputModifiers.None);
            Dispatcher.UIThread.RunJobs();
            Assert.Equal(registry.Records[1].AssetId, picker.SelectedId); // Enter で確定
            Assert.False(picker.Flyout.IsOpen);
        }

        // ===== コンテンツブラウザのリスト表示 =====

        private sealed class NoopOperationsBridge : ZenEditor.Operations.Hosting.IMainThreadInvoker, ZenEditor.Operations.Editor.IEditorLifetime
        {
            public Task<T> InvokeAsync<T>(Func<Task<T>> func, CancellationToken cancellation) => func();
            public bool RequestShutdown() => false;
        }

        private sealed class HeadlessClipboard : IClipboardService
        {
            public Task SetTextAsync(string text) => Task.CompletedTask;
            public Task<string?> GetTextAsync() => Task.FromResult<string?>(null);
        }

        /// <summary>設定の保存先(メモリ)。テストが実ファイルへ書かないように差し替える。</summary>
        private sealed class MemoryConfig : ZenEditor.Settings.IConfigService
        {
            private readonly Dictionary<Type, object> _saved = new();
            public int SaveCount { get; private set; }
            public T Load<T>() where T : new() => _saved.TryGetValue(typeof(T), out object? v) ? (T)v : new T();
            public void Save<T>(T instance) where T : new()
            {
                _saved[typeof(T)] = instance!;
                SaveCount++;
            }
            public ZenEditor.Settings.ConfigEditSession Open<T>() where T : new() => throw new NotSupportedException();
            public ZenEditor.Settings.ConfigEditSession Open(Type type) => throw new NotSupportedException();
        }

        private static ServiceProvider BuildEditorServices(MemoryConfig config)
        {
            var services = new ServiceCollection();
            ServiceConfig.RegisterModules(services);
            services.AddSingleton(new ZenProject());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            services.AddSingleton<IClipboardService>(_ => new HeadlessClipboard());
            var bridge = new NoopOperationsBridge();
            services.AddSingleton<ZenEditor.Operations.Hosting.IMainThreadInvoker>(bridge);
            services.AddSingleton<ZenEditor.Operations.Editor.IEditorLifetime>(bridge);
            services.AddSingleton<ZenEditor.Settings.IConfigService>(config); // 後勝ち
            // ランタイムが生成するスキーマのファイルに頼らない(無い環境では型の表の解決が例外になる)。
            services.AddSingleton<ZenEditor.Reflection.TypeRegistry>(ZenEditor.Reflection.Mock.MockSchemaProvider.Build());
            return services.BuildServiceProvider();
        }

        [AvaloniaFact]
        public async Task ContentBrowser_ThumbnailSize_DrivesTilesAndRows_AndViewSettingsPersist()
        {
            var config = new MemoryConfig();
            await using (ServiceProvider provider = BuildEditorServices(config))
            {
                using PaneLease<ContentBrowserViewModel> lease = provider.GetRequiredService<IPaneFactory<ContentBrowserViewModel>>().Create();
                AssetViewModel vm = lease.Value.AssetViewModel;
                var view = new AssetView { DataContext = vm };
                var window = new Window { Width = 600, Height = 400, Content = view };
                window.Show();
                window.UpdateLayout();
                var tiles = view.FindControl<ZenEditor.Controls.TileView>("Tiles")!;
                Assert.Equal(96, tiles.ItemWidth); // 既定 = 中(画像 80)

                vm.SetThumbnailSizeCommand.Execute(AssetThumbnailSize.Large);
                Assert.Equal(128 + 16, tiles.ItemWidth);
                Assert.Equal(128 + 80, tiles.ItemHeight);
                Assert.Equal(48, vm.RowIconSize);
                Assert.True(vm.IsLargeThumbnails);
                vm.ShowListCommand.Execute(null);
                window.Close();
            }

            // 次に開いたコンテンツブラウザも同じ見た目(ユーザー層に保存された設定を読む)。
            await using (ServiceProvider provider = BuildEditorServices(config))
            {
                using PaneLease<ContentBrowserViewModel> lease = provider.GetRequiredService<IPaneFactory<ContentBrowserViewModel>>().Create();
                AssetViewModel reopened = lease.Value.AssetViewModel;
                Assert.True(reopened.IsListView);
                Assert.Equal(AssetThumbnailSize.Large, reopened.ThumbnailSize);
            }
        }

        [AvaloniaFact]
        public async Task ContentBrowser_ListMode_SwapsToRows_WithTheSharedRow_AndBack()
        {
            await using ServiceProvider provider = BuildEditorServices(new MemoryConfig()); // RuntimeChannel は非同期破棄のみ
            using PaneLease<ContentBrowserViewModel> lease = provider.GetRequiredService<IPaneFactory<ContentBrowserViewModel>>().Create();
            AssetViewModel vm = lease.Value.AssetViewModel;

            var view = new AssetView { DataContext = vm };
            var window = new Window { Width = 600, Height = 400, Content = view };
            window.Show();
            window.UpdateLayout();
            var tiles = view.FindControl<ZenEditor.Controls.TileView>("Tiles")!;
            Assert.Empty(tiles.GetVisualDescendants().OfType<VirtualizingStackPanel>()); // 既定 = タイル

            vm.ShowListCommand.Execute(null);
            window.UpdateLayout();
            Assert.True(vm.IsListView);
            Assert.Contains("list", tiles.Classes);
            Assert.NotEmpty(tiles.GetVisualDescendants().OfType<VirtualizingStackPanel>());

            // リストの行 = 共有の AssetRow(2 行目 = 型 · 場所。ピッカーと同じ書式)。
            var item = new AssetViewItem(new ContentItem("M_Brick", "/Game/A/M_Brick.znasset", ContentItemKind.Asset,
                "/Game/A/M_Brick.znasset", new AssetTypeId(1), AssetId.New()));
            Control built = ((IDataTemplate)view.Resources["ListItemTemplate"]!).Build(item)!;
            built.DataContext = item;
            AssetRow row = Assert.IsType<AssetRow>(built);
            Assert.Equal(AssetRow.FormatSubtitle(item.TypeName ?? "Unknown", "/Game/A"), row.Subtitle);

            vm.ShowTilesCommand.Execute(null);
            window.UpdateLayout();
            Assert.DoesNotContain("list", tiles.Classes);
            Assert.Empty(tiles.GetVisualDescendants().OfType<VirtualizingStackPanel>());
            window.Close();
        }
    }
}
