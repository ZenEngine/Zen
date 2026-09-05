using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Styling;
using ZenEditor.Core.Assets;

namespace ZenEditor.AssetTools.Controls
{
    /// <summary><see cref="AssetListView"/> の表示形式。</summary>
    public enum AssetListViewMode
    {
        /// <summary>タイル(大サムネ + 名前。コンテンツブラウザと同じ見た目)。</summary>
        Tiles,

        /// <summary>行(小サムネ + 名前 + パス/型)。</summary>
        Rows,
    }

    /// <summary>
    /// アセット一覧の<b>共有ウィジェット</b>(タイル/行の 2 表示・仮想化・複数選択)。
    /// 項目は <see cref="AssetListItem"/>(id/名前/パス/型だけの DTO)。画像・型色は各行の
    /// <see cref="AssetThumbnail"/> が id から <see cref="Thumbnails"/>/<see cref="Registry"/>/<see cref="Types"/>
    /// 経由で解くので、ホストはサービスをこの 3 プロパティに渡すだけでよい。
    /// 用途: 削除ダイアログの参照元一覧・アセットピッカーの候補・(将来)コンテンツブラウザのアセットビュー。
    /// <see cref="ListBox"/> 派生なので選択(<see cref="ListBox.SelectedItem"/>/<see cref="ListBox.SelectedItems"/>)・
    /// キーボード・コンテキストメニューはそのまま使える。ダブルクリック/Enter は <see cref="ItemActivated"/>。
    /// </summary>
    public sealed class AssetListView : ListBox
    {
        public static readonly StyledProperty<AssetListViewMode> ViewModeProperty =
            AvaloniaProperty.Register<AssetListView, AssetListViewMode>(nameof(ViewMode), AssetListViewMode.Tiles);

        /// <summary>タイル表示の画像サイズ(px)。タイル寸法はこれから導出する。</summary>
        public static readonly StyledProperty<double> TileImageSizeProperty =
            AvaloniaProperty.Register<AssetListView, double>(nameof(TileImageSize), 80);

        /// <summary>行表示の画像サイズ(px)。</summary>
        public static readonly StyledProperty<double> RowImageSizeProperty =
            AvaloniaProperty.Register<AssetListView, double>(nameof(RowImageSize), 24);

        public static readonly StyledProperty<IThumbnailService?> ThumbnailsProperty =
            AvaloniaProperty.Register<AssetListView, IThumbnailService?>(nameof(Thumbnails));

        public static readonly StyledProperty<IAssetRegistry?> RegistryProperty =
            AvaloniaProperty.Register<AssetListView, IAssetRegistry?>(nameof(Registry));

        public static readonly StyledProperty<IAssetTypeRegistry?> TypesProperty =
            AvaloniaProperty.Register<AssetListView, IAssetTypeRegistry?>(nameof(Types));

        /// <summary>行表示でパス列を出すか(既定 true。ピッカーのような狭い場所は false)。</summary>
        public static readonly StyledProperty<bool> ShowPathInRowsProperty =
            AvaloniaProperty.Register<AssetListView, bool>(nameof(ShowPathInRows), true);

        public static readonly RoutedEvent<AssetItemActivatedEventArgs> ItemActivatedEvent =
            RoutedEvent.Register<AssetListView, AssetItemActivatedEventArgs>(nameof(ItemActivated), RoutingStrategies.Bubble);

        private const double TilePadding = 4;   // カード内余白
        private const double TileMargin = 3;    // カード外余白(隣接タイル間 6px)
        private const double TileLabelHeight = 36; // 2 行ぶんの名前

        // ListBox のコントロールテーマ(ScrollViewer 込み)を流用する。
        protected override Type StyleKeyOverride => typeof(ListBox);

