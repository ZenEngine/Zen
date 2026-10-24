using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// schema.json の "requires"(C++ ZNCLASS(RequireComponent) / C# [RequireComponent&lt;T&gt;] の露出)が
    /// エディタ側モデルへ写り、<see cref="EntityFactory.RequiredComponentClasses"/> が
    /// 「基底チェーン集約+推移閉包・依存が先」の順で返すことを検証する。
    /// エディタの Create Entity / Add Component はこれを使って文書側でも不足分を自動追加する。
    /// </summary>
    public sealed class RequireComponentSchemaTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"LightComponent", "id":3, "category":"record", "super":"EntityComponent",
            "requires":["TransformComponent"], "fields":[] },
          { "name":"PointLightComponent", "id":4, "category":"record", "super":"LightComponent", "fields":[] },
          { "name":"VehicleComponent", "id":5, "category":"record", "super":"EntityComponent",
            "requires":["PointLightComponent"], "fields":[] }
        ] }
        """;

        [Fact]
        public void Requires_IsParsedFromSchema()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            Assert.Equal(new[] { "TransformComponent" }, reg.FindClass("LightComponent")!.Requires);
            Assert.Empty(reg.FindClass("PointLightComponent")!.Requires); // 直接宣言のみ(継承は読み手)
        }

        [Fact]
        public void RequiredComponentClasses_AggregatesBaseChain()
        {
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(Json));
            // 派生(PointLight)は基底(Light)の宣言を継承する。
            var required = factory.RequiredComponentClasses(factory.Registry.FindClass("PointLightComponent")!);
            Assert.Single(required);
            Assert.Equal("TransformComponent", required[0].Name);
        }

        [Fact]
        public void RequiredComponentClasses_TransitiveDependencyFirst()
        {
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(Json));
            // Vehicle → PointLight → (Light 継承) Transform。依存が先に来る順。
            var required = factory.RequiredComponentClasses(factory.Registry.FindClass("VehicleComponent")!);
            Assert.Equal(2, required.Count);
            Assert.Equal("TransformComponent", required[0].Name);
            Assert.Equal("PointLightComponent", required[1].Name);
        }
    }
}
