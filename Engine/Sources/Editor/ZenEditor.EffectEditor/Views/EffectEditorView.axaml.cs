using System;
using System.Collections.Generic;
using System.Linq;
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

        /// <summary>プレビューの埋め込み先(ランタイムのプレビューセッションの窓)。</summary>
        public ExternalHwndHost? ViewportHost => PreviewHost;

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
