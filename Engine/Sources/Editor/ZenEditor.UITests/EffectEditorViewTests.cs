using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using ZenEditor.Controls;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Effect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.EffectEditor.Views;
using ZenEditor.Mathematics;

namespace ZenEditor.UITests
{
    /// <summary>
    /// Effect エディタのビューをヘッドレス窓に載せ、スタックの行・選択 → 詳細・パラメータ編集の Undo・診断の印・指標の反映を検証する。
    /// 編集ロジックは Tests/EffectDocumentTests 側。プレビュー(ランタイム)はここでは結ばない(指標の VM だけ差し込む)。
    /// </summary>
    public sealed class EffectEditorViewTests
    {
        private static readonly EffectModuleLibrary Library = EffectModuleLibrary.Load();

        private static (EffectEditorViewModel Vm, EffectEditorView View, Window Window) Mount(EffectAsset asset)
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            ServiceProvider provider = services.BuildServiceProvider();
            var vm = new EffectEditorViewModel(provider.GetRequiredService<IAssetManager>(), new ZenEditor.DetailPanel.PropertyEditorRegistry(),
                detailCustomizations: new EffectDetailCustomizations());
            vm.SetDocument(new ZenEditor.Effect.Editing.EffectDocument(asset, Library), AssetId.New(), "/Game/FX/FX_Test");

            var view = new EffectEditorView { DataContext = vm };
            var window = new Window { Content = view, Width = 1400, Height = 800 };
            window.Show();
            window.UpdateLayout();
            return (vm, view, window);
        }

        /// <summary>スタックのモジュール行の中のパラメータ(行は既定で開いている = 編集子がある)。</summary>
        private static EffectParamEditor ParamOf(EffectEditorViewModel vm, string module, string param) =>
            vm.Stack.OfType<EffectModuleNode>().First(n => n.Instance.Module == module).Params.Single(p => p.Name == param);

        /// <summary>その値の欄の部品(共通の詳細パネルがレジストリで作ったもの)。</summary>
        private static EffectPropertyPresenter PresenterOf(EffectEditorView view, ZenEditor.EffectEditor.Properties.EffectValueField? field) =>
            view.GetVisualDescendants().OfType<EffectPropertyPresenter>().First(p => ReferenceEquals(p.Field, field));

        /// <summary>スタックは仮想化されている = 行を画面に入れてから部品を探す。</summary>
        private static void Reveal(EffectEditorViewModel vm, EffectEditorView view, Window window, string module)
        {
            EffectModuleNode node = vm.Stack.OfType<EffectModuleNode>().First(n => n.Instance.Module == module);
            ListBox list = view.FindControl<ListBox>("StackList")!;
            // 行の高さはまちまち = 仮想化の見積もりがずれるので、実体化するまで繰り返す。
            for (int i = 0; i < 4 && list.ContainerFromItem(node) == null; i++)
            {
                list.ScrollIntoView(node);
                window.UpdateLayout();
            }
            list.ScrollIntoView(node);
            window.UpdateLayout();
            Assert.NotNull(list.ContainerFromItem(node));
        }

        private static EffectParamValue? CurrentValue(EffectEditorViewModel vm, string module, string param) =>
            vm.Document!.Asset.Parts.SelectMany(p => p.Behavior).First(m => m.Module == module).Params.FirstOrDefault(p => p.Name == param);

        [AvaloniaFact]
        public void Stack_ShowsLanesAndModulesPerPart()
        {
            (EffectEditorViewModel vm, EffectEditorView view, _) = Mount(EffectPresets.Debris());
            Assert.Equal("FX_Test", vm.TabTitle);
            Assert.IsType<EffectRootNode>(vm.Stack[0]);
            Assert.Equal(new[] { "Debris", "HitSparks" }, vm.Stack.OfType<EffectPartNode>().Select(p => p.Title));
            EffectPart debris = vm.Document!.Asset.Parts[0];
            IEnumerable<EffectLaneNode> lanes = vm.Stack.OfType<EffectLaneNode>().Where(l => l.Part == debris);
            Assert.Equal(new[] { EffectLane.Spawn, EffectLane.Init, EffectLane.Update, EffectLane.Evaluate, EffectLane.Look },
                lanes.Select(l => l.Lane));
            Assert.Equal(debris.Behavior.Count, vm.Stack.OfType<EffectModuleNode>().Count(m => m.Part == debris));
            Assert.Equal(vm.Stack.Count, view.FindControl<ListBox>("StackList")!.ItemCount);
            Assert.Equal("OK", vm.DiagnosticsSummary);
        }

