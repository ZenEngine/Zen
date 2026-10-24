using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// カラーグレーディングのホイール(属性 ColorGradingMode の付いた Vector4f = r, g, b, master。Docs/Design/ColorGrading.md §6)の詳細パネル編集子:
    /// 点のドラッグが rgb の偏りだけを変えて Undo 1 件になること、数値欄の編集が点へ映ること、ダブルクリックで中立へ戻ること、
    /// Gain は中立が 1 であることを確かめる。
    /// </summary>
    public sealed class ColorWheelEditorTests
    {
        /** C++ の Vector4f(_x/_y/_z/_w)と同じ形。name = 項目名、mode = ColorGradingMode の値(null = 属性なし)。 */
        private static (PropertyHandle Handle, StructValue Owner, UndoRedoHistory History) MakeHandle(string name, double r, double g, double b,
            double master, string? mode = null)
        {
            var vectorType = new ZnStruct
            {
                Id = "Vector4f",
                Name = "Vector4f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                    new Property { Name = "_w", Type = ZnTypeRef.Float },
                },
            };
            var value = new StructValue();
            value.Fields["_x"] = new ScalarValue(r);
            value.Fields["_y"] = new ScalarValue(g);
            value.Fields["_z"] = new ScalarValue(b);
            value.Fields["_w"] = new ScalarValue(master);
            var owner = new StructValue();
            owner.Fields[name] = value;
            var history = new UndoRedoHistory();
            mode ??= char.ToUpperInvariant(name[0]) + name[1..];
            var meta = new Dictionary<string, string>(StringComparer.Ordinal);
            if (mode.Length > 0)
            {
                meta[PropertyEditorRegistry.ColorGradingModeMeta] = mode;
            }
            var desc = new Property { Name = name, Type = ZnTypeRef.Struct("Vector4f"), Meta = meta };
            var slot = new PropertyValueSlot(() => owner.Field(name), v => owner.Fields[name] = v);
            var types = new TypeRegistry("test", new ZnType[] { vectorType });
            return (new PropertyHandle(types, desc, new IValueSlot[] { slot }, history), owner, history);
        }

        private static double Get(StructValue owner, string name, string field)
        {
            string key = field switch { "r" => "_x", "g" => "_y", "b" => "_z", "master" => "_w", _ => field };
            return ((ScalarValue)((StructValue)owner.Fields[name]).Fields[key]).AsDouble();
        }

        private static (Window Window, Control Editor) Show(PropertyHandle handle)
        {
            Control editor = new PropertyEditorRegistry().Create(handle)!;
            Assert.NotNull(editor);
            var window = new Window { Content = editor, Width = 420, Height = 200 };
            window.Show();
            window.UpdateLayout();
            return (window, editor);
        }

        [AvaloniaFact]
        public void NeutralValuesPutThePuckInTheCenter_IncludingGain()
        {
            (PropertyHandle lift, _, _) = MakeHandle("lift", 0, 0, 0, 0);
            (_, Control liftEditor) = Show(lift);
            Assert.Equal(0, liftEditor.GetVisualDescendants().OfType<HsvWheel>().Single().Saturation, 6);

            (PropertyHandle gain, _, _) = MakeHandle("gain", 1, 1, 1, 1);
            (_, Control gainEditor) = Show(gain);
            Assert.Equal(0, gainEditor.GetVisualDescendants().OfType<HsvWheel>().Single().Saturation, 6);
        }

        // 点をドラッグすると rgb の偏りだけが変わる(平均 = 全体の明るさと master はそのまま)。ドラッグ全体で Undo 1 件。
        [AvaloniaFact]
        public void DraggingThePuckChangesOnlyTheColorBalance_AsOneUndo()
        {
            (PropertyHandle handle, StructValue owner, UndoRedoHistory history) = MakeHandle("lift", 0.02, 0.02, 0.02, 0.1);
            (Window window, Control editor) = Show(handle);
            HsvWheel wheel = editor.GetVisualDescendants().OfType<HsvWheel>().Single();
            Point center = wheel.TranslatePoint(new Point(wheel.Bounds.Width / 2, wheel.Bounds.Height / 2), window)!.Value;
            // 中心から上(緑寄りの 90°。HsvWheel は 0° = 右・反時計回り)へ半径の半分まで引く。
            window.MouseDown(center, MouseButton.Left);
            window.MouseMove(center + new Point(0, -wheel.Bounds.Height * 0.15));
            window.MouseMove(center + new Point(0, -wheel.Bounds.Height * 0.25));
            window.MouseUp(center + new Point(0, -wheel.Bounds.Height * 0.25), MouseButton.Left);

            double r = Get(owner, "lift", "r");
            double g = Get(owner, "lift", "g");
            double b = Get(owner, "lift", "b");
            Assert.True(g > r && g > b, $"上へ引くと黄緑〜緑が増える: ({r}, {g}, {b})");
            Assert.Equal(0.02, (r + g + b) / 3, 6); // 平均は変えない
            Assert.Equal(0.1, Get(owner, "lift", "master"), 6);
            Assert.Single(history.History);
            history.Undo();
            Assert.Equal(0.02, Get(owner, "lift", "g"), 6);
        }

        // 数値欄の編集はそのまま書かれ、点がその色の向きへ動く。
        [AvaloniaFact]
        public void EditingTheRedFieldMovesThePuckTowardRed()
        {
            (PropertyHandle handle, StructValue owner, _) = MakeHandle("gain", 1, 1, 1, 1);
            (_, Control editor) = Show(handle);
            NumericBox red = editor.GetVisualDescendants().OfType<NumericBox>().Single(box => (string?)ToolTip.GetTip(box) == "R");
            red.StepBy(+1, KeyModifiers.Shift); // ユーザーの操作(段 0.025 × 10)。プログラムからの代入は書き戻さない
            Assert.Equal(1.25, Get(owner, "gain", "r"), 6);
            HsvWheel wheel = editor.GetVisualDescendants().OfType<HsvWheel>().Single();
            Assert.True(wheel.Saturation > 0.4, $"Gain の中立は 1: 偏り 0.25 / 幅 0.5 = 0.5({wheel.Saturation})");
            Assert.True(wheel.Hue < 1 || wheel.Hue > 359, $"赤 = 0°({wheel.Hue})");
        }

        // ダブルクリックで rgb を中立へ(master はそのまま)。
        [AvaloniaFact]
        public void DoubleClickResetsTheColorBalance()
        {
            (PropertyHandle handle, StructValue owner, _) = MakeHandle("offset", 0.1, -0.05, 0.0, 0.2);
            (Window window, Control editor) = Show(handle);
            HsvWheel wheel = editor.GetVisualDescendants().OfType<HsvWheel>().Single();
            Point center = wheel.TranslatePoint(new Point(wheel.Bounds.Width / 2, wheel.Bounds.Height / 2), window)!.Value;
            Point at = center + new Point(10, 0);
            window.MouseDown(at, MouseButton.Left);
            window.MouseUp(at, MouseButton.Left);
            window.MouseDown(at, MouseButton.Left);
            window.MouseUp(at, MouseButton.Left);
            Assert.Equal(0, Get(owner, "offset", "r"), 6);
            Assert.Equal(0, Get(owner, "offset", "g"), 6);
            Assert.Equal(0, Get(owner, "offset", "b"), 6);
            Assert.Equal(0.2, Get(owner, "offset", "master"), 6);
            Assert.Equal(0, wheel.Saturation, 6);
        }

        // ドラッグ中にエディタがパネルから外されても(離す前に選択が変わった等)、Undo の記録は閉じる = 以後の Undo / Redo が使える。
        [AvaloniaFact]
        public void DetachingDuringADragClosesTheUndoRecord()
        {
            (PropertyHandle handle, StructValue owner, UndoRedoHistory history) = MakeHandle("lift", 0, 0, 0, 0);
            (Window window, Control editor) = Show(handle);
            HsvWheel wheel = editor.GetVisualDescendants().OfType<HsvWheel>().Single();
            Point center = wheel.TranslatePoint(new Point(wheel.Bounds.Width / 2, wheel.Bounds.Height / 2), window)!.Value;
            window.MouseDown(center, MouseButton.Left);
            window.MouseMove(center + new Point(20, 0));
            window.Content = null; // 離す前に外す
            window.UpdateLayout();
            Assert.True(history.CanUndo, "ドラッグの記録が閉じていない(開いた記録があると Undo できない)");
            Assert.True(Get(owner, "lift", "r") > 0);
            history.Undo();
            Assert.Equal(0, Get(owner, "lift", "r"), 6);
        }
    
        // 属性が無い Vector4f は従来どおり数値の欄(ホイールを出すのは属性 ColorGradingMode だけ)。
        [AvaloniaFact]
        public void PlainVector4fWithoutTheAttributeKeepsTheVectorEditor()
        {
            (PropertyHandle handle, _, _) = MakeHandle("position", 1, 2, 3, 4, mode: "");
            (_, Control editor) = Show(handle);
            Assert.Empty(editor.GetVisualDescendants().OfType<HsvWheel>());
        }
    }
}
