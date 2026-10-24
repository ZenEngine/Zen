using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using ZenEditor.EffectEditor.Properties;

namespace ZenEditor.EffectEditor.Views
{
    /// <summary>
    /// <see cref="EffectValueField"/> の部品を共通の詳細パネルのレジストリに作らせて表示する(色見本・VectorBox・数値・チェックが
    /// 他のエディタと同じ部品になる)。部品は値を <c>PropertyHandle</c> 越しに読み書きし、外からの変更は <c>Refresh</c> で読み直す。
    /// </summary>
    public sealed class EffectPropertyPresenter : ContentControl
    {
        public static readonly StyledProperty<EffectValueField?> FieldProperty =
            AvaloniaProperty.Register<EffectPropertyPresenter, EffectValueField?>(nameof(Field));

        public EffectPropertyPresenter()
        {
            HorizontalContentAlignment = HorizontalAlignment.Left;
            VerticalContentAlignment = VerticalAlignment.Center;
        }

        public EffectValueField? Field
        {
            get => GetValue(FieldProperty);
            set => SetValue(FieldProperty, value);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == FieldProperty)
            {
                Content = Field is { } field ? field.Editors.Create(field.Handle) : null;
            }
        }
    }
}
