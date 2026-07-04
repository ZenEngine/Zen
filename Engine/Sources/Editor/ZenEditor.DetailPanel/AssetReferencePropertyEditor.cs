using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// アセット参照プロパティ(値=参照先アセットの Guid 文字列)を編集するカスタム DetailPanel 編集子。
    /// 参照先の型制約は2 経路:
    ///   Type.ResourceTypeId … wire 型 ID(C++ reflection の <c>ResourceRef</c>=<c>TResourcePtr&lt;T&gt;</c> 経路。
    ///                          型自身が運ぶため**配列要素でもそのまま効く**。
    ///                          <see cref="IAssetTypeRegistry.TryGetTypeByWireId"/> で CLR 型へ解決)。
    ///   meta["AssetType"]   … CLR FullName(C# <c>[Config]</c> の <c>AssetId&lt;T&gt;</c> 経路)。
    /// <see cref="PropertyEditorRegistry.RegisterEditor"/> の拡張点から差す(基盤は AssetId を知らない)。候補は
    /// <see cref="IAssetRegistry"/> の索引から <see cref="AssetRecord"/> を直接引き、参照先型へ代入可能なものへ絞る。
    /// </summary>
    public sealed class AssetReferencePropertyEditor
    {
        private const double EditorHeight = 22;
        private readonly IAssetRegistry? _registry;
        private readonly IAssetTypeRegistry? _types;
        private readonly IContentBrowserNavigator? _navigator;

        public AssetReferencePropertyEditor(
            IAssetRegistry? registry, IAssetTypeRegistry? types, IContentBrowserNavigator? navigator = null)
        {
            _registry = registry;
            _types = types;
            _navigator = navigator;
        }

        /// <summary>アセット参照プロパティなら編集子を返す。それ以外は null(組み込みへ委ねる)。</summary>
        public Control? Create(PropertyHandle h)
        {
            // 型の ResourceTypeId(reflection 経路)か meta["AssetType"](C# Config 経路)があればアセット参照。
            string? fullName = h.Desc.GetMeta("AssetType");
            uint resourceTypeId = h.Desc.Type.ResourceTypeId;
            if (fullName == null && resourceTypeId == 0)
            {
                return null;
            }
            Type? target = ResolveTarget(fullName, resourceTypeId);

            var label = new TextBlock
            {
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
            };

            void RefreshLabel()
            {
                string current = h.GetString();
                label.Text = AssetId.TryParse(current, out AssetId id) && id.IsValid
                    ? (_registry != null && _registry.TryGetAsset(id, out AssetRecord rec) ? NameOf(rec.Path) : current)
                    : "None";
            }
            RefreshLabel();

            var search = new TextBox
            {
                Watermark = "検索…",
                MinWidth = 220,
                Margin = new Thickness(0, 0, 0, 4),
            };
            var list = new ListBox { MaxHeight = 260, MinWidth = 220 };
            var flyout = new Flyout();

            var items = new List<AssetRecord>();

            void Populate(string filter)
            {
                IEnumerable<AssetRecord> q = items;
                if (!string.IsNullOrWhiteSpace(filter))
                {
                    q = q.Where(r => r.Path.Contains(filter, StringComparison.OrdinalIgnoreCase));
                }
                var mapped = q.ToList();
                var display = new List<string> { "(None)" }; // 先頭はクリア。
                display.AddRange(mapped.Select(r => NameOf(r.Path)));
                list.ItemsSource = display;
                list.Tag = mapped; // 選択 index → record 解決(0 は None)
            }

            search.TextChanged += (_, _) => Populate(search.Text ?? string.Empty);

            list.SelectionChanged += (_, _) =>
            {
                int idx = list.SelectedIndex;
                if (idx < 0)
                {
                    return;
                }
                if (idx == 0)
                {
                    h.SetString(string.Empty); // None = クリア
                }
                else if (list.Tag is List<AssetRecord> mapped && idx - 1 < mapped.Count)
                {
                    h.SetString(mapped[idx - 1].AssetId.ToString());
                }
                RefreshLabel();
                flyout.Hide();
            };

            var content = new StackPanel { Margin = new Thickness(6) };
            content.Children.Add(search);
            content.Children.Add(list);
            flyout.Content = content;

            var button = new Button
            {
                Content = label,
                HorizontalAlignment = HorizontalAlignment.Stretch,
                HorizontalContentAlignment = HorizontalAlignment.Left,
                Height = EditorHeight,
                Padding = new Thickness(6, 0),
                Flyout = flyout,
            };
            // 開くたびに候補を取り直す(インポート等で増減するため)。
            button.Click += (_, _) =>
            {
                items.Clear();
                items.AddRange(ListCandidates(target));
                search.Text = string.Empty;
                Populate(string.Empty);
            };
            h.Changed += RefreshLabel; // 外部変更(Undo 等)に追従。

            // navigator があれば「コンテンツブラウザで表示(ScrollIntoView)」ボタンを右に足す。
            if (_navigator == null || _registry == null)
            {
                return button;
            }
            var locate = new Button
            {
                Content = new TextBlock
                {
                    Text = "", // Segoe Fluent: Search(コンテンツブラウザで探して表示)
                    FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets"),
                },
                Height = EditorHeight,
                Padding = new Thickness(6, 0),
                Margin = new Thickness(4, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            ToolTip.SetTip(locate, "コンテンツブラウザで表示");
            locate.Click += (_, _) =>
            {
                if (AssetId.TryParse(h.GetString(), out AssetId id) && id.IsValid
                    && _registry.TryGetAsset(id, out AssetRecord rec))
                {
                    _navigator.RevealAsset(rec.Path);
                }
            };

            var dock = new DockPanel();
            DockPanel.SetDock(locate, Dock.Right);
            dock.Children.Add(locate);
            dock.Children.Add(button); // 残り幅を占める
            return dock;
        }

        // 参照先型に代入可能なアセットを索引から列挙し、ファイル名順に並べる(target==null は任意型)。
        private IReadOnlyList<AssetRecord> ListCandidates(Type? target)
        {
            if (_registry == null)
            {
                return Array.Empty<AssetRecord>();
            }
            var result = new List<AssetRecord>();
            foreach (AssetRecord r in _registry.Enumerate())
            {
                if (target != null)
                {
                    // 型が解決でき、かつ target に代入可能でなければ除外(未登録型は保守的に除外)。
                    if (_types == null || !_types.TryGetTypeByWireId(r.TypeId, out Type? clr) || clr == null
                        || !target.IsAssignableFrom(clr))
                    {
                        continue;
                    }
                }
                result.Add(r);
            }
            result.Sort((a, b) => string.Compare(NameOf(a.Path), NameOf(b.Path), StringComparison.OrdinalIgnoreCase));
            return result;
        }

        private static string NameOf(string virtualPath) => Path.GetFileNameWithoutExtension(virtualPath);

        // 参照先型を CLR 型へ。FullName 優先、無ければ wire id を IAssetTypeRegistry で解決。両方無効なら任意型(null)。
        private Type? ResolveTarget(string? fullName, uint resourceTypeId)
        {
            if (!string.IsNullOrEmpty(fullName))
            {
                return typeof(Asset).Assembly.GetType(fullName);
            }
            if (resourceTypeId != 0
                && _types != null && _types.TryGetTypeByWireId(resourceTypeId, out Type? t))
            {
                return t;
            }
            return null;
        }
    }
}