        /// <summary>
        /// 1 列のインスペクター: モジュール行の中にパラメータが並び、値の欄は共通の詳細パネルの部品(数値 = NumericBox)。
        /// 編集は Document の Undo 1 件、ライブ編集(ドラッグ)は何回書いても 1 件。
        /// </summary>
        [AvaloniaFact]
        public void ModuleRow_ShowsParamsInline_SharedEditor_EditIsUndoable()
        {
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(EffectPresets.Sparks());
            EffectModuleNode drag = vm.Stack.OfType<EffectModuleNode>().First(m => m.Instance.Module == "Zen.Drag");
            Assert.True(drag.ShowsParams);
            EffectParamEditor param = Assert.Single(drag.Params);
            Reveal(vm, view, window, "Zen.Drag");
            Assert.IsType<NumericBox>(PresenterOf(view, param.ValueField).Content);

            double before = param.ValueField!.Handle.GetDouble();
            Assert.Equal(0.5, before, 5);
            int entries = vm.Undo.History.Count;
            param.ValueField.Handle.BeginLiveEdit();
            param.ValueField.Handle.SetDouble(0.7);
            param.ValueField.Handle.SetDouble(0.9);
            param.ValueField.Handle.SetDouble(1.5);
            param.ValueField.Handle.EndLiveEdit();
            Assert.True(vm.IsDirty);
            Assert.Equal(1.5f, CurrentValue(vm, "Zen.Drag", "drag")!.Value.X);
            Assert.Equal(entries + 1, vm.Undo.History.Count); // ドラッグ 1 回 = 1 件

            vm.UndoEditCommand.Execute(null);
            Assert.Equal(0.5f, CurrentValue(vm, "Zen.Drag", "drag")!.Value.X);
            Assert.Equal(0.5, ParamOf(vm, "Zen.Drag", "drag").ValueField!.Handle.GetDouble(), 5); // 行は作り直され、値を読み直す
            vm.RedoEditCommand.Execute(null);
            Assert.Equal(1.5f, CurrentValue(vm, "Zen.Drag", "drag")!.Value.X);

            // 右の詳細はモジュールの情報だけ(パラメータはスタックで編集する)。
            vm.SelectedNode = vm.Stack.OfType<EffectModuleNode>().First(m => m.Instance.Module == "Zen.Drag");
            Assert.Equal(1, Assert.IsType<EffectModuleDetails>(vm.Details).ParamCount);
        }

