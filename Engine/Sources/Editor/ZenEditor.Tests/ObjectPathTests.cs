using System;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary><c>object</c> の解決(Operations.md §6f.2 / §6f.5 の列挙)。</summary>
    public sealed class ObjectPathTests
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"Quaternion", "category":"record", "fields":[
            { "name":"_x", "kind":"Float" }, { "name":"_y", "kind":"Float" }, { "name":"_z", "kind":"Float" }, { "name":"_w", "kind":"Float" } ] },
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"LightComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[
            { "name":"_intensity", "kind":"Float" },
            { "name":"_rotation", "kind":"Struct", "type":"Quaternion" },
            { "name":"_cascades", "kind":"Vector", "element":{ "kind":"Float" } } ] }
        ] }
        """;

        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly EntityDocument _doc;

        // 木(id は固定):
        //   Sun#7 [LightComponent#10]
        //     Turret#8 [LightComponent#30]
        //       Barrel#9, Barrel#10        … 同名の兄弟
        //   Lamp#14 [LightComponent#20, LightComponent#21]   … 同じ型が 2 つ
        //     LightComponent#16            … 型名と同じ名前の子
        //   Other#12, "e12"#13             … 予約語の形の名前
        //   Name#15                        … 本体のフィールド名と同じ名前のルート
        public ObjectPathTests()
        {
            _factory = new EntityFactory(_registry);
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(_registry);
            Entity sun = Node("Sun", 7, Light(10, intensity: 3f));
            Entity turret = Node("Turret", 8, Light(30, intensity: 1f));
            turret.Children.Add(Node("Barrel", 9));
            turret.Children.Add(Node("Barrel", 10));
            sun.Children.Add(turret);
            Entity lamp = Node("Lamp", 14, Light(20, intensity: 5f), Light(21, intensity: 6f));
            lamp.Children.Add(Node("LightComponent", 16));
            level.Entities.Add(sun);
            level.Entities.Add(lamp);
            level.Entities.Add(Node("Other", 12));
            level.Entities.Add(Node("e12", 13));
            level.Entities.Add(Node("Name", 15));
            _doc = new EntityDocument(level, new UndoRedoHistory());
        }

        private static Entity Node(string name, ulong id, params ComponentInstance[] components)
        {
            var entity = new Entity(name) { Id = new EntityId(id) };
            foreach (ComponentInstance component in components)
            {
                entity.AddComponent(component);
            }
            return entity;
        }

        private ComponentInstance Light(ulong id, float intensity)
        {
            ComponentInstance light = _factory.CreateComponent("LightComponent")!;
            light.Id = new ComponentId(id);
            light.Values.Fields["_intensity"] = new ScalarValue(intensity);
            var rotation = new StructValue();
            rotation.Fields["_x"] = new ScalarValue(0.1f);
            rotation.Fields["_w"] = new ScalarValue(0.9f);
            light.Values.Fields["_rotation"] = rotation;
            var cascades = new ArrayValue();
            cascades.Items.Add(new ScalarValue(1.5f));
            cascades.Items.Add(new ScalarValue(2.5f));
            light.Values.Fields["_cascades"] = cascades;
            return light;
        }

        private ObjectTarget Resolve(string? path, string[]? assetFields = null) => ObjectPath.Resolve(_doc, _registry, path, assetFields);

        private OperationException Fails(string path, string[]? assetFields = null)
        {
            OperationException error = Assert.Throws<OperationException>(() => Resolve(path, assetFields));
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            return error;
        }

        [Fact]
        public void Empty_IsTheAsset()
        {
            Assert.IsType<AssetTarget>(Resolve(null));
            Assert.Equal(string.Empty, Resolve(string.Empty).Canonical);
        }

        [Fact]
        public void ExplicitForms_ResolveIds_TypeNames_AndNamePaths()
        {
            Assert.Equal(7UL, Assert.IsType<EntityTarget>(Resolve("e7")).Entity.Id.Value);
            Assert.Equal("e7/c10", Assert.IsType<ComponentTarget>(Resolve("e7/c10")).Canonical);
            Assert.Equal("e7/c10", Resolve("e7/type/LightComponent").Canonical);
            Assert.Equal("e8", Resolve("names/Sun/Turret").Canonical);
            Assert.Equal("e14", Resolve("names/Lamp").Canonical);
        }

        [Fact]
        public void NamePath_StopsAtReservedWords_AndContinuesWithTheirMeaning()
        {
            Assert.Equal("e8/c30", Resolve("names/Sun/Turret/type/LightComponent").Canonical);
            Assert.Equal("e8/c30", Resolve("names/Sun/Turret/c30").Canonical);
            Assert.Equal("e8", Resolve("e7/names/Turret").Canonical);
            Assert.Contains("needs an entity name", Fails("names").Message);
            Assert.Contains("needs an entity name", Fails("names/e12").Message); // 予約語の形の名前は名前の経路で指せない
        }

        [Fact]
        public void FieldPaths_WalkStructs_AndArrayIndexes()
        {
            var x = Assert.IsType<FieldTarget>(Resolve("e7/c10/fields/_rotation/_x"));
            Assert.Equal("_rotation._x", x.Path);
            Assert.Equal(TypeKind.Float, x.Type.Kind);
            Assert.Equal("_x", x.Leaf.Name); // 葉 = 最後に通った宣言(範囲・読み取り専用はこれで見る)
            Assert.Equal(0.1, ((ScalarValue)x.Value!).AsDouble(), 5);
            Assert.Equal("e7/c10/fields/_rotation/_x", x.Canonical);

            var item = Assert.IsType<FieldTarget>(Resolve("e7/c10/fields/_cascades[1]"));
            Assert.Equal("_cascades[1]", item.Path);
            Assert.Equal(TypeKind.Float, item.Type.Kind);
            Assert.Equal(2.5, ((ScalarValue)item.Value!).AsDouble(), 5);
            Assert.Equal("_cascades", item.Leaf.Name);

            var whole = Assert.IsType<FieldTarget>(Resolve("e7/c10/fields/_cascades"));
            Assert.Equal(TypeKind.Array, whole.Type.Kind);
            Assert.IsType<ArrayValue>(whole.Value);

            Assert.Contains("unknown field", Fails("e7/c10/fields/_nope").Message);
            Assert.Contains("out of range", Fails("e7/c10/fields/_cascades[2]").Message);
            Assert.Contains("not an array", Fails("e7/c10/fields/_rotation[0]").Message);
            Assert.Contains("not a struct", Fails("e7/c10/fields/_intensity/_x").Message);
            Assert.Contains("not a field name", Fails("e7/c10/fields/_cascades[1]x").Message);
            Assert.Contains("needs a field name", Fails("e7/c10/fields").Message);
        }

        [Fact]
        public void Shorthand_TriesComponentType_ThenChildName()
        {
            Assert.Equal("e7", Resolve("Sun").Canonical);
            Assert.Equal("e7/c10", Resolve("Sun/LightComponent").Canonical);
            Assert.Equal("e7/c10/fields/_rotation/_x", Resolve("Sun/LightComponent/_rotation/_x").Canonical);
            Assert.Equal("e8/c30", Resolve("Sun/Turret/LightComponent").Canonical);
            Assert.Equal("e8", Resolve("Sun/Turret").Canonical);
            Assert.Equal("e8", Resolve("e7/Turret").Canonical);
        }

        [Fact]
        public void Ambiguous_Shorthand_Fails_WithExplicitFormsInTheHint()
        {
            OperationException sameType = Fails("e14/type/LightComponent");
            Assert.Contains("2 components", sameType.Message);
            Assert.Contains("e14/c20 | e14/c21", sameType.Hint);

            OperationException typeOrChild = Fails("Lamp/LightComponent");
            Assert.Contains("both a component type and a child name", typeOrChild.Message);
            Assert.Contains("e14/type/LightComponent", typeOrChild.Hint);
            Assert.Contains("e14/names/LightComponent", typeOrChild.Hint);
            Assert.Equal("e16", Resolve("e14/names/LightComponent").Canonical);

            OperationException siblings = Fails("Sun/Turret/Barrel");
            Assert.Contains("2 entities named 'Barrel'", siblings.Message);
            Assert.Contains("e9 | e10", siblings.Hint);
            Assert.Contains("e9 | e10", Fails("names/Sun/Turret/Barrel").Hint);

            OperationException fieldOrRoot = Fails("Name", new[] { "Name" });
            Assert.Contains("both a field of the asset and a root entity", fieldOrRoot.Message);
            Assert.Contains("fields/Name", fieldOrRoot.Hint);
            Assert.Contains("e15", fieldOrRoot.Hint);
            Assert.Equal("e15", Resolve("Name").Canonical); // 本体にフィールドが無ければルートの名前
            var field = Assert.IsType<AssetFieldTarget>(Resolve("fields/Name", new[] { "Name" }));
            Assert.Equal(new[] { "Name" }, field.Segments);
            Assert.Equal("fields/Name", field.Canonical);
            Assert.Equal(new[] { "Speed", "items[0]" }, Assert.IsType<AssetFieldTarget>(Resolve("Speed/items[0]", new[] { "Speed" })).Segments);
            var indexed = Assert.IsType<AssetFieldTarget>(Resolve("Speed[1]", new[] { "Speed" })); // 添字付きでもフィールド名で判定する
            Assert.Equal(new[] { "Speed[1]" }, indexed.Segments);
            Assert.Equal("fields/Speed[1]", indexed.Canonical);
            Assert.Contains("No root entity named 'Speed[1]'", Fails("Speed[1]").Message); // 本体にそのフィールドが無ければルートの名前として探す
        }

        [Fact]
        public void ReservedForms_AlwaysMeanIds_EvenWhenAnEntityHasThatName()
        {
            Assert.Equal("Other", Assert.IsType<EntityTarget>(Resolve("e12")).Entity.Name); // "e12" という名前のルート(#13)ではない
            Assert.Contains("not found", Fails("e99").Message);
            Assert.Contains("is not on", Fails("e7/c99").Message);
            Assert.Contains("No LightComponent", Fails("e12/type/LightComponent").Message);
        }

        [Fact]
        public void MalformedOrder_IsRejected()
        {
            Assert.Contains("needs an entity before", Fails("type/LightComponent").Message);
            Assert.Contains("needs an entity before", Fails("c10").Message);
            Assert.Contains("cannot follow an entity", Fails("e7/e8").Message);
            Assert.Contains("has no fields of its own", Fails("e7/fields/_intensity").Message);
            Assert.Contains("cannot follow a component", Fails("e7/c10/names/Turret").Message);
            Assert.Contains("cannot follow a component", Fails("e7/c10/e8").Message);
            Assert.Contains("empty segment", Fails("e7//c10").Message);
            Assert.Contains("needs a field name", Fails("fields").Message);
            Assert.Contains("No root entity named 'Nope'", Fails("Nope").Message);
            Assert.Contains("No child of entity Sun#7 named 'Nope'", Fails("Sun/Nope").Message);
        }

        [Fact]
        public void CanonicalForm_RoundTrips_ToTheSameTarget()
        {
            foreach (string input in new[] { "Sun", "Sun/LightComponent", "Sun/LightComponent/_rotation/_x", "names/Sun/Turret/c30", "e7/c10/fields/_cascades[1]", "e14/names/LightComponent" })
            {
                ObjectTarget first = Resolve(input);
                ObjectTarget again = Resolve(first.Canonical);
                Assert.Equal(first.Canonical, again.Canonical);
                switch (first)
                {
                    case EntityTarget e: Assert.Same(e.Entity, ((EntityTarget)again).Entity); break;
                    case ComponentTarget c: Assert.Same(c.Component, ((ComponentTarget)again).Component); break;
                    case FieldTarget f: Assert.Same(f.Component, ((FieldTarget)again).Component); Assert.Equal(f.Path, ((FieldTarget)again).Path); break;
                    default: throw new InvalidOperationException(first.GetType().Name);
                }
            }
        }

        // 桁あふれ・末尾の改行(正規表現の `$` は改行の手前にも一致する)が、例外の漏れや別の対象への解決にならない。
        [Fact]
        public void Boundaries_AreArgumentErrors_NotOtherExceptionsOrOtherTargets()
        {
            Assert.Contains("out of range", Fails("e18446744073709551616").Message);
            Assert.Contains("out of range", Fails("e7/c18446744073709551616").Message);
            Assert.Contains("out of range", Fails("e7/c10/fields/_cascades[2147483648]").Message);
            Assert.Contains("No root entity named", Fails("e7\n").Message);
            Assert.Contains("No child of", Fails("e7/c10\n").Message);
            Assert.Contains("not a field name", Fails("e7/c10/fields/_intensity\n").Message);
            Assert.Contains("not a field name", Fails("e7/c10/fields/_cascades[1]\n").Message);
        }

        [Fact]
        public void Fields_NeedTheSchema()
        {
            OperationException error = Assert.Throws<OperationException>(() => ObjectPath.Resolve(_doc, registry: null, "e7/c10/fields/_intensity"));
            Assert.Contains("schema is not loaded", error.Message);
            Assert.Equal("e7/c10", ObjectPath.Resolve(_doc, registry: null, "e7/c10").Canonical); // 文書だけで解決できる所はスキーマ無しでも
        }
    }
}
