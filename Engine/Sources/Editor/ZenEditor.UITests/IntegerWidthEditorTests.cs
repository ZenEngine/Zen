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
            { "name":"_wide", "kind":"Int64" },
            { "name":"_mask", "kind":"UInt64", "default":12297829382473034410 },
            { "name":"_clamped", "kind":"Int32", "meta":{ "ClampMin":"1.9", "ClampMax":"8.5" } },
            { "name":"_negative", "kind":"Int32", "meta":{ "ClampMax":"-1.9" } } ] }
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

            IntegerBox small = Box<IntegerBox>(vm, "_small");
            Assert.Equal((0L, 255L), (small.Minimum, small.Maximum));
            Assert.False(small.HasSliderRange);

            IntegerBox signed = Box<IntegerBox>(vm, "_signed");
            Assert.Equal((-32768L, 32767L), (signed.Minimum, signed.Maximum));

            IntegerBox wide = Box<IntegerBox>(vm, "_wide"); // long 全域 = 範囲を付けない
            Assert.Null(wide.Minimum);
            Assert.Null(wide.Maximum);
        }

        /// <summary>メタデータの範囲が小数でも、範囲の外の整数を許さない(下限は切り上げ・上限は切り下げ)。</summary>
        [AvaloniaFact]
        public void FractionalClampMetadata_RoundsInward()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Schema);
            ZnClass cls = registry.FindClass("Counter")!;
            var vm = new DetailPanelViewModel(undo: null, registry: registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            vm.SetObject(cls, DefaultValues.ForClass(registry, cls));

            IntegerBox clamped = Box<IntegerBox>(vm, "_clamped");
            Assert.Equal((2L, 8L), (clamped.Minimum, clamped.Maximum));
            Assert.Equal(-2L, Box<IntegerBox>(vm, "_negative").Maximum);
        }

        /// <summary>64 ビットの整数は double を経由しない: 2^53 + 1 も、UInt64 の上半分(全 Block)も、表示・書き込みで丸まらない。</summary>
        [AvaloniaFact]
        public void SixtyFourBitFields_KeepEveryBit()
        {
            TypeRegistry registry = ReflectionSchemaLoader.LoadFromJson(Schema);
            ZnClass cls = registry.FindClass("Counter")!;
            var vm = new DetailPanelViewModel(undo: null, registry: registry,
                selection: new SelectionService(), editors: new PropertyEditorRegistry());
            StructValue values = DefaultValues.ForClass(registry, cls);
            vm.SetObject(cls, values);

            UnsignedIntegerBox mask = Box<UnsignedIntegerBox>(vm, "_mask");
            Assert.Equal(0xAAAA_AAAA_AAAA_AAAAul, mask.Value);
            Assert.Equal("12297829382473034410", mask.Text);
            mask.BeginEdit();
            mask.Text = "18446744073709551615"; // ulong の最大
            mask.CommitEdit();
            Assert.Equal(-1L, ((ScalarValue)values.Field("_mask")!).AsInt()); // long のビットパターン = 全ビット 1

            IntegerBox wide = Box<IntegerBox>(vm, "_wide");
            wide.BeginEdit();
            wide.Text = "9007199254740993"; // 2^53 + 1(double では 2^53 に丸まる)
            wide.CommitEdit();
            Assert.Equal(9007199254740993L, ((ScalarValue)values.Field("_wide")!).AsInt());
            Assert.Equal(9007199254740993L, wide.Value);
        }

        private static TBox Box<TBox>(DetailPanelViewModel vm, string name) where TBox : class
        {
            foreach (DetailRow row in vm.Rows)
            {
                if (Find(row, name) is { } hit)
                {
                    return Assert.IsType<TBox>(hit.Editor);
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
