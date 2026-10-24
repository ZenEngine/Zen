using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Templates;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 均一タイルを<b>仮想化表示</b>する items control(WinUI <c>ItemsView</c> / WPF <c>ListView</c> の TileView 相当)。
    /// <see cref="ListBox"/> を継承して選択・複数選択・コンテキストメニュー・コンテナ生成をそのまま使いつつ、
    /// 既定の <c>ItemsPanel</c> を <see cref="VirtualizingTilePanel"/> にして可視分だけ実体化する。
    /// 消費側は <c>&lt;TileView ItemsSource=... ItemWidth=... ItemHeight=... /&gt;</c> を置くだけ。
    /// </summary>
    public class TileView : ListBox
    {
        public static readonly StyledProperty<double> ItemWidthProperty =
            VirtualizingTilePanel.ItemWidthProperty.AddOwner<TileView>();

        public static readonly StyledProperty<double> ItemHeightProperty =
            VirtualizingTilePanel.ItemHeightProperty.AddOwner<TileView>();

        public TileView()
        {
            // 既定の ItemsPanel = 仮想化タイルパネル。TileView の寸法プロパティを panel へ束縛する。
            ItemsPanel = new FuncTemplate<Panel?>(() =>
            {
                var panel = new VirtualizingTilePanel();
                panel.Bind(VirtualizingTilePanel.ItemWidthProperty, this.GetObservable(ItemWidthProperty));
                panel.Bind(VirtualizingTilePanel.ItemHeightProperty, this.GetObservable(ItemHeightProperty));
                return panel;
            });
        }

        /// <summary>1タイルの幅(均一)。</summary>
        public double ItemWidth
        {
            get => GetValue(ItemWidthProperty);
            set => SetValue(ItemWidthProperty, value);
        }

        /// <summary>1タイルの高さ(均一)。</summary>
        public double ItemHeight
        {
            get => GetValue(ItemHeightProperty);
            set => SetValue(ItemHeightProperty, value);
        }

        // ListBox のコントロールテーマ(ScrollViewer 込みのテンプレート/スタイル)を流用する。
        protected override Type StyleKeyOverride => typeof(ListBox);
    }
}
