using Avalonia.Controls;
using Avalonia.VisualTree;
using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>EditableLabel(lookless): 表示/編集の切替(:editing)、確定で Text 反映、取消で据え置き。</summary>
    public sealed class EditableLabelTests
    {
        private static EditableLabel Mount(EditableLabel label)
        {
            var window = new Window { Content = label, Width = 200, Height = 40 };
            window.Show();
            return label;
        }

        [AvaloniaFact]
        public void BeginEdit_SwitchesToEditor_WithCurrentText()
        {
            EditableLabel label = Mount(new EditableLabel { Text = "Hello" });
            var display = label.FindDescendantOfType<TextBlock>();
            var editor = label.FindDescendantOfType<InlineEditTextBox>();
            Assert.NotNull(display);
            Assert.NotNull(editor);
            Assert.True(display!.IsVisible);
            Assert.False(editor!.IsVisible);

            label.BeginEdit();

            Assert.True(label.IsEditing);
            Assert.Contains(":editing", label.Classes);
            Assert.Equal("Hello", label.EditText);
            Assert.True(editor.IsVisible);
            Assert.False(display.IsVisible);
        }

        [AvaloniaFact]
        public void CommitEdit_WritesText_AndRaisesCommitted()
        {
            EditableLabel label = Mount(new EditableLabel { Text = "Old" });
            int committed = 0, cancelled = 0;
            label.Committed += (_, _) => committed++;
            label.Cancelled += (_, _) => cancelled++;

            label.BeginEdit();
            label.EditText = "New";
            label.CommitEdit();

            Assert.Equal("New", label.Text);
            Assert.False(label.IsEditing);
            Assert.DoesNotContain(":editing", label.Classes);
            Assert.Equal(1, committed);
            Assert.Equal(0, cancelled);
        }

        [AvaloniaFact]
        public void CancelEdit_KeepsText_AndRaisesCancelled()
        {
            EditableLabel label = Mount(new EditableLabel { Text = "Keep" });
            int committed = 0, cancelled = 0;
            label.Committed += (_, _) => committed++;
            label.Cancelled += (_, _) => cancelled++;

            label.BeginEdit();
            label.EditText = "Discard";
            label.CancelEdit();

            Assert.Equal("Keep", label.Text);
            Assert.False(label.IsEditing);
            Assert.Equal(0, committed);
            Assert.Equal(1, cancelled);
        }
    }
}
