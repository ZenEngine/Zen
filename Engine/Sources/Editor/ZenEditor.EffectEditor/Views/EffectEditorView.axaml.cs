using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;
using ZenEditor.Controls;
using ZenEditor.Effect;
using ZenEditor.Effect.Modules;
using ZenEditor.EffectEditor.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.EffectEditor.Views
{
    /// <summary>
    /// Effect エディタのビュー。ロジックは <see cref="EffectEditorViewModel"/>。ここは XAML バインドで済まない結線だけ:
    /// 数値欄のジェスチャ(ドラッグ / 入力 = Undo 1 件)を VM へ、欄の「+」のメニュー組み立て、Part の開閉、診断のダブルクリック。
    /// </summary>
    public partial class EffectEditorView : UserControl
    {
        public EffectEditorView()
        {
            InitializeComponent();
            // 数値欄の編集ジェスチャ(NumericBox / VectorBox はどちらもバブルで上げる。VectorBox の中の NumericBox も上がるので
            // 開始は重複し得るが、Document 側で 1 つにまとまる)。
            AddHandler(NumericBox.EditStartedEvent, (_, _) => ViewModel?.BeginGesture(), RoutingStrategies.Bubble);
            AddHandler(NumericBox.EditEndedEvent, (_, _) => ViewModel?.EndGesture(), RoutingStrategies.Bubble);
            AddHandler(VectorBox.EditStartedEvent, (_, _) => ViewModel?.BeginGesture(), RoutingStrategies.Bubble);
            AddHandler(VectorBox.EditEndedEvent, (_, _) => ViewModel?.EndGesture(), RoutingStrategies.Bubble);
        }

        private EffectEditorViewModel? ViewModel => DataContext as EffectEditorViewModel;

        // 色見本(ピッカー窓を開いてから閉じるまで)とグラデーション(つまみのドラッグ・追加・削除)を 1 ジェスチャ = Undo 1 件に。
        // どちらも通常の C# イベントなので、コントロールが木に載ったときに結ぶ(テンプレートの中でも 1 回ずつ)。
        private void OnColorEditorAttached(object? sender, VisualTreeAttachmentEventArgs e)
        {
            switch (sender)
            {
                case ColorPickerButton button:
                    button.EditStarted += OnColorEditStarted;
                    button.EditEnded += OnColorPickerEditEnded;
                    break;
                case ColorGradientEditor gradient:
                    gradient.EditStarted += OnColorEditStarted;
                    gradient.EditEnded += OnColorEditEnded;
                    break;
            }
        }

        private void OnColorEditorDetached(object? sender, VisualTreeAttachmentEventArgs e)
        {
            switch (sender)
            {
                case ColorPickerButton button:
                    button.EditStarted -= OnColorEditStarted;
                    button.EditEnded -= OnColorPickerEditEnded;
                    break;
                case ColorGradientEditor gradient:
                    gradient.EditStarted -= OnColorEditStarted;
                    gradient.EditEnded -= OnColorEditEnded;
                    break;
            }
        }

        /// <summary>
        /// パラメータの行の「⋯」: 値の出どころ(定数 / 乱数範囲 / Input の選択)・Input の取り込み方・リセット。
        /// 行を 1 行に保つため、普段は出さない操作をここにしまう。
        /// </summary>
        private void OnParamMenu(object? sender, RoutedEventArgs e)
        {
            if (sender is not Control { Tag: EffectParamEditor param } button)
            {
                return;
            }
            static MenuItem Choice(string header, bool selected, Action action)
            {
                var item = new MenuItem { Header = header, ToggleType = MenuItemToggleType.Radio, IsChecked = selected };
                item.Click += (_, _) => action();
                return item;
            }
            var flyout = new MenuFlyout();
            if (param.CanChooseSource)
            {
                flyout.Items.Add(Choice("Constant", param.Source == EffectParamSource.Constant,
                    () => param.ChooseSource(EffectParamSource.Constant)));
                if (param.CanUseRange)
                {
                    flyout.Items.Add(Choice("Random range", param.Source == EffectParamSource.RandomRange,
                        () => param.ChooseSource(EffectParamSource.RandomRange)));
                }
                var inputs = new MenuItem { Header = "Input" };
                if (param.InputChoices.Count == 0)
                {
                    inputs.Items.Add(new MenuItem { Header = "(no inputs — add one on the Effect row)", IsEnabled = false });
                }
                foreach (string name in param.InputChoices)
                {
                    string captured = name;
                    inputs.Items.Add(Choice(name, param.IsInput && param.InputName == name, () => param.BindInput(captured)));
                }
                flyout.Items.Add(inputs);
                if (param.IsInput)
                {
                    var capture = new MenuItem { Header = "Read the input" };
                    capture.Items.Add(Choice("By stage (default)", param.Capture == EffectInputCapture.Default,
                        () => param.Capture = EffectInputCapture.Default));
                    capture.Items.Add(Choice("Once at birth", param.Capture == EffectInputCapture.Birth,
                        () => param.Capture = EffectInputCapture.Birth));
                    capture.Items.Add(Choice("Every frame", param.Capture == EffectInputCapture.Current,
                        () => param.Capture = EffectInputCapture.Current));
                    flyout.Items.Add(capture);
                }
                flyout.Items.Add(new Separator());
            }
            var reset = new MenuItem { Header = "Reset to the module default", IsEnabled = param.IsOverridden };
            reset.Click += (_, _) => param.ResetCommand.Execute(null);
            flyout.Items.Add(reset);
            flyout.ShowAt(button);
        }

        private void OnColorEditStarted() => ViewModel?.BeginGesture();

        private void OnColorEditEnded() => ViewModel?.EndGesture();

        // キャンセルでもボタンが開始前の色へ戻してから閉じる = 差分なしで Undo に積まれない。
        private void OnColorPickerEditEnded(bool cancelled) => ViewModel?.EndGesture();

        /// <summary>プレビューの埋め込み先(ランタイムのプレビューセッションの窓)。</summary>
        public ExternalHwndHost? ViewportHost => PreviewHost;

        /// <summary>属性スプレッドシートの高さ(上端のつまみ。見た目だけの状態なので VM には持たない)。</summary>
        private void OnParticleSheetResize(object? sender, Avalonia.Input.VectorEventArgs e)
        {
            double max = Math.Max(120.0, (ParticleSheet.Parent as Control)?.Bounds.Height * 0.8 ?? 600.0);
            ParticleSheet.Height = Math.Clamp(ParticleSheet.Height - e.Vector.Y, 100.0, max);
        }

        /// <summary>プレビュー領域の文字(null = 消す。ランタイムが映っている間は消す)。</summary>
        public void SetPreviewPlaceholder(string? text)
        {
            PreviewPlaceholder.IsVisible = text != null;
            PreviewPlaceholder.Text = text ?? string.Empty;
        }

        private void OnToggleExpanded(object? sender, RoutedEventArgs e)
        {
            if (sender is Control { Tag: EffectPartNode node })
            {
                ViewModel?.ToggleExpanded(node);
            }
        }

        private void OnDiagnosticDoubleTapped(object? sender, TappedEventArgs e)
        {
            if (sender is ListBox { SelectedItem: EffectDiagnosticItem item })
            {
                ViewModel?.Reveal(item);
            }
        }

        /// <summary>欄の「+」: Spawn なら spawner の種類、モジュールの欄ならその段階のモジュール(Menu のパスで入れ子)。</summary>
        private void OnAddToLane(object? sender, RoutedEventArgs e)
        {
            if (sender is not Control { Tag: EffectLaneNode lane } button || ViewModel is not { Document: { } doc } vm)
            {
                return;
            }
            var flyout = new MenuFlyout();
            if (lane.Lane == EffectLane.Spawn)
            {
                foreach (EffectSpawnerKind kind in Enum.GetValues<EffectSpawnerKind>())
                {
                    EffectSpawnerKind captured = kind;
                    var item = new MenuItem { Header = SpawnerLabel(kind) };
                    item.Click += (_, _) => vm.AddSpawner(lane, captured);
                    flyout.Items.Add(item);
                }
            }
            else if (lane.Lane == EffectLane.Look)
            {
                foreach (EffectRendererKind kind in Enum.GetValues<EffectRendererKind>())
                {
                    EffectRendererKind captured = kind;
                    var item = new MenuItem
                    {
                        Header = kind switch
                        {
                            EffectRendererKind.Mesh => "Mesh (a mesh at every particle)",
                            EffectRendererKind.Ribbon => "Ribbon (particles joined into a trail)",
                            EffectRendererKind.WaterDisplacement => "Water displacement (ripples / wakes on water)",
                            _ => "Sprite",
                        },
                    };
                    item.Click += (_, _) => vm.AddRenderer(lane, captured);
                    flyout.Items.Add(item);
                }
            }
            else if (lane.Stage is { } stage)
            {
                IReadOnlyList<EffectModuleSource> modules = doc.AvailableModules(stage);
                var folders = new Dictionary<string, MenuItem>(StringComparer.Ordinal);
                foreach (EffectModuleSource module in modules)
                {
                    string[] path = module.Menu.Split('/', StringSplitOptions.RemoveEmptyEntries);
                    MenuItem? folder = null;
                    for (int i = 0; i < path.Length - 1; i++)
                    {
                        string key = string.Join('/', path.Take(i + 1));
                        if (!folders.TryGetValue(key, out MenuItem? next))
                        {
                            next = new MenuItem { Header = path[i] };
                            folders[key] = next;
                            if (folder == null)
                            {
                                flyout.Items.Add(next);
                            }
                            else
                            {
                                folder.Items.Add(next);
                            }
                        }
                        folder = next;
                    }
                    string id = module.Id;
                    var leaf = new MenuItem { Header = path.Length > 0 ? path[^1] : module.Id };
                    ToolTip.SetTip(leaf, module.Id);
                    leaf.Click += (_, _) => vm.AddModule(lane, id);
                    if (folder == null)
                    {
                        flyout.Items.Add(leaf);
                    }
                    else
                    {
                        folder.Items.Add(leaf);
                    }
                }
                if (modules.Count == 0)
                {
                    flyout.Items.Add(new MenuItem { Header = "(no modules)", IsEnabled = false });
                }
            }
            flyout.ShowAt(button);
        }

        private static string SpawnerLabel(EffectSpawnerKind kind) => kind switch
        {
            EffectSpawnerKind.Rate => "Rate (per second)",
            EffectSpawnerKind.Burst => "Burst",
            EffectSpawnerKind.PerDistance => "Per distance moved",
            _ => "From channel (events)",
        };
    }
}
