using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Data;
using AvaloniaEdit;
using AvaloniaEdit.Highlighting;

namespace ZenEditor.MaterialEditor.Behaviors
{
    /// <summary>
    /// AvaloniaEdit の <see cref="TextEditor"/> を MVVM で束ねるための添付プロパティ。
    /// <see cref="TextEditor.Text"/> は StyledProperty でなく直接バインドできないため、
    /// <see cref="TextProperty"/> 経由で VM の文字列と双方向同期する(code-behind 不要)。
    /// シンタックスハイライトも <see cref="SyntaxHighlightingNameProperty"/> で XAML から指定できる。
    /// </summary>
    public static class AvaloniaEditHelper
    {
        /// <summary>VM の文字列と <see cref="TextEditor.Text"/> を双方向同期する。</summary>
        public static readonly AttachedProperty<string?> TextProperty =
            AvaloniaProperty.RegisterAttached<TextEditor, string?>(
                "Text", typeof(AvaloniaEditHelper), defaultBindingMode: BindingMode.TwoWay);

        /// <summary>ハイライト定義名(<c>HighlightingManager</c> のキー。例 "C++")。</summary>
        public static readonly AttachedProperty<string?> SyntaxHighlightingNameProperty =
            AvaloniaProperty.RegisterAttached<TextEditor, string?>("SyntaxHighlightingName", typeof(AvaloniaEditHelper));

        // Text 変更を editor へ反映する際、editor.TextChanged 起点の書き戻しと二重更新しないための抑止集合。
        private static readonly HashSet<TextEditor> _suppress = new();

        static AvaloniaEditHelper()
        {
            TextProperty.Changed.AddClassHandler<TextEditor>(OnBoundTextChanged);
            SyntaxHighlightingNameProperty.Changed.AddClassHandler<TextEditor>(OnSyntaxHighlightingNameChanged);
        }

        public static string? GetText(TextEditor editor) => editor.GetValue(TextProperty);
        public static void SetText(TextEditor editor, string? value) => editor.SetValue(TextProperty, value);

        public static string? GetSyntaxHighlightingName(TextEditor editor) => editor.GetValue(SyntaxHighlightingNameProperty);
        public static void SetSyntaxHighlightingName(TextEditor editor, string? value) => editor.SetValue(SyntaxHighlightingNameProperty, value);

        private static void OnBoundTextChanged(TextEditor editor, AvaloniaPropertyChangedEventArgs e)
        {
            // 初回バインド適用時に editor.TextChanged を購読(多重購読防止のため一旦解除)。
            editor.TextChanged -= OnEditorTextChanged;
            editor.TextChanged += OnEditorTextChanged;

            string value = e.GetNewValue<string?>() ?? string.Empty;
            if (_suppress.Contains(editor) || editor.Text == value)
            {
                return;
            }
            editor.Text = value;
        }

        private static void OnEditorTextChanged(object? sender, EventArgs e)
        {
            if (sender is not TextEditor editor)
            {
                return;
            }
            _suppress.Add(editor);
            try
            {
                SetText(editor, editor.Text);
            }
            finally
            {
                _suppress.Remove(editor);
            }
        }

        private static void OnSyntaxHighlightingNameChanged(TextEditor editor, AvaloniaPropertyChangedEventArgs e)
        {
            string? name = e.GetNewValue<string?>();
            editor.SyntaxHighlighting = string.IsNullOrEmpty(name)
                ? null
                : HighlightingManager.Instance.GetDefinition(name);
        }
    }
}
