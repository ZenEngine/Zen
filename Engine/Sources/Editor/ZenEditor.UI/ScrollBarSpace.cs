using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Presenters;
using Avalonia.Controls.Primitives;
using Avalonia.VisualTree;

namespace ZenEditor.UI
{
    /// <summary>
    /// スクロールバーを内容に**重ねない**(Unity の Inspector / UE の詳細パネルと同じ = バーが自分の幅を取り、内容はその左まで)。
    /// Fluent の既定は、普段は細く隠れていて近づくと内容の上に太く重なる = 右端に置いたボタンがバーの下に入る。
    /// テンプレートは内容を 2 列にまたがせて置く(テンプレート優先度なのでスタイルでは直せない)ので、
    /// 適用後に内容を 1 列目だけに置き直し(ローカル値)、バーを常に出す(自動で隠さない)。
    /// 使い方: <c>ui:ScrollBarSpace.Reserve="True"</c>(ListBox / ScrollViewer 等、ScrollViewer を持つコントロールに付ける)。
    /// </summary>
    public static class ScrollBarSpace
    {
        public static readonly AttachedProperty<bool> ReserveProperty =
            AvaloniaProperty.RegisterAttached<TemplatedControl, bool>("Reserve", typeof(ScrollBarSpace));

        public static void SetReserve(TemplatedControl control, bool value) => control.SetValue(ReserveProperty, value);

        public static bool GetReserve(TemplatedControl control) => control.GetValue(ReserveProperty);

        static ScrollBarSpace()
        {
            ReserveProperty.Changed.AddClassHandler<TemplatedControl>((control, e) =>
            {
                if (e.GetNewValue<bool>())
                {
                    control.TemplateApplied += OnHostTemplateApplied;
                    Apply(control);
                }
                else
                {
                    control.TemplateApplied -= OnHostTemplateApplied;
                }
            });
        }

        private static void OnHostTemplateApplied(object? sender, TemplateAppliedEventArgs e)
        {
            if (sender is TemplatedControl host)
            {
                Apply(host);
            }
        }

        private static void Apply(TemplatedControl host)
        {
            ScrollViewer? viewer = host as ScrollViewer
                ?? host.GetVisualDescendants().OfType<ScrollViewer>().FirstOrDefault();
            if (viewer == null)
            {
                return; // まだテンプレートが無い(TemplateApplied で再試行される)
            }
            viewer.AllowAutoHide = false; // 常に同じ太さで出す(近づいたときだけ太く重なる、をやめる)
            viewer.TemplateApplied -= OnViewerTemplateApplied;
            viewer.TemplateApplied += OnViewerTemplateApplied;
            PlaceContent(viewer);
        }

        private static void OnViewerTemplateApplied(object? sender, TemplateAppliedEventArgs e)
        {
            if (sender is ScrollViewer viewer)
            {
                PlaceContent(viewer);
            }
        }

        private static void PlaceContent(ScrollViewer viewer)
        {
            if (viewer.GetVisualDescendants().OfType<ScrollContentPresenter>().FirstOrDefault() is { } presenter)
            {
                Grid.SetColumnSpan(presenter, 1); // 縦バーの列(2 列目)にかぶせない
                if (viewer.HorizontalScrollBarVisibility != Avalonia.Controls.Primitives.ScrollBarVisibility.Disabled)
                {
                    Grid.SetRowSpan(presenter, 1); // 横バーの行にもかぶせない
                }
            }
        }
    }
}
