using System;
using Avalonia;
using Avalonia.Controls;

namespace ZenEditor.DetailPanel.Views
{
    /// <summary>
    /// 値セル用の「列幅を要求しない」デコレータ。中身(編集子)の desired 幅を親 Grid に伝えず 0 を報告する
    /// ことで、★列の幅が編集子の MinWidth(アセット参照 180px / Vector3 の 3 ボックス等)に引きずられて
    /// 行ごとに列境界がずれるのを防ぐ。配置は「列幅と中身の desired 幅の大きい方」で行い、はみ出しは
    /// ClipToBounds で切る(UE の Details と同じく、パネルが細いときは編集子の右側が隠れる)。
    /// 高さは中身どおり(行高は変えない)。
    /// </summary>
    public sealed class ColumnFitDecorator : Decorator
    {
        /// <summary>
        /// true = 中身を**列幅で**測って列幅ぴったりに配置する(名前セル: TextTrimming の "…" を効かせる。
        /// Auto 幅の部品(シェブロン/つまみ)は列が狭いとクリップ)。false(既定) = 中身を無限幅で測り
        /// 自然な大きさで配置してはみ出しをクリップ(値セル: 編集子の MinWidth を尊重)。
        /// どちらも親 Grid へは desired 幅 0 を報告する。
        /// </summary>
        public static readonly StyledProperty<bool> FitToColumnProperty =
            AvaloniaProperty.Register<ColumnFitDecorator, bool>(nameof(FitToColumn));

        public bool FitToColumn
        {
            get => GetValue(FitToColumnProperty);
            set => SetValue(FitToColumnProperty, value);
        }

        public ColumnFitDecorator()
        {
            ClipToBounds = true;
        }

        protected override Size MeasureOverride(Size availableSize)
        {
            if (Child == null)
            {
                return default;
            }
            Child.Measure(new Size(FitToColumn ? availableSize.Width : double.PositiveInfinity, availableSize.Height));
            return new Size(0, Child.DesiredSize.Height);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            if (Child == null)
            {
                return finalSize;
            }
            if (FitToColumn)
            {
                // Grid は★列の子を(Auto 行の事前計測で)無限幅で測り直すことがあるため、確定した列幅で
                // 測り直してから配置する = 名前の "…" が列幅基準になる。
                Child.Measure(finalSize);
                Child.Arrange(new Rect(0, 0, finalSize.Width, finalSize.Height));
                return finalSize;
            }
            double width = Math.Max(finalSize.Width, Child.DesiredSize.Width);
            Child.Arrange(new Rect(0, 0, width, finalSize.Height));
            return finalSize;
        }
    }
}
