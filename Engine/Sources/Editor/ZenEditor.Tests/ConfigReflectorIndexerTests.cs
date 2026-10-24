using System;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ConfigReflector がインデクサ(Vector3.this[int] 等)を編集プロパティとして拾わないこと。
    /// 拾うと Property Matrix / 詳細パネルで Vector3 プロパティを持つアセット型のスキーマ構築が
    /// TargetParameterCountException で落ちる(2026-09-05 実機で発生)。
    /// </summary>
    public class ConfigReflectorIndexerTests
    {
        private sealed class WithVector
        {
            public Vector3 Offset { get; set; } = new(1, 2, 3);
            public Matrix44f Transform { get; set; }
        }

        [Fact]
        public void BuildSchema_SkipsIndexers_OnMathTypes()
        {
            ConfigSchema schema = ConfigReflector.BuildSchema(typeof(WithVector));
            ZnStruct vec = schema.Registry.FindStruct(ConfigReflector.TypeIdOf(typeof(Vector3)))!;
            Assert.DoesNotContain(vec.Fields, f => f.Name == "Item");
            StructValue values = ConfigReflector.ReadValues(new WithVector());
            Assert.NotNull(values.Field("Offset"));
        }

        /// <summary>エディタに載っている全 Asset 派生型(public・非抽象)のスキーマ構築と既定値読み出しが例外なく通る。</summary>
        [Fact]
        public void BuildSchema_Succeeds_ForEveryEditorAssetType()
        {
            Type[] assetTypes = AppDomain.CurrentDomain.GetAssemblies()
                .Where(a => a.GetName().Name?.StartsWith("ZenEditor.", StringComparison.Ordinal) == true)
                .SelectMany(a => { try { return a.GetTypes(); } catch { return Type.EmptyTypes; } })
                .Where(t => typeof(Asset).IsAssignableFrom(t) && t.IsPublic && !t.IsAbstract)
                .ToArray();
            Assert.NotEmpty(assetTypes);
            foreach (Type t in assetTypes)
            {
                ConfigSchema schema = ConfigReflector.BuildSchema(t);
                Assert.NotNull(schema.Root);
                if (t.GetConstructor(Type.EmptyTypes) != null)
                {
                    ConfigReflector.ReadValues(Activator.CreateInstance(t)!);
                }
            }
        }
    }
}
