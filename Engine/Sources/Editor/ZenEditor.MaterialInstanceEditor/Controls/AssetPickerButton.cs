using System;
using System.Collections.Generic;
using System.ComponentModel;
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
using ZenEditor.UI.Services;

namespace ZenEditor.MaterialInstanceEditor.Controls
{
    /// <summary>
    /// 検索付きアセットピッカー(フライアウト・サムネ付き)の**独立コントロール**版。
    /// DetailPanel の AssetReferencePropertyEditor と同じ UI 流儀だが、あちらは PropertyHandle
    /// (文字列値+単一型制約)前提で「MATL または MATI」のような述語フィルタを表現できない。
    /// ここは <see cref="Filter"/>(<c>Func&lt;AssetRecord,bool&gt;</c>)で候補を絞り、
    /// 値は <see cref="SelectedId"/>(双方向バインド)で運ぶ。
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

        public static readonly DirectProperty<AssetPickerButton, IThumbnailService?> ThumbnailsProperty =
            AvaloniaProperty.RegisterDirect<AssetPickerButton, IThumbnailService?>(
                nameof(Thumbnails), o => o.Thumbnails, (o, v) => o.Thumbnails = v);

        // 派生型は既定でスタイルキーが自分自身になり Button テーマが当たらない(無地のボタンになる)。
        protected override Type StyleKeyOverride => typeof(Button);

        private AssetId _selectedId;
        private Func<AssetRecord, bool>? _filter;
        private IAssetRegistry? _registry;
        private IThumbnailService? _thumbnails;

        private readonly TextBlock _label;
        private readonly TextBlock _valueGlyph;
        private readonly Avalonia.Controls.Image _valueThumb; // 素の Image は ZenEditor.Image 名前空間と衝突する
        private readonly TextBox _search;
        private readonly ListBox _list;
        private readonly Flyout _flyout;
        private readonly List<AssetRecord> _items = new();