        [AvaloniaFact]
        public void AddAndRemoveModule_RebuildsStack_KeepsSelection()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Sparks());
            EffectLaneNode init = vm.Stack.OfType<EffectLaneNode>().First(l => l.Lane == EffectLane.Init);
            int before = vm.Stack.OfType<EffectModuleNode>().Count();
            vm.AddModule(init, "Zen.InitialRotation");
            Assert.Equal(before + 1, vm.Stack.OfType<EffectModuleNode>().Count());
            EffectModuleNode added = Assert.IsType<EffectModuleNode>(vm.SelectedNode);
            Assert.Equal("Zen.InitialRotation", added.Instance.Module);

            vm.RemoveSelectedCommand.Execute(null);
            Assert.Equal(before, vm.Stack.OfType<EffectModuleNode>().Count());
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(before + 1, vm.Stack.OfType<EffectModuleNode>().Count());
        }

        [AvaloniaFact]
        public void UnknownModule_IsMarkedWithError()
        {
            EffectAsset asset = EffectPresets.Sparks();
            asset.Parts[0].Behavior.Add(EffectPresets.Module("T.DoesNotExist"));
            (EffectEditorViewModel vm, _, _) = Mount(asset);
            EffectModuleNode unknown = vm.Stack.OfType<EffectModuleNode>().Single(m => m.Instance.Module == "T.DoesNotExist");
            Assert.True(unknown.HasError);
            Assert.Contains(vm.Stack, n => n is EffectLaneNode { Lane: EffectLane.Unknown });
            Assert.Contains(vm.Diagnostics, d => d.IsError);
        }

        [AvaloniaFact]
        public void PreviewStats_FillRowsAndFlagProblems()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Debris());
            vm.Preview = new EffectPreviewViewModel();
            Assert.Equal(new[] { "Debris", "HitSparks" }, vm.Preview.Parts.Select(p => p.Name));
            Assert.Single(vm.Preview.Channels);
            Assert.NotEmpty(vm.Preview.Parts[0].Memory);

            vm.Preview.Apply(1.5f, 2,
                new[]
                {
                    new EffectPartStatsSample(256, 256, 40, 0, 256, true, false),
                    new EffectPartStatsSample(512, 10, 80, 3, 30, true, true),
                },
                new[] { new EffectChannelStatsSample(300, 44, 0) });
            Assert.Equal("256 / 256", vm.Preview.Parts[0].Alive);
            Assert.Contains("hit max particles", vm.Preview.Parts[0].Problems);
            Assert.Contains("NaN", vm.Preview.Parts[1].Problems);
            Assert.Contains("outside bounds", vm.Preview.Parts[1].Problems);
            Assert.True(vm.Preview.Channels[0].HasProblems);
            Assert.Contains("restarted 2", vm.Preview.Time);
        }

        /// <summary>
        /// [LinearColor] のパラメータ: 共通の詳細パネルの色の部品(色見本 + 強さ。HDR は「0..1 の色 × 強さ」)。
        /// 色見本を変えると「色 × 今の強さ」が書かれ、Undo で戻る。
        /// </summary>
        [AvaloniaFact]
        public void LinearColorParam_UsesSharedColorEditor_WithIntensity()
        {
            EffectAsset sparks = EffectPresets.Sparks();
            EffectModuleInstance initial = sparks.Parts[0].Behavior.First(m => m.Module == "Zen.InitialColor");
            initial.Params.Clear();
            initial.Params.Add(EffectPresets.Const("color", new Vector4(4f, 2f, 1f, 1f)));
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(sparks);
            Reveal(vm, view, window, "Zen.InitialColor");
            EffectParamEditor color = ParamOf(vm, "Zen.InitialColor", "color");
            EffectPropertyPresenter presenter = PresenterOf(view, color.ValueField);
            ColorPickerButton button = presenter.GetVisualDescendants().OfType<ColorPickerButton>().Single();
            NumericBox intensity = presenter.GetVisualDescendants().OfType<NumericBox>().Single();
            Assert.Equal(4.0, intensity.Value, 5);
            Assert.Equal(0.5f, button.Color.G, 5);

            button.Color = new RgbaF(0.5f, 0.5f, 0.5f, 1f);
            Assert.Equal(new Vector4(2f, 2f, 2f, 1f), CurrentValue(vm, "Zen.InitialColor", "color")!.Value);
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(new Vector4(4f, 2f, 1f, 1f), CurrentValue(vm, "Zen.InitialColor", "color")!.Value);
        }

        /// <summary>ColorRamp: グラデーション編集子で見せ、ストップの編集は制御点へ戻る。ステップ補間は線形へ戻す(ランプは線形だけ)。</summary>
        [AvaloniaFact]
        public void ColorRamp_EditsThroughGradient_AndStaysLinear()
        {
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(EffectPresets.MovingSmoke());
            EffectParamEditor ramp = ParamOf(vm, "Zen.ColorOverLife", "color");
            Assert.False(ramp.IsRampOpen); // 行は要約だけ。押すと下に編集子が開く
            ramp.IsRampOpen = true;
            Reveal(vm, view, window, "Zen.ColorOverLife");
            ColorGradient gradient = ramp.Gradient!;
            Assert.Equal(3, gradient.AlphaStops.Count); // 煙のランプ = 3 点(不透明度 0 → 1 → 0)
            Assert.Contains(view.GetVisualDescendants().OfType<ColorGradientEditor>(),
                g => ReferenceEquals(g.DataContext, ramp) && g.IsEffectivelyVisible);

            // 真ん中の不透明度を 0.5 へ → 制御点の W が変わる。
            AlphaGradientStop middle = gradient.AlphaStops[1];
            gradient.SetAlpha(middle.Id, 0.5f);
            EffectParamValue value = CurrentValue(vm, "Zen.ColorOverLife", "color")!;
            Assert.Equal(0.5f, value.Stops.OrderBy(s => s.Time).ElementAt(1).Value.W, 5);

            gradient.Interpolation = GradientInterpolation.Constant;
            Assert.Equal(GradientInterpolation.Linear, gradient.Interpolation);

            vm.UndoEditCommand.Execute(null); // Undo は Part を作り直す = 資産から引き直す
            EffectParamValue undone = vm.Document!.Asset.Parts[0].Behavior.First(m => m.Module == "Zen.ColorOverLife").Params.Single(p => p.Name == "color");
            Assert.Equal(1f, undone.Stops.OrderBy(s => s.Time).ElementAt(1).Value.W, 5);
        }

        /// <summary>Effect の Input は Display を LinearColor にすると色の部品で見せる(float3 / float4 だけが選べる)。</summary>
        [AvaloniaFact]
        public void InputDisplay_LinearColor_UsesSharedColorEditor()
        {
            EffectAsset smoke = EffectPresets.MovingSmoke();
            smoke.Inputs.Add(new EffectInput { Name = "Tint", Type = EffectValueType.Float4, Default = new Vector4(1f, 0.5f, 0.25f, 1f) });
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(smoke);
            vm.SelectedNode = vm.Stack.OfType<EffectRootNode>().Single();
            EffectRootDetails root = Assert.IsType<EffectRootDetails>(vm.Details);
            Assert.False(root.Inputs.Single(i => i.Name == "Strength").CanBeColor);
            EffectInputItem tint = root.Inputs.Single(i => i.Name == "Tint");
            Assert.True(tint.CanBeColor);
            Assert.Equal(EffectValueDisplay.Value, tint.DefaultField!.Display);

            tint.Display = EffectValueDisplay.LinearColor;
            Assert.Equal(EffectValueDisplay.LinearColor, vm.Document!.Asset.Inputs.Single(i => i.Name == "Tint").Display);
            tint = ((EffectRootDetails)vm.Details!).Inputs.Single(i => i.Name == "Tint");
            Assert.Equal(EffectValueDisplay.LinearColor, tint.DefaultField!.Display);
            window.UpdateLayout();
            ColorPickerButton button = PresenterOf(view, tint.DefaultField).GetVisualDescendants().OfType<ColorPickerButton>().Single();
            button.Color = new RgbaF(0.2f, 0.4f, 0.6f, 1f);
            Assert.Equal(new Vector4(0.2f, 0.4f, 0.6f, 1f), vm.Document.Asset.Inputs.Single(i => i.Name == "Tint").Default);
        }

        /// <summary>
        /// 1 行のパラメータ: Input に結び付くと値の欄の代わりに札(「→ Strength (Current)」)。「⋯」の操作(Input への結び付け)は
        /// 出どころと Input 名を 1 回の編集で書き、Undo 1 件で戻る。乱数範囲は min と max が同じ行に並ぶ。
        /// </summary>
        [AvaloniaFact]
        public void CompactRow_InputChip_BindInput_RangeInOneRow()
        {
            (EffectEditorViewModel vm, EffectEditorView view, Window window) = Mount(EffectPresets.MovingSmoke());
            EffectParamEditor alpha = ParamOf(vm, "Zen.ScaleAlpha", "alpha");
            Assert.True(alpha.IsInput);
            Assert.False(alpha.ShowsValueOrRange);
            Assert.Equal("→ Strength (Current)", alpha.InputSummary);

            EffectParamEditor lifetime = ParamOf(vm, "Zen.Lifetime", "lifetime");
            Assert.True(lifetime.ShowsRange);
            Reveal(vm, view, window, "Zen.Lifetime");
            EffectPropertyPresenter min = PresenterOf(view, lifetime.ValueField);
            EffectPropertyPresenter max = PresenterOf(view, lifetime.MaxField);
            Assert.Same(min.GetVisualParent(), max.GetVisualParent()); // 同じ行(WrapPanel)に並ぶ

            int entries = vm.Undo.History.Count;
            lifetime.BindInput("Strength");
            EffectParamValue bound = CurrentValue(vm, "Zen.Lifetime", "lifetime")!;
            Assert.Equal(EffectParamSource.Input, bound.Source);
            Assert.Equal("Strength", bound.Input);
            Assert.Equal(entries + 1, vm.Undo.History.Count);
            vm.UndoEditCommand.Execute(null);
            Assert.Equal(EffectParamSource.RandomRange, CurrentValue(vm, "Zen.Lifetime", "lifetime")!.Source);
        }

        [AvaloniaFact]
        public void TextTab_ApplyReplacesContent()
        {
            (EffectEditorViewModel vm, _, _) = Mount(EffectPresets.Sparks());
            vm.Text = vm.Text.Replace("capacity = 512", "capacity = 32");
            vm.ApplyTextCommand.Execute(null);
            Assert.Equal(32, vm.Document!.Asset.Parts[0].Capacity);
            Assert.Equal("32 max", vm.Stack.OfType<EffectPartNode>().First().Summary);
            vm.UndoEditCommand.Execute(null);
            Assert.NotEqual(32, vm.Document.Asset.Parts[0].Capacity);
        }
    }
}
