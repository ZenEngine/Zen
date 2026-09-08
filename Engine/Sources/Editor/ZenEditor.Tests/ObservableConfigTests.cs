using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.App.Config;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ObservableObject 化した編集モデル(TextureAsset / EditorGeneralConfig)が、C# 標準属性で
    /// メタを表し、NativeTarget 直結で write-through + INPC 通知することを確認する。
    /// </summary>
    public class ObservableConfigTests
    {
        private static Property Field(ConfigSchema s, string n) => s.Root.Fields.First(f => f.Name == n);

        [Fact]
        public void TextureAsset_Schema_StandardAttributes_AndBrowsableExclusion()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(TextureAsset));
            var names = schema.Root.Fields.Select(f => f.Name).ToArray();

            Assert.Contains("MipGen", names);
            // sRGB は独立プロパティにしない。Compression 種別(BaseColor=sRGB / NormalMap・PackedMask・
            // HDR=linear)から導出する — 2 つ持つと「NormalMap かつ sRGB」のような常に誤りの組み合わせが
            // 表現できてしまうため。2026-07 決定、2026-09 に独立プロパティ化を検討して再度この形を選択。
            // リニアで扱いたい色データは PackedMask(= リニアのデータ役)を選ぶ。
            Assert.DoesNotContain("SRGB", names);
            Assert.DoesNotContain("Name", names); // [Browsable(false)]

            Assert.Equal("Mip Gen Settings", Field(schema, "MipGen").EffectiveDisplayName); // [DisplayName]
            Assert.Equal("Compression", Field(schema, "Compression").Category);              // [Category]
            Assert.Equal(TypeKind.Enum, Field(schema, "MipGen").Type.Kind);
            Assert.Equal("0", Field(schema, "CompressionQuality").GetMeta("ClampMin"));       // [Min]
            Assert.Equal("1", Field(schema, "CompressionQuality").GetMeta("ClampMax"));       // [Max]
        }

        [Fact]
        public void TextureAsset_WriteThrough_NotifiesObservers()
        {
            var tex = new TextureAsset();
            string? changed = null;
            tex.PropertyChanged += (_, e) => changed = e.PropertyName;

            // 詳細パネル相当: NativeTarget 経由でモデルへ直接書き込む。
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(TextureAsset));
            IValueSlot slot = new NativeTarget(tex).Slot(Field(schema, "MipGen"));
            slot.Set(new EnumValue((long)MipGenSettings.NoMipmaps));

            Assert.Equal(MipGenSettings.NoMipmaps, tex.MipGen);
            Assert.Equal("MipGen", changed); // observable なので即通知(live-apply の前提)
        }

        [Fact]
        public void EditorGeneralConfig_Observable_WithStandardMeta()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(EditorGeneralConfig));
            Assert.Equal("Field of View", Field(schema, "FieldOfView").EffectiveDisplayName);
            Assert.Equal("10", Field(schema, "FieldOfView").GetMeta("ClampMin"));
            Assert.Equal("170", Field(schema, "FieldOfView").GetMeta("ClampMax"));

            var cfg = new EditorGeneralConfig();
            string? changed = null;
            cfg.PropertyChanged += (_, e) => changed = e.PropertyName;
            cfg.FieldOfView = 120.0;

            Assert.Equal("FieldOfView", changed);
        }
    }
}
