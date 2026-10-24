using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C# 設定クラスの既定値 = コンストラクタが入れた値。スキーマの Property.Default に写り、
    /// DetailPanel の「元の値へ戻す」判定(初期値のままなら Reset を出さない)の基準になる。
    /// </summary>
    public class ConfigReflectorDefaultTests
    {
        private sealed class General
        {
            public General()
            {
                FieldOfView = 90.0;
                ShowGrid = true;
                Author = "me";
            }
            public double FieldOfView { get; set; }
            public bool ShowGrid { get; set; }
            public string Author { get; set; }
            public int Zero { get; set; } // 初期化なし = 型のゼロ値
        }

        private sealed class NoDefaultCtor
        {
            public NoDefaultCtor(int x) => Value = x;
            public int Value { get; set; }
        }

        [Fact]
        public void Default_ComesFromDefaultConstructedInstance()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(General));
            Property fov = Assert.Single(schema.Root.Fields, f => f.Name == "FieldOfView");
            Assert.Equal(90.0, Assert.IsType<ScalarValue>(fov.Default).Boxed);
            Property grid = Assert.Single(schema.Root.Fields, f => f.Name == "ShowGrid");
            Assert.Equal(true, Assert.IsType<ScalarValue>(grid.Default).Boxed);
            Property author = Assert.Single(schema.Root.Fields, f => f.Name == "Author");
            Assert.Equal("me", Assert.IsType<ScalarValue>(author.Default).Boxed);
            Property zero = Assert.Single(schema.Root.Fields, f => f.Name == "Zero");
            Assert.NotNull(zero.Default); // ゼロ値も「既定」として明示される
        }

        [Fact]
        public void Default_IsNull_WhenTypeHasNoDefaultConstructor()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(NoDefaultCtor));
            Property value = Assert.Single(schema.Root.Fields, f => f.Name == "Value");
            Assert.Null(value.Default);
        }
    }
}
