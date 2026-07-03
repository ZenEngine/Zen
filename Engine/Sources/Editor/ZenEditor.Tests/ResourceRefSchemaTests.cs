using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C++ reflection の <c>ResourceRef</c>(<c>TResourcePtr&lt;T&gt;</c>)フィールドが schema.json 経由で
    /// 「String 型 + Meta["AssetTypeId"]」へ写ることを検証する(詳細パネルのアセットピッカーが型制約に使う入力)。
    /// </summary>
    public sealed class ResourceRefSchemaTests
    {
        [Fact]
        public void ResourceRefField_MapsToStringWithAssetTypeIdMeta()
        {
            // SchemaDumpCommandlet が出す形。_mesh は StaticMesh(0x4853544D=1213420621)への参照。
            const string json = """
            { "schemaVersion":1, "types":[
              { "name":"SceneComponent", "id":3, "category":"record", "fields":[] },
              { "name":"MeshComponent", "id":2, "category":"record", "super":"SceneComponent", "fields":[] },
              { "name":"StaticMeshComponent", "id":1, "category":"record", "super":"MeshComponent",
                "fields":[ { "name":"_mesh", "kind":"ResourceRef", "resourceTypeId":1213420621 } ] }
            ] }
            """;

            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(json);
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            Property mesh = cls.Fields.First(f => f.Name == "_mesh");

            // 値は Guid 文字列(String)、型制約は Meta["AssetTypeId"] で運ぶ。
            Assert.Equal(TypeKind.String, mesh.Type.Kind);
            Assert.Equal("1213420621", mesh.GetMeta("AssetTypeId"));
        }
    }
}
