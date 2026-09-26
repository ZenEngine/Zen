using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.VisualTree;
using CommunityToolkit.Mvvm.Input;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Effect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Effect エディタの Ctrl+Z がエフェクトの Undo に届くこと(メインウィンドウと同じ条件で)。
    /// メインウィンドウは「フォーカスできない所のクリックでフォーカスを外す」うえ、窓自身に Ctrl+Z(レベルの Undo)を持つ。
    /// フォーカスがビューの外へ出ると Ctrl+Z はレベルの Undo へ行き、エフェクトの編集が戻らない(不具合の再現条件)。
    /// </summary>
    public sealed class EffectEditorUndoFocusTests
    {
        /// <summary>
        /// MainWindow と同じ振る舞いの窓: 背景クリックでフォーカスを外す + 窓の Ctrl+Z。Ctrl+Z の宛先はメインウィンドウと同じ約束 =
        /// アクティブなタブが Undo 履歴(<see cref="ZenEditor.UI.IEditorTabDocument.UndoHistory"/>)を持っていればそちら、無ければレベル。
        /// </summary>
        private sealed class ShellLikeWindow : Window
        {
            public int GlobalUndoCount;

            public ZenEditor.UI.IEditorTabDocument? ActiveTab { get; set; }

            public ShellLikeWindow()
            {
                KeyBindings.Add(new KeyBinding
                {
                    Gesture = new KeyGesture(Key.Z, KeyModifiers.Control),
                    Command = new RelayCommand(() =>
                    {
                        if (ActiveTab?.UndoHistory is { } history)
                        {
                            history.Undo();
                        }
                        else
                        {
                            GlobalUndoCount++;
                        }
                    }),
                });
                AddHandler(PointerPressedEvent, (_, e) =>
                {
                    for (Visual? v = e.Source as Visual; v != null; v = v.GetVisualParent())
                    {
                        if (v is InputElement { Focusable: true })
                        {
                            return;
                        }
                    }
                    FocusManager?.ClearFocus();
                }, RoutingStrategies.Tunnel, handledEventsToo: true);
            }
        }

        private static (EffectEditorViewModel Vm, EffectEditorView View, ShellLikeWindow Window) Mount(EffectAsset asset)
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new EffectEditorViewModel(provider.GetRequiredService<IAssetManager>(), new ZenEditor.DetailPanel.PropertyEditorRegistry(),
                detailCustomizations: new EffectDetailCustomizations());
            vm.SetDocument(new ZenEditor.Effect.Editing.EffectDocument(asset, EffectModuleLibrary.Load()), AssetId.New(), "/Game/FX/FX_Test");
            var view = new EffectEditorView { DataContext = vm };
            var window = new ShellLikeWindow { Content = view, Width = 1400, Height = 900, ActiveTab = vm };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        private static void Click(Window window, Visual target)
        {
            Point p = target.TranslatePoint(new Point(target.Bounds.Width / 2, target.Bounds.Height / 2), window)!.Value;
            window.MouseDown(p, MouseButton.Left);
            window.MouseUp(p, MouseButton.Left);
            window.UpdateLayout();
        }

        private static float DragValue(EffectEditorViewModel vm) =>
            vm.Document!.Asset.Parts[0].Behavior.First(m => m.Module == "Zen.Drag").Params.FirstOrDefault(p => p.Name == "drag")?.Value.X
            ?? float.NaN;

        [AvaloniaFact]
        public void CtrlZ_AfterClickingANonFocusableLabel_UndoesTheEffectEdit()
        {
            (EffectEditorViewModel vm, EffectEditorView view, ShellLikeWindow window) = Mount(EffectPresets.Sparks());
            EffectParamEditor drag = vm.Stack.OfType<EffectModuleNode>().First(n => n.Instance.Module == "Zen.Drag").Params.Single();
            drag.ValueField!.Handle.SetDouble(2.0);
            Assert.Equal(2f, DragValue(vm));

            // 欄の見出し(ラベル = フォーカスできない)をクリック → Ctrl+Z
            TextBlock lane = view.GetVisualDescendants().OfType<TextBlock>().First(t => t.Text == "On birth");
            Click(window, lane);
            window.KeyPressQwerty(PhysicalKey.Z, RawInputModifiers.Control);

            Assert.Equal(0, window.GlobalUndoCount); // レベルの Undo へ行かない
            Assert.Equal(0.5f, DragValue(vm));
        }

        [AvaloniaFact]
        public void CtrlZ_AfterClickingResetButton_RestoresTheOverride()
        {
            (EffectEditorViewModel vm, EffectEditorView view, ShellLikeWindow window) = Mount(EffectPresets.Sparks());
            EffectModuleNode node = vm.Stack.OfType<EffectModuleNode>().First(n => n.Instance.Module == "Zen.Drag");
            view.FindControl<ListBox>("StackList")!.ScrollIntoView(node);
            window.UpdateLayout();
            EffectParamEditor drag = node.Params.Single();
            Assert.True(drag.IsOverridden);

            // 行の ↺(押すと上書きが外れ、ボタン自身が消える)
            Button reset = view.GetVisualDescendants().OfType<Button>()
                .First(b => ReferenceEquals(b.DataContext, drag) && b.Content as string == "↺");
            Assert.True(reset.IsEffectivelyVisible);
            // マウスで押したのと同じ状態: ボタンにフォーカス → 押す(上書きが外れてボタン自身が消える)
            reset.Focus();
            reset.Command!.Execute(reset.CommandParameter);
            window.UpdateLayout();
            Assert.True(float.IsNaN(DragValue(vm))); // 上書きが外れた(= モジュールの既定)
            window.KeyPressQwerty(PhysicalKey.Z, RawInputModifiers.Control);

            Assert.Equal(0, window.GlobalUndoCount);
            Assert.Equal(0.5f, DragValue(vm));
        }
    }
}
