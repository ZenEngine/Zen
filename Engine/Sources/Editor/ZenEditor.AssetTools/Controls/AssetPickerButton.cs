using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools.Controls
{
    /// <summary>
    /// 検索付きアセットピッカー(ドロップダウン → フライアウトに検索欄+候補リスト・サムネ付き)。
    /// エディタ全体で**唯一の**アセットピッカー: DetailPanel のアセット参照編集子(単一型制約)も、
    /// エディタ固有の customization(Material Instance の「MATL または MATI」+循環除外)も、
    /// これを <see cref="Filter"/>(<c>Func&lt;AssetRecord,bool&gt;</c>)で絞って使う。
    /// 値は <see cref="SelectedId"/>(双方向バインド可)で運ぶ。候補は開くたびに <see cref="Registry"/> から
    /// 取り直し(インポート等で増減するため)、ファイル名順に並べる。先頭は常に "(None)"(クリア)。
    /// </summary>
    public sealed class AssetPickerButton : Button
    {
        public static readonly DirectProperty<AssetPickerButton, AssetId> SelectedIdProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, AssetId>(
                nameof(SelectedId), o => o.SelectedId, (o, v) => o.SelectedId = v,
                defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        public static readonly DirectProperty<AssetPickerButton, Func<AssetRecord, bool>?> FilterProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, Func<AssetRecord, bool>?>(
                nameof(Filter), o => o.Filter, (o, v) => o.Filter = v);

        public static readonly DirectProperty<AssetPickerButton, IAssetRegistry?> RegistryProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, IAssetRegistry?>(
                nameof(Registry), o => o.Registry, (o, v) => o.Registry = v);

        public static readonly DirectProperty<AssetPickerButton, IAssetTypeRegistry?> TypesProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, IAssetTypeRegistry?>(
                nameof(Types), o => o.Types, (o, v) => o.Types = v);

        public static readonly DirectProperty<AssetPickerButton, IThumbnailService?> ThumbnailsProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, IThumbnailService?>(
                nameof(Thumbnails), o => o.Thumbnails, (o, v) => o.Thumbnails = v);

        public static readonly DirectProperty<AssetPickerButton, bool> ShowValueThumbnailProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, bool>(
                nameof(ShowValueThumbnail), o => o.ShowValueThumbnail, (o, v) => o.ShowValueThumbnail = v);

        // 候補の一覧 = コンテンツブラウザのリスト表示と同じ行(AssetRow: サムネ + 名前 + 型 · 場所)。
        private const double PopupWidth = 380;
        private const double ListMaxHeight = 380;

        // 派生型は既定でスタイルキーが自分自身になり Button テーマが当たらない(無地のボタンになる)。
        protected override Type StyleKeyOverride => typeof(Button);

        private AssetId _selectedId;
        private Func<AssetRecord, bool>? _filter;
        private IAssetRegistry? _registry;
        private IThumbnailService? _thumbnails;
        private IAssetTypeRegistry? _types;
        private bool _showValueThumbnail = true;

        private readonly TextBlock _label;
        private readonly AssetThumbnail _valueThumb; // 現在値の小サムネ(画像/グリフ + 型バー)
        private readonly TextBox _search;
        private readonly AssetListView _list; // 候補 = 共有アセット一覧(行表示)
        private readonly Flyout _flyout;
        private readonly List<AssetRecord> _items = new();
        private readonly TextBlock _count; // 候補数(検索の絞り込み結果)
        private bool _populating;          // 一覧の差し替え・今の値の表示中(選択の変化を確定にしない)
        private bool _keyboardNavigating;  // 矢印キーでの移動中(確定しない)

        public AssetPickerButton()
        {
            HorizontalAlignment = HorizontalAlignment.Stretch;
            HorizontalContentAlignment = HorizontalAlignment.Stretch;
            MinHeight = 22;
            Padding = new Thickness(6, 0);

            _label = new TextBlock
            {
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
            };
            _valueThumb = new AssetThumbnail
            {
                ImageSize = 18,
                TypeBarHeight = 2,
                Stretch = Stretch.UniformToFill,
                ShowDirtyBadge = false,
                Margin = new Thickness(0, 0, 6, 0),
                VerticalAlignment = VerticalAlignment.Center,
                IsVisible = false,
            };
            var value = new StackPanel { Orientation = Orientation.Horizontal };
            value.Children.Add(_valueThumb);
            value.Children.Add(_label);

            // ドロップダウン(値 + シェブロン)。クリックで検索付き候補フライアウトを開く。
            var chevron = new TextBlock
            {
                // Segoe Fluent: ChevronDown。私用領域文字はエディタ/ツールで不可視のため、
                // 生文字ではなくエスケープで書く(消失事故防止)。
                Text = "\uE70D", // Segoe Fluent: ChevronDown。私用領域文字は不可視で消失しやすいのでエスケープで書く
                FontFamily = new FontFamily("Segoe Fluent Icons,Segoe MDL2 Assets"),
                FontSize = 10,
                Margin = new Thickness(6, 0, 0, 0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            var content = new DockPanel();
            DockPanel.SetDock(chevron, Dock.Right);
            content.Children.Add(chevron);
            content.Children.Add(value); // 残り幅を占める
            Content = content;

            _search = new TextBox
            {
                Watermark = "検索…",
                Margin = new Thickness(0, 0, 0, 4),
            };
            ZenEditor.UI.SearchBox.SetIsClearable(_search, true);
            _list = new AssetListView
            {
                ViewMode = AssetListViewMode.Rows,
                RowImageSize = AssetRow.DefaultIconSize,
                ShowPathInRows = true,
                MaxHeight = ListMaxHeight,
            };
            _count = new TextBlock { FontSize = 11, Opacity = 0.6, Margin = new Thickness(2, 4, 0, 0) };
            var flyoutContent = new StackPanel { Margin = new Thickness(6), Width = PopupWidth };
            flyoutContent.Children.Add(_search);
            flyoutContent.Children.Add(_list);
            flyoutContent.Children.Add(_count);
            _flyout = new Flyout { Content = flyoutContent };
            Flyout = _flyout;

            _search.TextChanged += (_, _) => Populate(_search.Text ?? string.Empty);
            // 確定 = クリック(選択の変化)/ Enter / ダブルクリック。矢印キーでの移動と、開いたときに今の値を
            // 選んで見せる分は確定しない(候補を見て回れる)。
            _list.AddHandler(KeyDownEvent, (_, e) =>
            {
                _keyboardNavigating = e.Key is Avalonia.Input.Key.Up or Avalonia.Input.Key.Down
                    or Avalonia.Input.Key.PageUp or Avalonia.Input.Key.PageDown
                    or Avalonia.Input.Key.Home or Avalonia.Input.Key.End;
            }, Avalonia.Interactivity.RoutingStrategies.Tunnel);
            _list.SelectionChanged += (_, _) =>
            {
                bool navigating = _keyboardNavigating || _populating;
                _keyboardNavigating = false;
                if (!navigating && _list.SelectedItem is AssetListItem selected)
                {
                    Commit(selected);
                }
            };
            _list.ItemActivated += (_, e) => Commit(e.Item);
            // 検索欄: ↓ で一覧へ、Enter で選択中(無ければ最初の候補)を確定。
            _search.KeyDown += (_, e) =>
            {
                if (e.Key == Avalonia.Input.Key.Down)
                {
                    _list.Focus();
                    e.Handled = true;
                }
                else if (e.Key == Avalonia.Input.Key.Enter)
                {
                    AssetListItem? target = _list.SelectedItem as AssetListItem
                        ?? (_list.ItemsSource as IList<AssetListItem>)?.FirstOrDefault(i => !i.IsPlaceholder);
                    if (target != null)
                    {
                        Commit(target);
                    }
                    e.Handled = true;
                }
            };
            // 開くたびに候補を取り直す(インポート等で増減するため)。Registry 無し = 候補ゼロ。
            Click += (_, _) =>
            {
                _items.Clear();
                if (_registry != null)
                {
                    _items.AddRange(_registry.Enumerate().Where(r => _filter?.Invoke(r) ?? true)
                        .OrderBy(r => NameOf(r.Path), StringComparer.OrdinalIgnoreCase));
                }
                _search.Text = string.Empty;
                Populate(string.Empty);
            };
            RefreshLabel();
        }

        /// <summary>現在の参照(<see cref="AssetId.Empty"/> = None)。</summary>
        public AssetId SelectedId
        {
            get => _selectedId;
            set
            {
                if (SetAndRaise(SelectedIdProperty, ref _selectedId, value))
                {
                    RefreshLabel();
                }
            }
        }

        /// <summary>候補の絞り込み述語(null = 全アセット)。型 1 つに限らない任意条件を許す。</summary>
        public Func<AssetRecord, bool>? Filter
        {
            get => _filter;
            set => SetAndRaise(FilterProperty, ref _filter, value);
        }

        /// <summary>候補と表示名の索引(null = 候補ゼロ + Guid 表示)。</summary>
        public IAssetRegistry? Registry
        {
            get => _registry;
            set
            {
                if (SetAndRaise(RegistryProperty, ref _registry, value))
                {
                    _valueThumb.Registry = value;
                    _list.Registry = value;
                    RefreshLabel();
                }
            }
        }

        /// <summary>サムネイル(任意。無ければグリフ 📄)。</summary>
        public IThumbnailService? Thumbnails
        {
            get => _thumbnails;
            set
            {
                if (SetAndRaise(ThumbnailsProperty, ref _thumbnails, value))
                {
                    _valueThumb.Thumbnails = value;
                    _list.Thumbnails = value;
                    RefreshLabel();
                }
            }
        }

        /// <summary>型レジストリ(任意)。現在値/候補の型識別バーの色に使う。</summary>
        public IAssetTypeRegistry? Types
        {
            get => _types;
            set
            {
                if (SetAndRaise(TypesProperty, ref _types, value))
                {
                    _valueThumb.Types = value;
                    _list.Types = value;
                }
            }
        }

        /// <summary>
        /// ボタン面に現在値の小サムネ/グリフを出すか(既定 true)。行の外に大サムネを持つ
        /// ホスト(DetailPanel の参照ウィジェット)は false にして二重表示を避ける。
        /// </summary>
        public bool ShowValueThumbnail
        {
            get => _showValueThumbnail;
            set
            {
                if (SetAndRaise(ShowValueThumbnailProperty, ref _showValueThumbnail, value))
                {
                    RefreshLabel();
                }
            }
        }

        /// <summary>ボタン面の表示名(None / アセット名 / 未解決なら Guid)。テスト・診断用。</summary>
        public string DisplayText => _label.Text ?? string.Empty;

        private void Commit(AssetListItem item)
        {
            SelectedId = item.Id; // プレースホルダ "(None)" = Empty = クリア
            _flyout.Hide();
        }

        private void Populate(string filterText)
        {
            IEnumerable<AssetRecord> q = _items;
            if (!string.IsNullOrWhiteSpace(filterText))
            {
                q = q.Where(r => r.Path.Contains(filterText, StringComparison.OrdinalIgnoreCase));
            }
            var display = new List<AssetListItem> { AssetListItem.Placeholder("(None)") }; // 先頭はクリア。
            display.AddRange(q.Select(r => AssetListItem.FromRecord(r, _types)));
            _populating = true;
            try
            {
                _list.SelectedItem = null;
                _list.ItemsSource = display;
                // 今の値を選んで見せる(確定はしない)。一覧の中ほどでもスクロールして見える位置へ。
                AssetListItem? current = display.FirstOrDefault(i => i.Id == _selectedId);
                if (current != null)
                {
                    _list.SelectedItem = current;
                    _list.ScrollIntoView(current);
                }
            }
            finally
            {
                _populating = false;
            }
            int count = display.Count - 1;
            _count.Text = string.IsNullOrWhiteSpace(filterText) ? $"{count} 件" : $"{count} 件(絞り込み)";
        }

        private void RefreshLabel()
        {
            AssetId id = _selectedId;
            bool resolved = id.IsValid;
            AssetRecord? current = resolved && _registry != null && _registry.TryGetAsset(id, out AssetRecord record) ? record : null;
            _label.Text = !resolved ? "None" : current != null ? NameOf(current.Value.Path) : id.ToString();
            // 名前/サムネイルのホバーでアセットのパス(/Game/Hoge/Foo)を出す。
            ToolTip.SetTip(this, current != null ? DisplayPathOf(current.Value.Path) : null);

            // 画像/グリフ/型バーは AssetThumbnail に任せる(id を渡すだけ)。
            _valueThumb.AssetId = resolved ? id : AssetId.Empty;
            _valueThumb.IsVisible = resolved && _showValueThumbnail;
        }

        private static string NameOf(string virtualPath) => Path.GetFileNameWithoutExtension(virtualPath);

        /// <summary>ツールチップ用の表示パス(拡張子なし。区切りは '/')。例: /Game/Hoge/Foo</summary>
        public static string DisplayPathOf(string virtualPath)
        {
            string path = virtualPath.Replace('\\', '/');
            int dot = path.LastIndexOf('.');
            int slash = path.LastIndexOf('/');
            return dot > slash ? path.Substring(0, dot) : path;
        }
    }
}
