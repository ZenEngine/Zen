using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.Controls;

namespace ZenEditor.UITests
{
    /// <summary>VectorBox: Dimension ぶんの NumericBox を生成し、成分操作を添字付きで通知する。</summary>
    public sealed class VectorBoxTests
    {
        private static VectorBox Mount(VectorBox box)
        {
            var window = new Window { Content = box, Width = 400, Height = 60 };
            window.Show();
            return box;
        }

        [AvaloniaFact]
        public void Dimension_CreatesComponents_WithAxisAndLabels()
        {
            VectorBox box = Mount(new VectorBox { Dimension = 3, X = 1, Y = 2, Z = 3 });

            Assert.Equal(3, box.Components.Count);
            Assert.Equal(3, box.GetVisualDescendants().OfType<NumericBox>().Count());
            Assert.Equal(new[] { 1.0, 2.0, 3.0 }, box.Components.Select(c => c.Value));
            Assert.All(box.Components, c => Assert.True(c.HasAxis)); // 軸色はリソースから結線
            Assert.Equal("Y", ToolTip.GetTip(box.Components[1]));

            box.Dimension = 2;
            Assert.Equal(2, box.Components.Count);
            box.Dimension = 9; // 2..4 にクランプ
            Assert.Equal(4, box.Dimension);
        }

        [AvaloniaFact]
        public void ComponentGesture_RaisesIndexedEvents_AndUpdatesComponentProperty()
        {
            VectorBox box = Mount(new VectorBox { Dimension = 3, Step = 1 });
            var changed = new List<(int Index, double Old, double New)>();
            var started = new List<int>();
            var ended = new List<int>();
            box.ComponentChanged += (_, e) => changed.Add((e.Index, e.OldValue, e.NewValue));
            box.EditStarted += (_, e) => started.Add(e.Index);
            box.EditEnded += (_, e) => ended.Add(e.Index);

            box.Components[2].StepBy(+1);

            Assert.Equal(1, box.Z);
            Assert.Single(changed);
            Assert.Equal((2, 0.0, 1.0), changed[0]);
            Assert.Equal(new[] { 2 }, started);
            Assert.Equal(new[] { 2 }, ended);
            Assert.False(box.IsEditing);
        }

        [AvaloniaFact]
        public void ProgrammaticComponent_PropagatesToBox_WithoutEvent()
        {
            VectorBox box = Mount(new VectorBox { Dimension = 4 });
            int changed = 0;
            box.ComponentChanged += (_, _) => changed++;

            box.W = 4.5;
            box.SetComponent(0, -1);

            Assert.Equal(4.5, box.Components[3].Value);
            Assert.Equal(-1, box.Components[0].Value);
            Assert.Equal(0, changed);

            box.UnsetMask = 0b0010;
            Assert.True(box.Components[1].IsValueUnset);
            Assert.False(box.Components[0].IsValueUnset);
        }
    }
}
