using System;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.Controls.Curves;
using ZenEditor.CurveEditor.Embedded;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Mock;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 埋め込みカーブの詳細パネル編集子: 行(プレビュー + Edit…)と編集窓(カーブビュー・ツールバー)を実際に開き、
    /// 窓での編集が 1 件の Undo として確定すること、資産参照があるときは Edit が無効になることを確かめる。
    /// </summary>
    public sealed class RuntimeCurvePropertyEditorTests
    {
        private sealed class NoEditors : IPropertyEditorRegistry
        {
            public Control? Create(PropertyHandle handle) => null;
        }

        private static StructValue Value(string asset)
        {
            var key = new StructValue();
            key.Fields["tick"] = new ScalarValue(0L);
            key.Fields["value"] = new ScalarValue(1.0);
            var keys = new ArrayValue();
            keys.Items.Add(key);
            var channel = new StructValue();
            channel.Fields["keys"] = keys;
            var v = new StructValue();
            v.Fields["asset"] = new ScalarValue(asset);
            v.Fields["channel"] = channel;
            return v;
        }

        private static (PropertyHandle Handle, StructValue Owner, UndoRedoHistory History) MakeHandle(string asset = "")
        {
            var owner = new StructValue();
            owner.Fields["Curve"] = Value(asset);
            var history = new UndoRedoHistory();
            var desc = new Property { Name = "Curve", Type = ZnTypeRef.Struct("RuntimeFloatCurve") };
            var slot = new PropertyValueSlot(() => owner.Field("Curve"), v => owner.Fields["Curve"] = v);
            return (new PropertyHandle(new TypeRegistry("test", Array.Empty<ZnType>()), desc, new IValueSlot[] { slot }, history), owner, history);
        }

        [AvaloniaFact]
        public void Row_OpensDialog_AndCommitsOneUndo()
        {
            (PropertyHandle handle, StructValue owner, UndoRedoHistory history) = MakeHandle();
            Control row = RuntimeCurvePropertyEditor.Create(handle, new NoEditors());
            var window = new Window { Content = row, Width = 400, Height = 120 };
            window.Show();
            window.UpdateLayout();
            Button edit = row.GetVisualDescendants().OfType<Button>().Single(b => (string?)b.Content == "Edit…");
            Assert.True(edit.IsEnabled);
            Assert.NotNull(row.GetVisualDescendants().OfType<RuntimeCurvePreview>().Single().Value);

            ZenDialogWindow dialog = RuntimeCurveEditorWindow.Open(edit, handle, RuntimeCurveKind.Float);
            dialog.UpdateLayout();
            CurveEditorView view = dialog.GetVisualDescendants().OfType<CurveEditorView>().Single();
            Assert.NotNull(dialog.GetVisualDescendants().OfType<CurveEditorToolbar>().SingleOrDefault());
            view.State!.Tracks[0].Model.AddKey(500, 3);
            dialog.Close(); // OK / × = 確定

            Assert.Single(history.History);
            var keys = (ArrayValue)((StructValue)((StructValue)owner.Fields["Curve"]).Fields["channel"]).Fields["keys"];
            Assert.Equal(2, keys.Items.Count);
            history.Undo();
            keys = (ArrayValue)((StructValue)((StructValue)owner.Fields["Curve"]).Fields["channel"]).Fields["keys"];
            Assert.Single(keys.Items);
        }

        [AvaloniaFact]
        public void Row_DisablesEdit_WhenAssetIsSet()
        {
            (PropertyHandle handle, _, _) = MakeHandle(new ZenEditor.Primitives.AssetId(3, 4).ToString());
            Control row = RuntimeCurvePropertyEditor.Create(handle, new NoEditors());
            var window = new Window { Content = row, Width = 400, Height = 120 };
            window.Show();
            window.UpdateLayout();
            Button edit = row.GetVisualDescendants().OfType<Button>().Single(b => (string?)b.Content == "Edit…");
            Assert.False(edit.IsEnabled);
            Assert.True(row.GetVisualDescendants().OfType<TextBlock>().Single(t => t.Text == "Using asset").IsVisible);
        }
    }
}
