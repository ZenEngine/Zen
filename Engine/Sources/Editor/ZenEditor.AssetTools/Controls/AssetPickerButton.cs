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

        private const double ListThumbSize = 24; // ピッカー候補のサムネ寸法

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
        private readonly ListBox _list;
        private readonly Flyout _flyout;
        private readonly List<AssetRecord> _items = new();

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
                MinWidth = 220,
                Margin = new Thickness(0, 0, 0, 4),
            };
            _list = new ListBox
            {
                MaxHeight = 260,
                MinWidth = 220,
                ItemTemplate = BuildCandidateTemplate(),
            };
            var flyoutContent = new StackPanel { Margin = new Thickness(6) };
            flyoutContent.Children.Add(_search);
            flyoutContent.Children.Add(_list);
            _flyout = new Flyout { Content = flyoutContent };
            Flyout = _flyout;

            _search.TextChanged += (_, _) => Populate(_search.Text ?? string.Empty);
            _list.SelectionChanged += (_, _) =>
            {
                if (_list.SelectedItem is not CandidateItem selected)
                {
                    return;
                }
                SelectedId = selected.Record?.AssetId ?? AssetId.Empty; // Record 無し = None = クリア
                _flyout.Hide();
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

        private void Populate(string filterText)
        {
            IEnumerable<AssetRecord> q = _items;
            if (!string.IsNullOrWhiteSpace(filterText))
            {
                q = q.Where(r => r.Path.Contains(filterText, StringComparison.OrdinalIgnoreCase));
            }
            var display = new List<CandidateItem> { new("(None)", null) }; // 先頭はクリア。
            display.AddRange(q.Select(r => new CandidateItem(NameOf(r.Path), r)));
            _list.ItemsSource = display;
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

        /// <summary>ピッカー候補 1 件(名前 + 参照先)。画像/型バーは行の AssetThumbnail が id から解く。</summary>
        private sealed class CandidateItem
        {
            public CandidateItem(string name, AssetRecord? record)
            {
                Name = name;
                Record = record;
                Path = record != null ? DisplayPathOf(record.Value.Path) : null;
            }

            public string Name { get; }

            /// <summary>参照先(null = "(None)" 行)。</summary>
            public AssetRecord? Record { get; }
            public string? Path { get; }

            public AssetId AssetId => Record?.AssetId ?? AssetId.Empty;

            /// <summary>"(None)" 行はアイコン無し。</summary>
            public bool HasIcon => Record != null;
        }

        /// <summary>
        /// 候補行 = AssetThumbnail(画像/グリフ + 型識別バー)+ 名前。コンテンツブラウザのタイルと同じウィジェット。
        /// </summary>
        private IDataTemplate BuildCandidateTemplate() =>
            new FuncDataTemplate<CandidateItem>((_, _) =>
            {
                var icon = new AssetThumbnail
                {
                    ImageSize = ListThumbSize,
                    TypeBarHeight = 2,
                    Stretch = Stretch.UniformToFill,
                    ShowDirtyBadge = false,
                    Margin = new Thickness(0, 0, 6, 0),
                    VerticalAlignment = VerticalAlignment.Center,
                };
                // サービス類はボタンの現在値を都度引く(バインド時点で設定済み。Populate は Click 後なので確定している)。
                icon.Bind(AssetThumbnail.AssetIdProperty, new Avalonia.Data.Binding(nameof(CandidateItem.AssetId)));
                icon.Bind(Visual.IsVisibleProperty, new Avalonia.Data.Binding(nameof(CandidateItem.HasIcon)));
                icon.Thumbnails = _thumbnails;
                icon.Registry = _registry;
                icon.Types = _types;

                var name = new TextBlock
                {
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                };
                name.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Name)));

                var row = new StackPanel { Orientation = Orientation.Horizontal };
                row.Children.Add(icon);
                row.Children.Add(name);
                row.Bind(ToolTip.TipProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Path)));
                return row;
            });
    }
}
