using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// [TitleProperty] は配列のメタ TitleProperty になり、詳細パネルの要素に ElementTitle メタ(値の列に出すタイトル)が付く。
    /// 名前列は番号 [i] のまま。フィールドが空 / 指定なし = タイトルなし。
    /// </summary>
    public class ConfigReflectorTitlePropertyTests
    {
        public sealed class Item
        {
            public string Name { get; set; } = string.Empty;
            public int Slot { get; set; }
        }

        private sealed class Holder
        {
            [TitleProperty(nameof(Item.Name))]
            public List<Item> Titled { get; set; } = new() { new Item { Name = "Density" }, new Item { Name = "" } };

            public List<Item> Plain { get; set; } = new() { new Item { Name = "Ecotope" } };
        }

        [Fact]
        public void TitleProperty_BecomesMetaAndElementHeaders()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(Holder));
            var target = new NativeTarget(new Holder());

            Property titled = Assert.Single(schema.Root.Fields, f => f.Name == "Titled");
            Assert.Equal("Name", titled.GetMeta("TitleProperty"));
            List<PropertyHandle> titledElements = new PropertyHandle(schema.Registry, titled, target.Slot(titled)).Children().ToList();
            Assert.Equal(new[] { "[0]", "[1]" }, titledElements.Select(c => c.Desc.EffectiveDisplayName)); // 名前列は番号のまま
            Assert.Equal("Density", titledElements[0].Desc.GetMeta(PropertyHandle.ElementTitleMeta));
            Assert.Null(titledElements[1].Desc.GetMeta(PropertyHandle.ElementTitleMeta)); // 空の名前 = タイトルなし

            Property plain = Assert.Single(schema.Root.Fields, f => f.Name == "Plain");
            Assert.Null(plain.GetMeta("TitleProperty"));
            PropertyHandle plainElement = Assert.Single(new PropertyHandle(schema.Registry, plain, target.Slot(plain)).Children());
            Assert.Equal("[0]", plainElement.Desc.EffectiveDisplayName);
            Assert.Null(plainElement.Desc.GetMeta(PropertyHandle.ElementTitleMeta));
        }
    }
}
