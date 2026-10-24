using System;
using System.Collections.Generic;
using System.Linq;
using Dock.Model.Controls;
using Dock.Model.Core;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.App.Docking;
using ZenEditor.ContentBrowser.Services;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI.Panes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Outliner / Content Browser を複数開ける仕組み: ペイン単位 lease(DI スコープ)、追加ペインの開閉と破棄、
    /// Reset 前の全域回収(隠し/ピン留め含む)、台帳のアクティブ解決、後から開いた Outliner の初期同期。
    /// </summary>
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public class MultiPaneTests
    {
        // ===== lease / factory =====

        private sealed class DisposableVm : IDisposable
        {
            public int DisposeCount;
            public void Dispose() => DisposeCount++;
        }

        [Fact]
        public void ScopedPaneFactory_DisposingLease_DisposesVmOnce_AndDoesNotPinItInRoot()
        {
            var services = new ServiceCollection();
            services.AddTransient<DisposableVm>();
            services.AddSingleton<IPaneFactory<DisposableVm>, ScopedPaneFactory<DisposableVm>>();
            using ServiceProvider provider = services.BuildServiceProvider();

            IPaneFactory<DisposableVm> factory = provider.GetRequiredService<IPaneFactory<DisposableVm>>();
            PaneLease<DisposableVm> a = factory.Create();
            PaneLease<DisposableVm> b = factory.Create();
            Assert.NotSame(a.Value, b.Value);

            a.Dispose();
            a.Dispose(); // 冪等
            Assert.Equal(1, a.Value.DisposeCount);
            Assert.Equal(0, b.Value.DisposeCount); // 他ペインには波及しない
            b.Dispose();
            Assert.Equal(1, b.Value.DisposeCount);
        }

        // ===== registry =====

        [Fact]
        public void PaneRegistry_ActiveIsLastFocused_FallsBackToFirst_AndForgetsUnregistered()
        {
            var registry = new ContentBrowserPaneRegistry();
            Assert.Null(registry.Active);

            var a = new PaneStub();
            var b = new PaneStub();
            registry.Register(a);
            registry.Register(b);
            registry.Register(b); // 二重登録しない
            Assert.Equal(2, registry.Panes.Count);
            Assert.Same(a, registry.Active); // 未フォーカス → 最初に開いたペイン

            registry.NotifyFocused(b);
            Assert.Same(b, registry.Active);

            registry.Unregister(b);
            Assert.Same(a, registry.Active); // 閉じたペインを指し続けない
            registry.Unregister(a);
            Assert.Null(registry.Active);
        }

        private sealed class PaneStub : IContentBrowserPane
        {
            public string CurrentFolder => "/";
            public string? Revealed;
            public void RevealAsset(string assetVirtualPath) => Revealed = assetVirtualPath;
        }

        [Fact]
        public void NavigatorBroker_RevealsOnActivePane_AndIsNoOpWithoutPanes()
        {
            var registry = new ContentBrowserPaneRegistry();
            var broker = new ContentBrowserNavigatorBroker(registry);
            broker.RevealAsset("/x.asset"); // ペインなしでも落ちない

            var a = new PaneStub();
            var b = new PaneStub();
            registry.Register(a);
            registry.Register(b);
            registry.NotifyFocused(b);
            broker.RevealAsset("/Content/M.mat");
            Assert.Null(a.Revealed);
            Assert.Equal("/Content/M.mat", b.Revealed);
        }

        // ===== dock: open / close / reset =====

        private sealed class CountingFactory : IPaneFactory<object>
        {
            public readonly List<DisposableVm> Created = new();
            public PaneLease<object> Create()
            {
                var vm = new DisposableVm();
                Created.Add(vm);
                return new PaneLease<object>(vm, vm);
            }
        }

        private static IEnumerable<IDockable> All(IDockable d)
        {
            yield return d;
            if (d is IDock dock && dock.VisibleDockables != null)
            {
                foreach (IDockable c in dock.VisibleDockables)
                {
                    foreach (IDockable x in All(c)) { yield return x; }
                }
            }
        }

        private static (DockFactory Factory, IRootDock Root, CountingFactory Outliners, CountingFactory Browsers) Setup()
        {
            var outliners = new CountingFactory();
            var browsers = new CountingFactory();
            var factory = new DockFactory(outliners, browsers, new object(), new object(), new object(), new object());
            IRootDock root = factory.CreateLayout();
            factory.InitLayout(root);
            return (factory, root, outliners, browsers);
        }

        [Fact]
        public void OpenExtraPane_AddsNextToPrimary_WithUniqueId_AndActivates()
        {
            (DockFactory factory, IRootDock root, _, CountingFactory browsers) = Setup();
            ITool primary = All(root).OfType<ITool>().First(t => t.Id == "ContentBrowser");

            ToolViewModelBase? second = factory.OpenExtraPane("ContentBrowser");
            ToolViewModelBase? third = factory.OpenExtraPane("ContentBrowser");
            Assert.NotNull(second);
            Assert.NotNull(third);
            Assert.NotEqual(second!.Id, third!.Id);
            Assert.NotEqual("ContentBrowser", second.Id);
            Assert.True(second.IsExtraPane);
            Assert.Same(primary.Owner, second.Owner); // 1 個目と同じ dock にタブとして並ぶ
            Assert.Same(third, ((IDock)primary.Owner!).ActiveDockable);
            Assert.Equal(3, browsers.Created.Count);
            Assert.Null(factory.OpenExtraPane("Details")); // 複数化していないパネルは開けない
        }

        [Fact]
        public void CloseExtraPane_RemovesAndDisposes_ButPrimaryIsOnlyHidden()
        {
            (DockFactory factory, IRootDock root, CountingFactory outliners, _) = Setup();
            ITool primary = All(root).OfType<ITool>().First(t => t.Id == "Outliner");
            ToolViewModelBase extra = factory.OpenExtraPane("Outliner")!;
            DisposableVm extraVm = outliners.Created[1];

            factory.CloseDockable(extra);
            Assert.DoesNotContain(extra, All(root));
            Assert.DoesNotContain(extra, root.HiddenDockables ?? new List<IDockable>());
            Assert.Equal(1, extraVm.DisposeCount);

            factory.CloseDockable(primary);
            Assert.Contains(primary, root.HiddenDockables!);
            Assert.Equal(0, outliners.Created[0].DisposeCount); // 1 個目は「隠す」だけ(Window メニューから復帰する)
        }

        [Fact]
        public void DisposeOwnedPanes_CoversVisibleHiddenAndPinned_Deduplicated()
        {
            (DockFactory factory, IRootDock root, CountingFactory outliners, CountingFactory browsers) = Setup();
            ITool primaryOutliner = All(root).OfType<ITool>().First(t => t.Id == "Outliner");
            ToolViewModelBase extraBrowser = factory.OpenExtraPane("ContentBrowser")!;
            ToolViewModelBase extraOutliner = factory.OpenExtraPane("Outliner")!;

            factory.CloseDockable(primaryOutliner);          // → HiddenDockables
            factory.PinDockable(extraOutliner);              // → PinnedDockables
            Assert.Contains(primaryOutliner, root.HiddenDockables!);

            DockFactory.DisposeOwnedPanes(root);

            Assert.All(outliners.Created, vm => Assert.Equal(1, vm.DisposeCount));
            Assert.All(browsers.Created, vm => Assert.Equal(1, vm.DisposeCount));
            // 二重に走査しても Dispose は 1 回(lease が冪等)。
            DockFactory.DisposeOwnedPanes(root);
            Assert.All(outliners.Created, vm => Assert.Equal(1, vm.DisposeCount));
            _ = extraBrowser;
        }

        // ===== outliner: initial sync + dispose =====

        private sealed class FakeOutlinerSource : IOutlinerDataSource
        {
            public LevelAsset? Level { get; set; }
            public event Action? Changed;
            public event Action<SceneChangeBatch>? Edited;
            public int ChangedSubscribers => Changed?.GetInvocationList().Length ?? 0;
            public int EditedSubscribers => Edited?.GetInvocationList().Length ?? 0;
            public IReadOnlyList<Entity> LastSelected = Array.Empty<Entity>();
            public void SetSelectedEntities(IReadOnlyList<Entity> entities) => LastSelected = entities;
            public bool CanReparent(Entity entity, Entity? newParent) => false;
            public void Reparent(Entity entity, Entity? newParent, int index) { }
            public void DeleteEntities(IReadOnlyList<Entity> entities) { }
            public void Rename(Entity entity, string newName) { }
        }

        [Fact]
        public void OutlinerOpenedLater_ReflectsExistingSelection_AndDisposeUnsubscribes()
        {
            var level = new LevelAsset { Name = "L" };
            var e1 = new Entity("A") { Id = new EntityId(1) };
            var e2 = new Entity("B") { Id = new EntityId(2) };
            level.Entities.Add(e1);
            level.Entities.Add(e2);
            var source = new FakeOutlinerSource { Level = level };
            var selection = new SelectionService(new UndoRedoHistory());
            selection.SetSelection(new object[] { e2 });

            var vm = new SceneOutlinerViewModel(source, selection);
            Assert.Equal(new object[] { e2 }, vm.GetSelectedItems().OfType<EntityTreeItemViewModel>().Select(x => (object)x.Entity));
            Assert.Equal(1, source.ChangedSubscribers);
            Assert.Equal(1, source.EditedSubscribers);

            vm.Dispose();
            Assert.Equal(0, source.ChangedSubscribers);
            Assert.Equal(0, source.EditedSubscribers);
            // 解除後の外部選択変更はこのペインへ届かない(生きていれば e1 に切り替わる)。
            selection.SetSelection(new object[] { e1 });
            Assert.Equal(new object[] { e2 }, vm.GetSelectedItems().OfType<EntityTreeItemViewModel>().Select(x => (object)x.Entity));
        }
    }
}