        public AssetPickerButton()
        {
            HorizontalAlignment = HorizontalAlignment.Stretch;
            HorizontalContentAlignment = HorizontalAlignment.Left;
            MinHeight = 22;
            Padding = new Thickness(6, 0);

            _label = new TextBlock
            {
                VerticalAlignment = VerticalAlignment.Center,
                TextTrimming = TextTrimming.CharacterEllipsis,
            };
            _valueThumb = new Avalonia.Controls.Image
            {
                Width = 18,
                Height = 18,
                Stretch = Stretch.UniformToFill,
                Margin = new Thickness(0, 0, 6, 0),
                VerticalAlignment = VerticalAlignment.Center,
                IsVisible = false,
            };
            _valueGlyph = new TextBlock
            {
                Text = "📄",
                FontSize = 14,
                Margin = new Thickness(0, 0, 6, 0),
                VerticalAlignment = VerticalAlignment.Center,
                IsVisible = false,
            };
            var value = new StackPanel { Orientation = Orientation.Horizontal };
            value.Children.Add(_valueThumb);
            value.Children.Add(_valueGlyph);
            value.Children.Add(_label);
            Content = value;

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
            var content = new StackPanel { Margin = new Thickness(6) };
            content.Children.Add(_search);
            content.Children.Add(_list);
            _flyout = new Flyout { Content = content };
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
            // 開くたびに候補を取り直す(インポート等で増減するため)。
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
                    RefreshLabel();
                }
            }
        }

        /// <summary>サムネイル(任意。無ければグリフ 📄)。</summary>
        public IThumbnailService? Thumbnails
        {
            get => _thumbnails;
            set => SetAndRaise(ThumbnailsProperty, ref _thumbnails, value);
        }

        private void Populate(string filterText)
        {
            IEnumerable<AssetRecord> q = _items;
            if (!string.IsNullOrWhiteSpace(filterText))
            {
                q = q.Where(r => r.Path.Contains(filterText, StringComparison.OrdinalIgnoreCase));
            }
            var display = new List<CandidateItem> { new("(None)", null, _thumbnails) }; // 先頭はクリア。
            display.AddRange(q.Select(r => new CandidateItem(NameOf(r.Path), r, _thumbnails)));
            _list.ItemsSource = display;
        }

        private void RefreshLabel()
        {
            AssetId id = _selectedId;
            bool resolved = id.IsValid;
            _label.Text = !resolved
                ? "None"
                : _registry != null && _registry.TryGetAsset(id, out AssetRecord record)
                    ? NameOf(record.Path)
                    : id.ToString();

            // まずグリフ。サムネは背景デコード → UI スレッドで差し替え(完了時に値が変わっていたら破棄)。
            _valueThumb.Source = null;
            _valueThumb.IsVisible = false;
            _valueGlyph.IsVisible = resolved;
            if (resolved && _thumbnails != null)
            {
                _ = _thumbnails.GetAsync(id).ContinueWith(task =>
                {
                    if (task.Status == TaskStatus.RanToCompletion && task.Result is { } bitmap)
                    {
                        Dispatcher.UIThread.Post(() =>
                        {
                            if (_selectedId == id)
                            {
                                _valueThumb.Source = bitmap;
                                _valueThumb.IsVisible = true;
                                _valueGlyph.IsVisible = false;
                            }
                        });
                    }
                });
            }
        }

        private static string NameOf(string virtualPath) => Path.GetFileNameWithoutExtension(virtualPath);

        /// <summary>ピッカー候補 1 件。サムネは初回バインド時に遅延ロード(可視分だけデコード)。</summary>
        private sealed class CandidateItem : INotifyPropertyChanged
        {
            private readonly IThumbnailService? _thumbnails;
            private Bitmap? _thumbnail;
            private bool _loading;

            public CandidateItem(string name, AssetRecord? record, IThumbnailService? thumbnails)
            {
                Name = name;
                Record = record;
                _thumbnails = thumbnails;
            }

            public string Name { get; }

            /// <summary>参照先(null = "(None)" 行)。</summary>
            public AssetRecord? Record { get; }

            /// <summary>getter がロードを起動(バインド評価=コンテナ実体化時なので可視分しか走らない)。</summary>
            public Bitmap? Thumbnail
            {
                get
                {
                    if (_thumbnail == null && !_loading && _thumbnails != null && Record is { } record)
                    {
                        _loading = true;
                        _ = _thumbnails.GetAsync(record.AssetId).ContinueWith(task =>
                        {
                            if (task.Status == TaskStatus.RanToCompletion && task.Result is { } bitmap)
                            {
                                Dispatcher.UIThread.Post(() =>
                                {
                                    _thumbnail = bitmap;
                                    PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Thumbnail)));
                                    PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(HasThumbnail)));
                                });
                            }
                        });
                    }
                    return _thumbnail;
                }
            }

            public bool HasThumbnail => _thumbnail != null;

            /// <summary>サムネが無いときのフォールバック("(None)" 行は空=アイコン無し)。</summary>
            public string Glyph => Record != null ? "📄" : string.Empty;

            public event PropertyChangedEventHandler? PropertyChanged;
        }

        private static IDataTemplate BuildCandidateTemplate() =>
            new FuncDataTemplate<CandidateItem>((_, _) =>
            {
                var icon = new Panel
                {
                    Width = 24,
                    Height = 24,
                    Margin = new Thickness(0, 0, 6, 0),
                    VerticalAlignment = VerticalAlignment.Center,
                };
                var glyph = new TextBlock
                {
                    FontSize = 18,
                    HorizontalAlignment = HorizontalAlignment.Center,
                    VerticalAlignment = VerticalAlignment.Center,
                };
                glyph.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Glyph)));
                glyph.Bind(Visual.IsVisibleProperty, new Avalonia.Data.Binding(nameof(CandidateItem.HasThumbnail))
                {
                    Converter = Avalonia.Data.Converters.BoolConverters.Not,
                });
                var thumb = new Avalonia.Controls.Image { Stretch = Stretch.UniformToFill };
                thumb.Bind(Avalonia.Controls.Image.SourceProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Thumbnail)));
                thumb.Bind(Visual.IsVisibleProperty, new Avalonia.Data.Binding(nameof(CandidateItem.HasThumbnail)));
                icon.Children.Add(glyph);
                icon.Children.Add(thumb);

                var name = new TextBlock
                {
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                };
                name.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(CandidateItem.Name)));

                var row = new StackPanel { Orientation = Orientation.Horizontal };
                row.Children.Add(icon);
                row.Children.Add(name);
                return row;
            });
    }
}