        public AssetListView()
        {
            // タイル時は ListBoxItem の既定パディングを消してカードを枠いっぱいに敷く(選択ハイライトが透ける)。
            Styles.Add(new Style(x => x.OfType<AssetListView>().Class("tiles").Descendant().OfType<ListBoxItem>())
            {
                Setters =
                {
                    new Setter(PaddingProperty, new Thickness(0)),
                    new Setter(ListBoxItem.HorizontalContentAlignmentProperty, HorizontalAlignment.Stretch),
                    new Setter(ListBoxItem.VerticalContentAlignmentProperty, VerticalAlignment.Stretch),
                },
            });
            Styles.Add(new Style(x => x.OfType<AssetListView>().Class("rows").Descendant().OfType<ListBoxItem>())
            {
                Setters =
                {
                    new Setter(PaddingProperty, new Thickness(6, 2)),
                    new Setter(MinHeightProperty, 0.0),
                },
            });
            ApplyMode();
            DoubleTapped += OnDoubleTapped;
        }

        public AssetListViewMode ViewMode { get => GetValue(ViewModeProperty); set => SetValue(ViewModeProperty, value); }
        public double TileImageSize { get => GetValue(TileImageSizeProperty); set => SetValue(TileImageSizeProperty, value); }
        public double RowImageSize { get => GetValue(RowImageSizeProperty); set => SetValue(RowImageSizeProperty, value); }
        public IThumbnailService? Thumbnails { get => GetValue(ThumbnailsProperty); set => SetValue(ThumbnailsProperty, value); }
        public IAssetRegistry? Registry { get => GetValue(RegistryProperty); set => SetValue(RegistryProperty, value); }
        public IAssetTypeRegistry? Types { get => GetValue(TypesProperty); set => SetValue(TypesProperty, value); }
        public bool ShowPathInRows { get => GetValue(ShowPathInRowsProperty); set => SetValue(ShowPathInRowsProperty, value); }

        /// <summary>ダブルクリック / Enter で項目を「開く」意思表示。</summary>
        public event EventHandler<AssetItemActivatedEventArgs> ItemActivated
        {
            add => AddHandler(ItemActivatedEvent, value);
            remove => RemoveHandler(ItemActivatedEvent, value);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == ViewModeProperty || change.Property == TileImageSizeProperty
                || change.Property == RowImageSizeProperty || change.Property == ShowPathInRowsProperty)
            {
                ApplyMode();
            }
            else if (change.Property == ThumbnailsProperty || change.Property == RegistryProperty
                || change.Property == TypesProperty)
            {
                // サービスはテンプレート生成時に読むので、実体化済みの行を作り直す。
                ApplyMode();
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (e.Key == Key.Enter && SelectedItem is AssetListItem item)
            {
                RaiseActivated(item);
                e.Handled = true;
                return;
            }
            base.OnKeyDown(e);
        }

        private void OnDoubleTapped(object? sender, TappedEventArgs e)
        {
            // ヒットした行の DataContext(空白部分のダブルクリックは無視)。
            if (e.Source is StyledElement { DataContext: AssetListItem item })
            {
                RaiseActivated(item);
                e.Handled = true;
            }
        }

        private void RaiseActivated(AssetListItem item) =>
            RaiseEvent(new AssetItemActivatedEventArgs(ItemActivatedEvent, item));

        // ===== 表示形式の切り替え(パネル + テンプレート) =====

        private void ApplyMode()
        {
            bool tiles = ViewMode == AssetListViewMode.Tiles;
            Classes.Set("tiles", tiles);
            Classes.Set("rows", !tiles);
            if (tiles)
            {
                double image = TileImageSize;
                double width = image + (TilePadding + TileMargin) * 2 + 2;
                double height = image + TileLabelHeight + (TilePadding + TileMargin) * 2 + 2;
                ItemsPanel = new FuncTemplate<Panel?>(() =>
                    new ZenEditor.Controls.VirtualizingTilePanel { ItemWidth = width, ItemHeight = height });
                ItemTemplate = BuildTileTemplate(image);
            }
            else
            {
                ItemsPanel = new FuncTemplate<Panel?>(() => new VirtualizingStackPanel());
                ItemTemplate = BuildRowTemplate(RowImageSize, ShowPathInRows);
            }
        }

