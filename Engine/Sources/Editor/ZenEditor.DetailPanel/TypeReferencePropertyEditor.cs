using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 型参照プロパティ(C# <c>SubclassOf&lt;T&gt;</c> / C++ <c>TSubclassOf&lt;T&gt;</c>)の編集子。値は型の正典名の文字列で、
    /// 候補は型制約(<see cref="ZnTypeRef.SubclassBaseName"/>)の派生で作れる型(<see cref="TypeReferences.Candidates"/>)。
    /// <c>Docs/Design/ScriptData.md</c> §2。
    ///
    /// <para>
    /// **値は消さない**: 見つからない・制約に合わない名前は警告色で表示するだけで書き換えない(型の改名途中や、
    /// ランタイムがまだ型を出していない間に値を失わないため)。
    /// </para>
    /// </summary>
    internal sealed class TypeReferencePropertyEditor
    {
        private const double EditorHeight = 22;
        private static readonly IBrush ProblemBrush = new SolidColorBrush(Color.Parse("#FFE0A040"));

        /// <summary>候補 1 行(表示 = 単純名 + 名前空間)。</summary>
        private sealed record Candidate(string TypeName, string Label)
        {
            public override string ToString() => Label;
        }

        /// <summary>型参照プロパティなら編集子を返す。それ以外は null(組み込みへ委ねる)。</summary>
        public Control? Create(PropertyHandle h)
        {
            ZnTypeRef type = h.Desc.Type;
            if (!type.IsTypeReference)
            {
                return null;
            }
            string baseName = type.SubclassBaseName!;

            var label = new TextBlock { VerticalAlignment = VerticalAlignment.Center, TextTrimming = TextTrimming.CharacterEllipsis };
            var button = new Button
            {
                Content = label,
                MinHeight = EditorHeight,
                MinWidth = 180,
                MaxWidth = 320,
                HorizontalAlignment = HorizontalAlignment.Left,
                HorizontalContentAlignment = HorizontalAlignment.Left,
                Padding = new Thickness(6, 0),
            };
            var search = new TextBox { Watermark = "検索", MinWidth = 260 };
            ZenEditor.UI.SearchBox.SetIsClearable(search, true);
            var list = new ListBox { MaxHeight = 320, MinWidth = 260 };
            var clear = new Button { Content = "None(指定しない)", HorizontalAlignment = HorizontalAlignment.Stretch };
            var panel = new StackPanel { Spacing = 4, Margin = new Thickness(4) };
            panel.Children.Add(search);
            panel.Children.Add(list);
            panel.Children.Add(clear);
            var flyout = new Flyout { Content = panel, Placement = PlacementMode.BottomEdgeAlignedLeft };
            button.Flyout = flyout;

            void Sync()
            {
                if (h.HasMultipleValues())
                {
                    label.Text = "(複数の値)";
                    label.Foreground = null;
                    ToolTip.SetTip(button, null);
                    return;
                }
                string value = h.GetString();
                TypeReferenceStatus status = TypeReferences.Check(h.Registry, baseName, value);
                if (status == TypeReferenceStatus.None)
                {
                    label.Text = "None";
                    label.Foreground = null;
                    ToolTip.SetTip(button, $"{baseName} の派生を選ぶ");
                    return;
                }
                bool renamed = h.Registry.TryGetRenamed(value, out string canonical);
                label.Text = renamed ? $"{ShortName(canonical)} (旧名)" : ShortName(value);
                bool ok = status == TypeReferenceStatus.Valid;
                label.Foreground = ok ? null : ProblemBrush;
                ToolTip.SetTip(button, ok ? value : $"{value}: {TypeReferences.Describe(status, baseName)}。値は保持されます。");
            }

            List<Candidate> all = new();

            void Filter()
            {
                string needle = search.Text?.Trim() ?? string.Empty;
                list.ItemsSource = (needle.Length == 0
                    ? all
                    : all.Where(c => c.TypeName.Contains(needle, StringComparison.OrdinalIgnoreCase))).ToList();
            }

            flyout.Opened += (_, _) =>
            {
                search.Text = string.Empty;
                // 開くたびに作り直す(C# のホットリロードで型が増減する)。
                all = TypeReferences.Candidates(h.Registry, baseName)
                    .Select(static c => new Candidate(c.Name, LabelOf(c.Name)))
                    .ToList();
                Filter();
                search.Focus();
            };
            search.TextChanged += (_, _) => Filter();
            list.SelectionChanged += (_, _) =>
            {
                if (list.SelectedItem is Candidate picked)
                {
                    h.SetString(picked.TypeName);
                    flyout.Hide();
                    Sync();
                }
            };
            clear.Click += (_, _) =>
            {
                h.SetString(string.Empty);
                flyout.Hide();
                Sync();
            };

            h.Changed += Sync;
            h.ExternalChanged += Sync;
            Sync();
            return button;
        }

        private static string ShortName(string typeName)
        {
            int dot = typeName.LastIndexOf('.');
            return dot >= 0 ? typeName[(dot + 1)..] : typeName;
        }

        private static string LabelOf(string typeName)
        {
            int dot = typeName.LastIndexOf('.');
            return dot >= 0 ? $"{typeName[(dot + 1)..]}  ({typeName[..dot]})" : typeName;
        }
    }
}
