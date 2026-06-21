using System.Linq;
using Xunit;
using ZenEditor.MaterialEditor.Model.Nodes;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// native(C# リフレクション)スロットの write-through。トップレベルのスカラ書き込みと、
    /// 値型 struct(LinearColor)の子=read-modify-write を検証する。
    /// </summary>
    public class NativeSlotTests
    {
        private static (ConfigSchema Schema, Property Field) Field(string name)
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(CommentNode));
            return (schema, schema.Root.Fields.First(f => f.Name == name));
        }

        [Fact]
        public void TopLevelScalar_WritesThrough()
        {
            var node = new CommentNode();
            (ConfigSchema schema, Property text) = Field("Text");

            IValueSlot slot = new NativeTarget(node).Slot(text);
            Assert.Equal("Comment", ((ScalarValue)slot.Get()!).AsString());

            slot.Set(new ScalarValue("Hello"));
            Assert.Equal("Hello", node.Text); // モデルへ直接反映
        }

        [Fact]
        public void StructChild_ReadModifyWrite_PreservesSiblings()
        {
            var node = new CommentNode(); // CommentColor = (0.043, 0.054, 0.067, 0.65)
            (ConfigSchema schema, Property color) = Field("CommentColor");
            IValueSlot colorSlot = new NativeTarget(node).Slot(color);

            // CommentColor 構造体の子 R/G/B/A を引く。
            Property rField = StructFields(schema, color).First(f => f.Name == "R");
            Property gField = StructFields(schema, color).First(f => f.Name == "G");

            colorSlot.Child(rField).Set(new ScalarValue(0.5));

            // R だけ書き換わり、他成分(G)は保持(RMW が効いている)。
            Assert.Equal(0.5f, node.CommentColor.R, 5);
            Assert.Equal(0.054f, node.CommentColor.G, 5);

            // 連続編集でも前の成分が残る(各 RMW が最新を読む)。
            colorSlot.Child(gField).Set(new ScalarValue(0.25));
            Assert.Equal(0.5f, node.CommentColor.R, 5);
            Assert.Equal(0.25f, node.CommentColor.G, 5);
        }

        [Fact]
        public void WriteGuard_BracketsTopLevelWrites()
        {
            var node = new CommentNode();
            (ConfigSchema schema, Property width) = Field("Width");

            int depth = 0, maxDepth = 0;
            var target = new NativeTarget(node, active =>
            {
                depth += active ? 1 : -1;
                maxDepth = System.Math.Max(maxDepth, depth);
            });

            target.Slot(width).Set(new ScalarValue(300.0));

            Assert.Equal(300.0, node.Width);
            Assert.Equal(1, maxDepth); // 書き込み中だけ depth=1
            Assert.Equal(0, depth);    // 終了後は 0 に戻る
        }

        private static System.Collections.Generic.IReadOnlyList<Property> StructFields(
            ConfigSchema schema, Property structField) =>
            ((ZnStruct)schema.Registry.Resolve(structField.Type)!).Fields;
    }
}
