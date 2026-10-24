using Avalonia.Headless.XUnit;
using Xunit;
using ZenEditor.Controls;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.UITests
{
    /// <summary>
    /// 整数欄は schema の幅(UInt8 など)を hard の範囲にする。ランタイムは long の下位バイトをフィールドの幅ぶん写すだけなので、
    /// 範囲外を書くと黙って化ける(UInt8 に 300 = 44)。幅だけで両端が決まったときはスライダにしない。
    /// </summary>
    public class IntegerWidthEditorTests
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Counter", "id":2, "category":"record", "super":"EntityComponent", "fields":[
            { "name":"_small", "kind":"UInt8" },
            { "name":"_signed", "kind":"Int16" },
            { "name":"_wide", "kind":"Int64" } ] }
        ] }
        """;

        [AvaloniaFact]
        public void IntegerFields_UseTheirWidthAsHardRange_WithoutBecomingSliders()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Schema);
            ZnClass cls = registry.FindClass("Counter")!;
            var vm = new DetailPanelViewModel(undo: null, registry: registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(cls, DefaultValues.ForClass(registry, cls));

            NumericBox small = Box(vm, "_small");
            Assert.Equal((0.0, 255.0), (small.Minimum, small.Maximum));
            Assert.False(small.HasSliderRange);

            NumericBox signed = Box(vm, "_signed");
            Assert.Equal((-32768.0, 32767.0), (signed.Minimum, signed.Maximum));

            NumericBox wide = Box(vm, "_wide"); // long 全域 = 範囲を付けない
            Assert.Null(wide.Minimum);
            Assert.Null(wide.Maximum);
        }

        private static NumericBox Box(DetailPanelViewModel vm, string name)
        {
            foreach (DetailRow row in vm.Rows)
            {
                if (Find(row, name) is { } hit)
                {
                    return Assert.IsType<NumericBox>(hit.Editor);
                }
            }
            Assert.Fail($"row '{name}' not found");
            return null!;
        }

        private static DetailRow? Find(DetailRow row, string name)
        {
            if (row.Kind == DetailRowKind.Property && row.Handle?.Desc.Name == name)
            {
                return row;
            }
            foreach (DetailRow child in row.Children)
            {
                if (Find(child, name) is { } hit)
                {
                    return hit;
                }
            }
            return null;
        }
    }
}
