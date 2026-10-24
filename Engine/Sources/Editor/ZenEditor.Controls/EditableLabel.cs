using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Interactivity;

namespace ZenEditor.Controls
{
    /// <summary>
    /// テキストラベル(lookless)。通常は表示(<c>PART_Display</c>)、ダブルクリックまたは <see cref="BeginEdit"/> で
    /// インライン編集(<c>PART_Editor</c> = <see cref="InlineEditTextBox"/>)に切替。Enter / フォーカスアウトで
    /// <see cref="Committed"/>、Esc で <see cref="Cancelled"/>。状態は <c>:editing</c> 擬似クラス。
    /// </summary>
    [TemplatePart(PartDisplay, typeof(TextBlock))]
    [TemplatePart(PartEditor, typeof(InlineEditTextBox))]
    [PseudoClasses(":editing")]
    public class EditableLabel : TemplatedControl
    {
        public const string PartDisplay = "PART_Display";
        public const string PartEditor = "PART_Editor";

        public static readonly StyledProperty<string?> TextProperty =
            AvaloniaProperty.Register<EditableLabel, string?>(nameof(Text), defaultBindingMode: BindingMode.TwoWay);

        public static readonly DirectProperty<EditableLabel, bool> IsEditingProperty =
            AvaloniaProperty.RegisterDirect<EditableLabel, bool>(nameof(IsEditing), o => o.IsEditing);

        /// <summary>編集中の文字列(エディタと双方向。確定時に <see cref="Text"/> へ写す)。</summary>
        public static readonly DirectProperty<EditableLabel, string?> EditTextProperty =
            AvaloniaProperty.RegisterDirect<EditableLabel, string?>(nameof(EditText), o => o.EditText, (o, v) => o.EditText = v);

        public static readonly RoutedEvent<RoutedEventArgs> CommittedEvent =
            RoutedEvent.Register<EditableLabel, RoutedEventArgs>(nameof(Committed), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<RoutedEventArgs> CancelledEvent =
            RoutedEvent.Register<EditableLabel, RoutedEventArgs>(nameof(Cancelled), RoutingStrategies.Bubble);

        public event EventHandler<RoutedEventArgs>? Committed
        {
            add => AddHandler(CommittedEvent, value);
            remove => RemoveHandler(CommittedEvent, value);
        }

        public event EventHandler<RoutedEventArgs>? Cancelled
        {
            add => AddHandler(CancelledEvent, value);
            remove => RemoveHandler(CancelledEvent, value);
        }

        private InlineEditTextBox? _editor;
        private bool _editing;
        private string? _editText;

        public EditableLabel()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            DoubleTapped += (_, e) =>
            {
                BeginEdit();
                e.Handled = true; // 親(グラフのグルーピングノード等)の操作を抑止
            };
        }

        /// <summary><c>Themes/EditableLabel.axaml</c> の ControlTheme。</summary>
        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(EditableLabel), nameof(EditableLabel));

        public string? Text
        {
            get => GetValue(TextProperty);
            set => SetValue(TextProperty, value);
        }

        public bool IsEditing => _editing;

        public string? EditText
        {
            get => _editText;
            set => SetAndRaise(EditTextProperty, ref _editText, value);
        }

        /// <summary>編集を開始する(F2 等から呼ぶ)。</summary>
        public void BeginEdit()
        {
            if (_editing)
            {
                return;
            }
            EditText = Text ?? string.Empty;
            SetEditing(true);
            // エディタは可視化されたら自分でフォーカス＆全選択する(InlineEditTextBox)。
        }

        /// <summary>編集中の文字列で確定する。</summary>
        public void CommitEdit()
        {
            if (!_editing)
            {
                return;
            }
            SetEditing(false);
            SetCurrentValue(TextProperty, EditText);
            RaiseEvent(new RoutedEventArgs(CommittedEvent));
        }

        /// <summary>編集を取り消す(<see cref="Text"/> は変えない)。</summary>
        public void CancelEdit()
        {
            if (!_editing)
            {
                return;
            }
            SetEditing(false);
            RaiseEvent(new RoutedEventArgs(CancelledEvent));
        }

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            if (_editor != null)
            {
                _editor.Committed -= OnEditorCommitted;
                _editor.Cancelled -= OnEditorCancelled;
            }
            _editor = e.NameScope.Find<InlineEditTextBox>(PartEditor);
            if (_editor != null)
            {
                _editor.Committed += OnEditorCommitted;
                _editor.Cancelled += OnEditorCancelled;
            }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (!_editing && e.Key == Key.F2)
            {
                BeginEdit();
                e.Handled = true;
                return;
            }
            base.OnKeyDown(e);
        }

        private void OnEditorCommitted(object? sender, RoutedEventArgs e)
        {
            e.Handled = true; // エディタ内部イベントは外へ漏らさず、EditableLabel 自身の Committed に置き換える
            CommitEdit();
        }

        private void OnEditorCancelled(object? sender, RoutedEventArgs e)
        {
            e.Handled = true;
            CancelEdit();
        }

        private void SetEditing(bool editing)
        {
            if (_editing == editing)
            {
                return;
            }
            bool old = _editing;
            _editing = editing;
            PseudoClasses.Set(":editing", editing);
            RaisePropertyChanged(IsEditingProperty, old, editing);
        }
    }
}
