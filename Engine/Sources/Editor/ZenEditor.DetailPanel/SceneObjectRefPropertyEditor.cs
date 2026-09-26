using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// オブジェクト参照プロパティ(C++ の <c>EntityHandle</c> / <c>ComponentHandle</c> / <c>TComponentHandle&lt;T&gt;</c>)の
    /// 編集子。値は identity の文字列(<see cref="SceneObjectRef"/>)で、ここは「ドキュメントの中から相手を選ぶ」
    /// ピッカーと、解決結果の表示(相手の名前 / None / Missing)を担う。
    ///
    /// <para>
    /// どのドキュメントのプロパティかは <see cref="PropertyHandle.Undo"/> から引く(レベル = アプリ共有の履歴 /
    /// Prefab エディタ = 窓ごとの履歴。<see cref="EntityDocument.FindForUndo"/>)。引けなければ開いているレベル。
    /// </para>
    ///
    /// <para>
    /// **値は消さない**: 相手が見つからない値は Missing と表示するだけで、書き換えない(削除の Undo や、テンプレートで
    /// 要素が戻ったときに復活させるため。<c>Docs/Design/EntityReference.md</c> §3 方針 4)。
    /// </para>
    /// </summary>
    internal sealed class SceneObjectRefPropertyEditor
    {
        private const double EditorHeight = 22;
        private const int MaxVisibleCandidates = 200; // フライアウトに並べる上限(検索で絞る前提)
        private static readonly IBrush MissingBrush = new SolidColorBrush(Color.Parse("#FFE0A040"));

        private readonly ISceneService? _scenes;

        public SceneObjectRefPropertyEditor(ISceneService? scenes)
        {
            _scenes = scenes;
        }

        /// <summary>候補 1 行。</summary>
        private sealed record Candidate(SceneObjectRef Value, string Label)
        {
            public override string ToString() => Label;
        }

        /// <summary>オブジェクト参照プロパティなら編集子を返す。それ以外は null(組み込みへ委ねる)。</summary>
        public Control? Create(PropertyHandle h)
        {
            ZnTypeRef type = h.Desc.Type;
            if (!type.IsObjectRef)
            {
                return null;
            }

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
            var clear = new Button { Content = "None(参照を外す)", HorizontalAlignment = HorizontalAlignment.Stretch };
            var panel = new StackPanel { Spacing = 4, Margin = new Thickness(4) };
            panel.Children.Add(search);
            panel.Children.Add(list);
            panel.Children.Add(clear);
            var flyout = new Flyout { Content = panel, Placement = PlacementMode.BottomEdgeAlignedLeft };
            button.Flyout = flyout;

            EntityDocument? Document() => EntityDocument.FindForUndo(h.Undo) ?? _scenes?.ActiveDocument;

            // 値 → 表示。自編集 / Undo / 外部変更のすべてがここを通る。
            void Sync()
            {
                string text = h.GetString();
                if (h.HasMultipleValues())
                {
                    label.Text = "(複数の値)";
                    label.Foreground = null;
                    ToolTip.SetTip(button, null);
                    return;
                }
                if (!SceneObjectRef.TryParse(text, out SceneObjectRef reference))
                {
                    label.Text = $"不正な値: {text}";
                    label.Foreground = MissingBrush;
                    // 旧形式(Entity のパス + '#' + コンポーネント id)もここへ来る: 定義元を値から証明できないので読み替えない。
                    ToolTip.SetTip(button, text.Contains('#')
                        ? "旧形式のコンポーネント参照です(所有 Entity のパスで指していた頃の値)。選び直してください。値は保持されます。"
                        : "参照値の形式が壊れています。選び直してください。");
                    return;
                }
                if (!reference.IsValid)
                {
                    label.Text = "None";
                    label.Foreground = null;
                    ToolTip.SetTip(button, null);
                    return;
                }

                EntityDocument? document = Document();
                (Entity? entity, ComponentInstance? component) = document != null
                    ? new SceneObjectIndex(document).Resolve(reference)
                    : (null, null);
                string? problem =
                    entity == null ? "参照先が見つかりません"
                    : type.ObjectRef == ObjectRefKind.Component && component == null ? "参照先のコンポーネントがありません"
                    : component != null && !SceneObjectIndex.IsA(component.Type, type.ComponentTypeName, h.Registry)
                        ? $"型が合いません({component.Type.Name}。要求 = {type.ComponentTypeName})"
                    : null;
                if (problem != null)
                {
                    label.Text = $"Missing ({reference})";
                    label.Foreground = MissingBrush;
                    ToolTip.SetTip(button, problem + "。値は保持されます(相手が戻れば復活します)。");
                    return;
                }
                label.Text = component != null ? $"{entity!.Name} ({component.Type.Name})" : entity!.Name;
                label.Foreground = null;
                ToolTip.SetTip(button, reference.ToString());
            }

            List<Candidate> all = new();

            void Rebuild()
            {
                all = BuildCandidates(Document(), type, h.Registry);
                Filter();
            }

            void Filter()
            {
                string needle = search.Text?.Trim() ?? string.Empty;
                IEnumerable<Candidate> shown = needle.Length == 0
                    ? all
                    : all.Where(c => c.Label.Contains(needle, StringComparison.OrdinalIgnoreCase));
                list.ItemsSource = shown.Take(MaxVisibleCandidates).ToList();
            }

            flyout.Opened += (_, _) =>
            {
                search.Text = string.Empty;
                Rebuild(); // 開くたびに作り直す(ドキュメントの変更を追跡しない)
                search.Focus();
            };
            search.TextChanged += (_, _) => Filter();
            list.SelectionChanged += (_, _) =>
            {
                if (list.SelectedItem is Candidate picked)
                {
                    h.SetString(picked.Value.ToString());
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

        private static List<Candidate> BuildCandidates(EntityDocument? document, ZnTypeRef type, TypeRegistry registry)
        {
            var candidates = new List<Candidate>();
            if (document == null)
            {
                return candidates;
            }
            var index = new SceneObjectIndex(document);
            if (type.ObjectRef == ObjectRefKind.Entity)
            {
                foreach (SceneObjectIndex.Item item in index.Items)
                {
                    candidates.Add(new Candidate(SceneObjectIdentity.Of(item.Entity), item.DisplayPath));
                }
                return candidates;
            }
            foreach ((SceneObjectIndex.Item item, ComponentInstance component) in index.Components(type.ComponentTypeName, registry))
            {
                candidates.Add(new Candidate(
                    SceneObjectIdentity.Of(component), $"{item.DisplayPath}  ({component.Type.Name})"));
            }
            return candidates;
        }
    }
}
