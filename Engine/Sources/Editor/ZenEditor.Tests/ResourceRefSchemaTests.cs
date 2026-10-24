using System.Linq;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// C++ reflection の <c>ResourceRef</c>(<c>TResourcePtr&lt;T&gt;</c>)フィールドが schema.json 経由で
    /// 「String 型 + <see cref="ZnTypeRef.ResourceTypeId"/>」へ写ることを検証する(詳細パネルのアセット
    /// ピッカーが型制約に使う入力)。配列(<c>TArray&lt;TResourcePtr&lt;T&gt;&gt;</c>)は要素の型記述が
    /// 同じ形で ResourceTypeId を運ぶ(=要素にもピッカーが出る)。
    /// </summary>
    public sealed class ResourceRefSchemaTests
    {
        [Fact]
        public void ResourceRefField_MapsToStringWithResourceTypeId()
        {
            // SchemaDumpCommandlet が出す形。_mesh は StaticMesh(FNV-1a 32("Zen.StaticMesh") = 0xC338E823 = 3275286563)への参照。
            const string json = """
            { "schemaVersion":1, "types":[
              { "name":"SceneComponent", "id":3, "category":"record", "fields":[] },
              { "name":"MeshComponent", "id":2, "category":"record", "super":"SceneComponent", "fields":[] },
              { "name":"StaticMeshComponent", "id":1, "category":"record", "super":"MeshComponent",
                "fields":[ { "name":"_mesh", "kind":"ResourceRef", "resourceTypeId":3275286563 } ] }
            ] }
            """;

            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(json);
            ZnClass cls = reg.FindClass("StaticMeshComponent")!;
            Property mesh = cls.Fields.First(f => f.Name == "_mesh");

            // 値は Guid 文字列(String)、型制約は型自身(ResourceTypeId)が運ぶ。
            Assert.Equal(TypeKind.String, mesh.Type.Kind);
            Assert.True(mesh.Type.IsResourceRef);
            Assert.Equal(new AssetTypeId(3275286563u), mesh.Type.ResourceTypeId);
        }

        [Fact]
        public void ArrayOfResourceRef_CarriesResourceTypeIdOnElement()
        {
            // MeshComponent._overrideMaterials(TArray<TResourcePtr<ResMaterial>>)の SchemaDump 出力形。
            // FNV-1a 32("Zen.Material") = 0x1435A64D = 339060301。
            const string json = """
            { "schemaVersion":1, "types":[
              { "name":"EntityComponent", "id":2, "category":"record", "fields":[] },
              { "name":"MeshComponent", "id":1, "category":"record", "super":"EntityComponent", "fields":[
                { "name":"_overrideMaterials", "kind":"Vector",
                  "element": { "kind":"ResourceRef", "resourceTypeId":339060301 } } ] }
            ] }
            """;

            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(json);
            ZnClass cls = reg.FindClass("MeshComponent")!;
            Property overrides = cls.Fields.First(f => f.Name == "_overrideMaterials");

            Assert.Equal(TypeKind.Array, overrides.Type.Kind);
            Assert.NotNull(overrides.Type.Element);
            Assert.Equal(TypeKind.String, overrides.Type.Element!.Kind);
            Assert.True(overrides.Type.Element!.IsResourceRef);
            Assert.Equal(new AssetTypeId(339060301u), overrides.Type.Element!.ResourceTypeId);
        }
    }
}