        private AssetThumbnail NewThumbnail(double size, double barHeight)
        {
            var thumb = new AssetThumbnail
            {
                ImageSize = size,
                TypeBarHeight = barHeight,
                ShowDirtyBadge = false,
                Thumbnails = Thumbnails,
                Registry = Registry,
                Types = Types,
            };
            thumb.Bind(AssetThumbnail.AssetIdProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Id)));
            thumb.Bind(AssetThumbnail.GlyphProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Glyph)));
            thumb.Bind(Visual.IsVisibleProperty, new Avalonia.Data.Binding(nameof(AssetListItem.HasIcon)));
            return thumb;
        }

        /// <summary>タイル = カード(半透明地 + 角丸)に大サムネ + 2 行の名前。コンテンツブラウザと同じ文法。</summary>
        private IDataTemplate BuildTileTemplate(double image) =>
            new FuncDataTemplate<AssetListItem>((_, _) =>
            {
                var name = new TextBlock
                {
                    TextAlignment = TextAlignment.Center,
                    TextWrapping = TextWrapping.Wrap,
                    MaxLines = 2,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                    Margin = new Thickness(0, 2, 0, 0),
                };
                name.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Name)));

                var stack = new StackPanel { HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Top };
                stack.Children.Add(NewThumbnail(image, 3));
                stack.Children.Add(name);

                var card = new Border
                {
                    Margin = new Thickness(TileMargin),
                    Padding = new Thickness(TilePadding),
                    CornerRadius = new CornerRadius(4),
                    Background = new SolidColorBrush(Color.FromArgb(0x22, 0xFF, 0xFF, 0xFF)),
                    BorderBrush = new SolidColorBrush(Color.FromArgb(0x2E, 0xFF, 0xFF, 0xFF)),
                    BorderThickness = new Thickness(1),
                    Child = stack,
                };
                card.Bind(ToolTip.TipProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Tooltip)));
                ToolTip.SetShowDelay(card, 600);
                return card;
            });

        /// <summary>行 = 小サムネ + 名前(+ 薄字でパス)。ピッカー候補と同じ文法。</summary>
        private IDataTemplate BuildRowTemplate(double image, bool showPath) =>
            new FuncDataTemplate<AssetListItem>((_, _) =>
            {
                var thumb = NewThumbnail(image, 2);
                thumb.Stretch = Stretch.UniformToFill;
                thumb.Margin = new Thickness(0, 0, 6, 0);
                thumb.VerticalAlignment = VerticalAlignment.Center;

                var name = new TextBlock
                {
                    VerticalAlignment = VerticalAlignment.Center,
                    TextTrimming = TextTrimming.CharacterEllipsis,
                };
                name.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Name)));

                var row = new DockPanel { LastChildFill = true };
                row.Children.Add(thumb);
                DockPanel.SetDock(thumb, Dock.Left);
                if (showPath)
                {
                    var path = new TextBlock
                    {
                        VerticalAlignment = VerticalAlignment.Center,
                        TextTrimming = TextTrimming.CharacterEllipsis,
                        Opacity = 0.55,
                        Margin = new Thickness(12, 0, 0, 0),
                    };
                    path.Bind(TextBlock.TextProperty, new Avalonia.Data.Binding(nameof(AssetListItem.DisplayPath)));
                    DockPanel.SetDock(path, Dock.Right);
                    row.Children.Add(path);
                }
                row.Children.Add(name);
                row.Bind(ToolTip.TipProperty, new Avalonia.Data.Binding(nameof(AssetListItem.Tooltip)));
                return row;
            });
    }

    /// <summary><see cref="AssetListView.ItemActivated"/> の引数(開かれた項目)。</summary>
    public sealed class AssetItemActivatedEventArgs : RoutedEventArgs
    {
        public AssetItemActivatedEventArgs(RoutedEvent routedEvent, AssetListItem item) : base(routedEvent) => Item = item;

        public AssetListItem Item { get; }
    }
}
