using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Prefab;
using ZenEditor.Prefab.Cook;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// オブジェクト参照(C++ の <c>EntityHandle</c> / <c>ComponentHandle</c> / <c>TComponentHandle&lt;T&gt;</c>)のエディタ側。
    /// 仕様 = <c>Docs/Design/EntityReference.md</c> §2・§3。
    ///
    /// 貫く規約: **値は保存しているドキュメントのスコープで書く。** テンプレートの中の参照は、インスタンス化のときに
    /// インスタンスの連鎖が前置されて「各個体が自分の中を指す」。cook は identity を cooked local id へ変換する。
    /// </summary>
    public sealed class SceneObjectRefTests
    {
        private sealed class FakeSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public void Add(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id) => _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
        }

        private static TypeRegistry BuildSchema()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var door = new ZnClass
            {
                Id = "DoorComponent",
                Name = "DoorComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_open", Type = ZnTypeRef.Bool } },
            };
            var switchType = new ZnClass
            {
                Id = "SwitchComponent",
                Name = "SwitchComponent",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "_anchor", Type = ZnTypeRef.EntityRef },
                    new Property { Name = "_door", Type = ZnTypeRef.ComponentRef("DoorComponent") },
                    new Property { Name = "_others", Type = ZnTypeRef.Array(ZnTypeRef.EntityRef) },
                },
            };
            return new TypeRegistry("test", new ZnType[] { component, door, switchType });
        }

        private static string RefOf(ComponentInstance component, string field) =>
            ((ScalarValue)component.Values.Field(field)!).AsString();

        /// <summary>
        /// テンプレート: Root(1) の下に Switch(2) と Door(3)。Switch は同じテンプレートの Door を指す
        /// (テンプレートのスコープ = 連鎖なし)。
        /// </summary>
        private static PrefabAsset MakeTemplate(EntityFactory factory)
        {
            var prefab = new PrefabAsset { Name = "Gate" };
            prefab.BindSchema(factory.Registry);

            var root = new Entity("Root") { Id = new EntityId(1) };

            var switchEntity = new Entity("Switch") { Id = new EntityId(2) };
            ComponentInstance switchComponent = factory.CreateComponent("SwitchComponent")!;
            switchComponent.Id = new ComponentId(20);
            switchComponent.Values.Fields["_anchor"] = new ScalarValue("3");
            switchComponent.Values.Fields["_door"] = new ScalarValue("#30");
            var others = new ArrayValue();
            others.Items.Add(new ScalarValue("1"));
            others.Items.Add(new ScalarValue(string.Empty)); // 参照なしの要素はそのまま
            switchComponent.Values.Fields["_others"] = others;
            switchEntity.AddComponent(switchComponent);
            root.Children.Add(switchEntity);

            var doorEntity = new Entity("Door") { Id = new EntityId(3) };
            ComponentInstance doorComponent = factory.CreateComponent("DoorComponent")!;
            doorComponent.Id = new ComponentId(30);
            doorEntity.AddComponent(doorComponent);
            root.Children.Add(doorEntity);

            prefab.Entities.Add(root);
            return prefab;
        }

        [Theory]
        [InlineData("12", new ulong[0], 12UL, 0UL)]
        [InlineData("7/2", new ulong[] { 7 }, 2UL, 0UL)]
        [InlineData("#5", new ulong[0], 0UL, 5UL)]                 // このドキュメントが定義したコンポーネント
        [InlineData("7/#5", new ulong[] { 7 }, 0UL, 5UL)]          // インスタンス 7 の prefab が定義したコンポーネント
        [InlineData("7/3/#5", new ulong[] { 7, 3 }, 0UL, 5UL)]     // ネスト
        public void ParseAndFormat_RoundTrip(string text, ulong[] instances, ulong entity, ulong component)
        {
            Assert.True(SceneObjectRef.TryParse(text, out SceneObjectRef value));
            Assert.Equal(instances, value.Instances);
            Assert.Equal(entity, value.Entity);
            Assert.Equal(component, value.Component);
            Assert.Equal(text, value.ToString());
            Assert.Equal(
                component != 0 ? SceneObjectRef.ForComponent(instances, component) : new SceneObjectRef(instances, entity), value);
        }

        [Fact]
        public void Parse_EmptyIsNone_BrokenIsRejected()
        {
            Assert.True(SceneObjectRef.TryParse(string.Empty, out SceneObjectRef none));
            Assert.False(none.IsValid);
            Assert.Equal(string.Empty, none.ToString());

            Assert.False(SceneObjectRef.TryParse("7//2", out _));
            Assert.False(SceneObjectRef.TryParse("abc", out _));
            Assert.False(SceneObjectRef.TryParse("7/#", out _));
            Assert.False(SceneObjectRef.TryParse("/#5", out _));
            // 旧形式(Entity のパス + '#')は読まない: 定義元を値から証明できないので、推測で読み替えない。
            Assert.False(SceneObjectRef.TryParse("7/2#5", out _));
            Assert.False(SceneObjectRef.TryParse("2#5", out _));
            Assert.False(SceneObjectRef.TryParse("0", out _)); // id 0 は「参照なし」の予約値であって、指す先ではない
        }

        [Fact]
        public void Prepend_LiftsTemplateScopeIntoHostScope()
        {
            SceneObjectRef inTemplate = SceneObjectRef.Parse("3/#5");
            Assert.Equal("7/3/#5", inTemplate.Prepend(new ulong[] { 7 }).ToString());
            Assert.Equal("7/#5", SceneObjectRef.Parse("#5").Prepend(new ulong[] { 7 }).ToString());
            Assert.Equal("7/3/2", SceneObjectRef.Parse("3/2").Prepend(new ulong[] { 7 }).ToString());
            Assert.Equal(inTemplate, inTemplate.Prepend(Array.Empty<ulong>()));
            Assert.False(SceneObjectRef.None.Prepend(new ulong[] { 7 }).IsValid); // 参照なしは参照なしのまま
        }

        [Fact]
        public void SchemaKinds_AreCarriedByTheType()
        {
            Assert.True(ZnTypeRef.EntityRef.IsObjectRef);
            Assert.Equal(TypeKind.String, ZnTypeRef.EntityRef.Kind); // 値表現は文字列(既存の値モデルにそのまま乗る)
            ZnTypeRef typed = ZnTypeRef.ComponentRef("DoorComponent");
            Assert.Equal(ObjectRefKind.Component, typed.ObjectRef);
            Assert.Equal("DoorComponent", typed.ComponentTypeName);
            Assert.False(ZnTypeRef.String.IsObjectRef);
        }

        [Fact]
        public void Instantiate_TwoInstances_EachPointsInsideItself()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var merger = new PrefabMerger(source, factory);

            ulong next = 100;
            foreach (ulong instanceId in new ulong[] { 7, 9 })
            {
                PrefabMergeResult result = merger.Materialize(
                    new PrefabInstanceRecord { InstanceId = instanceId, PrefabLow = prefabId.Low, PrefabHigh = prefabId.High },
                    () => new EntityId(++next),
                    () => new ComponentId(++next));
                Assert.Empty(result.Errors);

                ComponentInstance derivedSwitch = result.Roots.Single().Children[0].Components.Single();
                Assert.Equal($"{instanceId}/3", RefOf(derivedSwitch, "_anchor"));
                Assert.Equal($"{instanceId}/#30", RefOf(derivedSwitch, "_door"));
                var others = (ArrayValue)derivedSwitch.Values.Field("_others")!;
                Assert.Equal($"{instanceId}/1", ((ScalarValue)others.Items[0]).AsString());
                Assert.Equal(string.Empty, ((ScalarValue)others.Items[1]).AsString());
            }
        }

        [Fact]
        public void TopLevelOverride_IsInHostScope_NotLifted()
        {
            // インスタンス 7 のスイッチの参照を、レベルの個体 12 へ向け直す。値は**レベルのスコープ**で保存されており、
            // テンプレートにも id 12 が居たとしても「テンプレートの 12」にはならない(前置しない)。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var merger = new PrefabMerger(source, factory);

            var instance = new PrefabInstanceRecord { InstanceId = 7, PrefabLow = prefabId.Low, PrefabHigh = prefabId.High };
            instance.Properties.Add(new PropertyOverrideRecord
            {
                Path = "", // 宛先 = このインスタンスの prefab 自身が定義したコンポーネント 20(所有 Entity のパスではない)
                ComponentLocalId = 20,
                Field = "_anchor",
                ValueJson = PropertyValueJson.Export(new ScalarValue("12")),
            });
            ulong next = 100;
            PrefabMergeResult result = merger.Materialize(instance, () => new EntityId(++next), () => new ComponentId(++next));

            ComponentInstance derivedSwitch = result.Roots.Single().Children[0].Components.Single();
            Assert.Equal("12", RefOf(derivedSwitch, "_anchor"));      // 上書き = レベルのスコープのまま
            Assert.Equal("7/#30", RefOf(derivedSwitch, "_door"));   // 触っていない値はテンプレート由来 = 前置される
        }

        [Fact]
        public void NestedInstance_ChainGrows_AndNestedOverrideIsLiftedByItsOwnerScope()
        {
            // Outer が Gate をインスタンス 3 としてネストし、その中のスイッチの参照を Outer の個体 5 へ向け直している
            // (この上書きは Outer に保存 = Outer のスコープ)。Outer をレベルにインスタンス 7 として置く。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var gateId = new AssetId(1, 0);
            var outerId = new AssetId(2, 0);
            source.Add(gateId, MakeTemplate(factory));

            var outer = new PrefabAsset { Name = "Outer" };
            outer.BindSchema(registry);
            outer.Entities.Add(new Entity("OuterRoot") { Id = new EntityId(5) });
            var nested = new PrefabInstanceRecord { InstanceId = 3, PrefabLow = gateId.Low, PrefabHigh = gateId.High, ParentEntityId = 5 };
            nested.Properties.Add(new PropertyOverrideRecord
            {
                Path = "", // 宛先 = このインスタンス(3)の中身からの相対。Gate 自身が定義したコンポーネント = スコープ空
                ComponentLocalId = 20,
                Field = "_anchor",
                ValueJson = PropertyValueJson.Export(new ScalarValue("5")),
            });
            outer.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData
                    { FormatVersion = PrefabExtensionData.CurrentFormatVersion, Instances = { nested } }),
            });
            source.Add(outerId, outer);

            var merger = new PrefabMerger(source, factory);
            ulong next = 100;
            PrefabMergeResult result = merger.Materialize(
                new PrefabInstanceRecord { InstanceId = 7, PrefabLow = outerId.Low, PrefabHigh = outerId.High },
                () => new EntityId(++next),
                () => new ComponentId(++next));
            Assert.Empty(result.Errors);

            ComponentInstance derivedSwitch = result.Roots.Single()   // OuterRoot
                .Children.Single()                                     // Gate の Root
                .Children[0].Components.Single();                      // Switch
            Assert.Equal("7/5", RefOf(derivedSwitch, "_anchor"));      // Outer のスコープ(5)→ レベルでは 7/5
            Assert.Equal("7/3/#30", RefOf(derivedSwitch, "_door"));   // Gate のスコープ(#30)→ 7/3/#30
        }

        [Fact]
        public void Cook_TranslatesIdentityToCookedLocalIds()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var merger = new PrefabMerger(source, factory);

            // Prefab の cook と同じ呼び方(自分自身を 1 インスタンスとして実体化)。
            ulong next = 0;
            PrefabMergeResult merged = merger.Materialize(
                new PrefabInstanceRecord { InstanceId = 1, PrefabLow = prefabId.Low, PrefabHigh = prefabId.High },
                () => new EntityId(++next),
                () => new ComponentId(++next));

            string json = PrefabJsonWriter.Write(merged.Roots, Array.Empty<AssetId>(), registry);
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement entities = document.RootElement.GetProperty("entities");
            Assert.Equal(3, entities.GetArrayLength()); // Root(1) → Switch(2) → Door(3)。親 → 子の順

            JsonElement switchNode = entities[1].GetProperty("components")[0];
            JsonElement doorNode = entities[2].GetProperty("components")[0];
            ulong doorEntityId = entities[2].GetProperty("id").GetUInt64();
            ulong doorComponentId = doorNode.GetProperty("id").GetUInt64();
            Assert.NotEqual(0UL, doorComponentId);
            Assert.NotEqual(switchNode.GetProperty("id").GetUInt64(), doorComponentId); // cooked 単位の中で一意

            JsonElement properties = switchNode.GetProperty("properties");
            Assert.Equal(doorEntityId, properties.GetProperty("_anchor").GetProperty("entity").GetUInt64());
            Assert.False(properties.GetProperty("_anchor").TryGetProperty("component", out _));
            Assert.Equal(doorEntityId, properties.GetProperty("_door").GetProperty("entity").GetUInt64());
            Assert.Equal(doorComponentId, properties.GetProperty("_door").GetProperty("component").GetUInt64());

            JsonElement others = properties.GetProperty("_others");
            Assert.Equal(entities[0].GetProperty("id").GetUInt64(), others[0].GetProperty("entity").GetUInt64());
            Assert.Equal(0UL, others[1].GetProperty("entity").GetUInt64()); // 参照なし
        }

        [Fact]
        public void Cook_MissingTarget_BecomesNoReference()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var entity = new Entity("lonely") { Id = new EntityId(1) };
            ComponentInstance switchComponent = factory.CreateComponent("SwitchComponent")!;
            switchComponent.Id = new ComponentId(1);
            switchComponent.Values.Fields["_anchor"] = new ScalarValue("99");      // 居ない
            switchComponent.Values.Fields["_door"] = new ScalarValue("#77");       // 居ないコンポーネント
            entity.AddComponent(switchComponent);

            string json = PrefabJsonWriter.Write(new[] { entity }, Array.Empty<AssetId>(), registry);
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement properties = document.RootElement.GetProperty("entities")[0].GetProperty("components")[0].GetProperty("properties");
            Assert.Equal(0UL, properties.GetProperty("_anchor").GetProperty("entity").GetUInt64());
            Assert.Equal(0UL, properties.GetProperty("_door").GetProperty("entity").GetUInt64());
            Assert.Equal(0UL, properties.GetProperty("_door").GetProperty("component").GetUInt64());
        }

        [Fact]
        public void Identity_OfDerivedAndPlacedEntities_MatchesWhatTheMergerWrites()
        {
            // ピッカーが書く値(SceneObjectIdentity)と、マージがテンプレートの参照へ前置した結果が同じ identity になること。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var merger = new PrefabMerger(source, factory);
            ulong next = 100;
            PrefabMergeResult result = merger.Materialize(
                new PrefabInstanceRecord { InstanceId = 7, PrefabLow = prefabId.Low, PrefabHigh = prefabId.High },
                () => new EntityId(++next),
                () => new ComponentId(++next));

            var placed = new Entity("Lamp") { Id = new EntityId(12) };
            var index = new SceneObjectIndex(result.Roots.Append(placed));

            Entity derivedDoor = result.Roots.Single().Children[1];
            ComponentInstance derivedSwitch = result.Roots.Single().Children[0].Components.Single();
            Assert.Equal("7/3", SceneObjectIdentity.Of(derivedDoor).ToString());
            Assert.Equal("7/#30", SceneObjectIdentity.Of(derivedDoor.Components.Single()).ToString());
            Assert.Equal("12", SceneObjectIdentity.Of(placed).ToString());

            // テンプレート由来の参照値を解決すると、同じインスタンスの中のドアに着く。
            (Entity? entity, ComponentInstance? component) = index.Resolve(SceneObjectRef.Parse(RefOf(derivedSwitch, "_door")));
            Assert.Same(derivedDoor, entity);
            Assert.Same(derivedDoor.Components.Single(), component);

            // 居ない相手は Missing(null)。コンポーネントのキーは所有 Entity を含まないので「Entity だけ居る」は無い。
            Assert.Null(index.Resolve(SceneObjectRef.Parse("9/3")).Entity);
            (Entity? noOwner, ComponentInstance? noComponent) = index.Resolve(SceneObjectRef.Parse("7/#99"));
            Assert.Null(noOwner);
            Assert.Null(noComponent);
            Assert.Empty(index.DuplicateKeys);
        }

        [Fact]
        public void ComponentCandidates_AreFilteredByTypeIncludingDerivedTypes()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var light = new ZnClass { Id = "LightComponent", Name = "LightComponent", BaseId = "EntityComponent", Fields = Array.Empty<Property>() };
            var point = new ZnClass { Id = "PointLightComponent", Name = "PointLightComponent", BaseId = "LightComponent", Fields = Array.Empty<Property>() };
            var registry = new TypeRegistry("test", new ZnType[] { component, light, point });
            var factory = new EntityFactory(registry);

            var entity = new Entity("e") { Id = new EntityId(1) };
            ComponentInstance pointLight = factory.CreateComponent("PointLightComponent")!;
            pointLight.Id = new ComponentId(5);
            entity.AddComponent(pointLight);
            var index = new SceneObjectIndex(new[] { entity });

            Assert.Single(index.Components("LightComponent", registry));   // 基底型の制約に派生型が該当する
            Assert.Single(index.Components(null, registry));               // 型を問わない
            Assert.Empty(index.Components("DoorComponent", registry));
        }

        [Fact]
        public void Cook_ScriptComponent_CarriesCookedIdsInItsBlob()
        {
            // C# スクリプトの値は不透明な ZTFS blob として cooked に入る(cook host も C++ も型を知らない)。中のオブジェクト参照は
            // wire ObjectRef(16B = cooked local id の組)で書き、ランタイムが spawn のときに実行時ハンドルへ書き換える。
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var light = new ZnClass { Id = "PointLightComponent", Name = "PointLightComponent", BaseId = "EntityComponent", Fields = Array.Empty<Property>() };
            var script = new ZnClass
            {
                Id = "Game.LightBlinker",
                Name = "Game.LightBlinker", // 名前空間付き = スクリプト
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "Target", Type = ZnTypeRef.ComponentRef("PointLightComponent") },
                    new Property { Name = "Indicator", Type = ZnTypeRef.EntityRef },
                },
            };
            var registry = new TypeRegistry("test", new ZnType[] { component, light, script });
            var factory = new EntityFactory(registry);

            var blinker = new Entity("Blinker") { Id = new EntityId(5) };
            ComponentInstance blinkerScript = factory.CreateComponent("Game.LightBlinker")!;
            blinkerScript.Id = new ComponentId(50);
            blinkerScript.Values.Fields["Target"] = new ScalarValue("#60"); // 後ろに並ぶ Lamp のライト
            blinkerScript.Values.Fields["Indicator"] = new ScalarValue("6");
            blinker.AddComponent(blinkerScript);
            var lamp = new Entity("Lamp") { Id = new EntityId(6) };
            ComponentInstance lampLight = factory.CreateComponent("PointLightComponent")!;
            lampLight.Id = new ComponentId(60);
            lamp.AddComponent(lampLight);

            string json = PrefabJsonWriter.Write(new[] { blinker, lamp }, Array.Empty<AssetId>(), registry);
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement entities = document.RootElement.GetProperty("entities");
            ulong lampEntityId = entities[1].GetProperty("id").GetUInt64();
            ulong lampLightId = entities[1].GetProperty("components")[0].GetProperty("id").GetUInt64();
            byte[] blob = Convert.FromHexString(entities[0].GetProperty("components")[0].GetProperty("fields").GetString()!);

            Assert.Equal((lampEntityId, lampLightId), ReadObjectRef(blob, "Target"));
            Assert.Equal((lampEntityId, 0UL), ReadObjectRef(blob, "Indicator"));
        }

        /// <summary>ZTFS v2 の blob から、名前つきの wire ObjectRef(16B)を読む。</summary>
        private static (ulong Entity, ulong Component) ReadObjectRef(byte[] blob, string fieldName)
        {
            byte[] name = System.Text.Encoding.UTF8.GetBytes(fieldName);
            for (int i = 6; i + name.Length + 2 + 16 <= blob.Length; i++)
            {
                if (blob[i] == name.Length && blob.AsSpan(i + 1, name.Length).SequenceEqual(name)
                    && blob[i + 1 + name.Length] == 16 /* wire ObjectRef */)
                {
                    int at = i + 1 + name.Length + 2;
                    return (BitConverter.ToUInt64(blob, at), BitConverter.ToUInt64(blob, at + 8));
                }
            }
            throw new InvalidOperationException($"{fieldName} が ObjectRef wire で見つかりません");
        }

        // ===== Prefab 化(構造変更)での付け替え: EntityReference.md §4・V6 =====

        [Fact]
        public void Prefabize_KeepsReferences_InThreeDirections_AsOneUndoUnit()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var undo = new UndoRedoHistory();
            var doc = new EntityDocument(level, undo, new[] { prefabs });

            // House(1) ─ Door(2) / Switch(3)   と、外に Lamp(4)。
            //   Switch._door → Door(集合の中)/ Switch._anchor → Lamp(集合の**外へ**)/ Lamp._door → Door(集合の**外から**)
            Entity Make(string name, EntityId parent, int index)
            {
                EntityId id = doc.AllocateEntityId();
                doc.ApplyLocalChange(new CreateEntity(id, parent, index, name));
                return doc.GetEntity(id);
            }
            ComponentInstance Attach(Entity owner, string type, Action<ComponentInstance>? init = null)
            {
                ComponentInstance component = factory.CreateComponent(type)!;
                component.Id = doc.AllocateComponentId();
                init?.Invoke(component);
                doc.ApplyLocalChange(new AddComponentChange(owner.Id, component));
                return component;
            }
            Entity house = Make("House", EntityId.None, 0);
            Entity door = Make("Door", house.Id, 0);
            Entity switchEntity = Make("Switch", house.Id, 1);
            Entity lamp = Make("Lamp", EntityId.None, 1);
            ComponentInstance doorComponent = Attach(door, "DoorComponent");
            string doorRef = SceneObjectIdentity.Of(doorComponent).ToString();
            ComponentInstance switchComponent = Attach(switchEntity, "SwitchComponent", c =>
            {
                c.Values.Fields["_door"] = new ScalarValue(doorRef);
                c.Values.Fields["_anchor"] = new ScalarValue(SceneObjectIdentity.Of(lamp).ToString());
            });
            ComponentInstance lampComponent = Attach(lamp, "SwitchComponent", c => c.Values.Fields["_door"] = new ScalarValue(doorRef));

            // ① テンプレート化: 集合の中 → テンプレートのスコープ、集合の外 → 外す(テンプレートには保存できない)。
            PrefabConversion.Plan plan = PrefabConversion.BuildTemplate(house, registry);
            ComponentInstance templateSwitch = plan.Template.Children[1].Components.Single();
            Entity templateDoor = plan.Template.Children[0];
            Assert.Equal(SceneObjectIdentity.Of(templateDoor.Components.Single()).ToString(), RefOf(templateSwitch, "_door"));
            Assert.Equal(string.Empty, RefOf(templateSwitch, "_anchor"));
            Assert.Equal(doorRef, RefOf(switchComponent, "_door")); // 元のドキュメントには触らない

            var prefab = new PrefabAsset { Name = "House" };
            prefab.BindSchema(registry);
            prefab.Entities.Add(plan.Template);
            var prefabId = new AssetId(9, 0);
            source.Add(prefabId, prefab);

            // ② 置換。
            int undoDepthBefore = CountUndoSteps(undo);
            Entity? instanceRoot = PrefabConversion.ReplaceWithInstance(doc, prefabs, plan, prefabId, registry);
            Assert.NotNull(instanceRoot);
            var index = new SceneObjectIndex(doc);

            // 集合の外から: 値は付け替えられ、インスタンスの中の Door に解決する。
            (Entity? resolvedDoor, ComponentInstance? resolvedDoorComponent) = index.Resolve(SceneObjectRef.Parse(RefOf(lampComponent, "_door")));
            Assert.NotNull(resolvedDoor);
            Assert.NotNull(resolvedDoorComponent);
            Assert.NotNull(resolvedDoor!.DerivedFrom);
            Assert.NotEqual(doorRef, RefOf(lampComponent, "_door"));

            // 集合の中 / 集合の外へ: 派生の Switch は自分のインスタンスの Door と、レベルの Lamp を指す。
            ComponentInstance derivedSwitch = instanceRoot!.Children[1].Components.Single();
            Assert.Same(resolvedDoorComponent, index.Resolve(SceneObjectRef.Parse(RefOf(derivedSwitch, "_door"))).Component);
            Assert.Same(lamp, index.Resolve(SceneObjectRef.Parse(RefOf(derivedSwitch, "_anchor"))).Entity);

            // ③ 保存 → 再読み込み: 集合の外への参照はインスタンスの上書きとして残り、外からの参照も解決できる。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            var reopened = new EntityDocument(loaded, new UndoRedoHistory(), new[] { new PrefabLevelExtension(source, factory) });
            var reopenedIndex = new SceneObjectIndex(reopened);
            Entity reopenedRoot = loaded.Entities.Single(e => e.DerivedFrom is PrefabLink);
            Entity reopenedLamp = loaded.Entities.Single(e => e.DerivedFrom == null);
            Assert.Same(reopenedLamp,
                reopenedIndex.Resolve(SceneObjectRef.Parse(RefOf(reopenedRoot.Children[1].Components.Single(), "_anchor"))).Entity);
            Assert.NotNull(reopenedIndex.Resolve(SceneObjectRef.Parse(RefOf(reopenedLamp.Components.Single(), "_door"))).Component);

            // ④ Undo は 1 回で全部戻る(削除・インスタンス化・付け替えが同じ単位)。
            undo.Undo();
            Assert.Equal(undoDepthBefore, CountUndoSteps(undo));
            Assert.Equal(doorRef, RefOf(lampComponent, "_door"));
            Assert.Same(door, new SceneObjectIndex(doc).Resolve(SceneObjectRef.Parse(RefOf(lampComponent, "_door"))).Entity);
            Assert.DoesNotContain(level.Entities, e => e.DerivedFrom is PrefabLink);
        }

        // ===== 複製: EntityReference.md §4 =====

        [Fact]
        public void Duplicate_RemapsOnlyTheCopies_KeepsOutsideRefs_AndIsOneUndo()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var undo = new UndoRedoHistory();
            var doc = new EntityDocument(level, undo);

            Entity Make(string name, EntityId parent, int index)
            {
                EntityId id = doc.AllocateEntityId();
                doc.ApplyLocalChange(new CreateEntity(id, parent, index, name));
                return doc.GetEntity(id);
            }
            ComponentInstance Attach(Entity owner, string type, Action<ComponentInstance>? init = null)
            {
                ComponentInstance component = factory.CreateComponent(type)!;
                component.Id = doc.AllocateComponentId();
                init?.Invoke(component);
                doc.ApplyLocalChange(new AddComponentChange(owner.Id, component));
                return component;
            }

            // House ─ Door / Switch、外に Lamp。Switch は Door(中)と Lamp(外)を、Lamp は Door(外から中)を指す。
            Entity house = Make("House", EntityId.None, 0);
            Entity door = Make("Door", house.Id, 0);
            Entity switchEntity = Make("Switch", house.Id, 1);
            Entity lamp = Make("Lamp", EntityId.None, 1);
            ComponentInstance doorComponent = Attach(door, "DoorComponent");
            string doorRef = SceneObjectIdentity.Of(doorComponent).ToString();
            ComponentInstance switchComponent = Attach(switchEntity, "SwitchComponent", c =>
            {
                c.Values.Fields["_door"] = new ScalarValue(doorRef);
                c.Values.Fields["_anchor"] = new ScalarValue(SceneObjectIdentity.Of(lamp).ToString());
            });
            ComponentInstance lampComponent = Attach(lamp, "SwitchComponent", c => c.Values.Fields["_door"] = new ScalarValue(doorRef));

            int stepsBefore = CountUndoSteps(undo);
            EntityDuplication.Result result = EntityDuplication.Duplicate(doc, new[] { house, door }, registry); // 子も選ばれている → 親だけ
            Entity copy = Assert.Single(result.Duplicates);
            Assert.Equal(0, result.SkippedDerived);

            // 元の直後に並び、部分木ごと複製され、id は新しい。
            Assert.Equal(new[] { "House", "House", "Lamp" }, level.Entities.Select(e => e.Name));
            Assert.Same(copy, level.Entities[1]);
            Assert.Equal(new[] { "Door", "Switch" }, copy.Children.Select(e => e.Name));
            Assert.NotEqual(house.Id, copy.Id);

            var index = new SceneObjectIndex(doc);
            ComponentInstance copiedSwitch = copy.Children[1].Components.Single();
            // 集合の中 → 複製側の Door。集合の外 → そのまま Lamp。
            Assert.Same(copy.Children[0], index.Resolve(SceneObjectRef.Parse(RefOf(copiedSwitch, "_door"))).Entity);
            Assert.Same(lamp, index.Resolve(SceneObjectRef.Parse(RefOf(copiedSwitch, "_anchor"))).Entity);
            // 原本と、外から原本を指していた参照は変わらない。
            Assert.Equal(doorRef, RefOf(switchComponent, "_door"));
            Assert.Equal(doorRef, RefOf(lampComponent, "_door"));

            // 1 操作 = 1 Undo。
            undo.Undo();
            Assert.Equal(stepsBefore, CountUndoSteps(undo));
            Assert.Equal(new[] { "House", "Lamp" }, level.Entities.Select(e => e.Name));
        }

        [Fact]
        public void Duplicate_SkipsDerivedEntities()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { prefabs });

            EntityId holderId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(holderId, EntityId.None, 0, "Holder"));
            Entity? instanceRoot = prefabs.Instantiate(doc, prefabId, holderId, 0); // 直置きの個体の下に Prefab インスタンス
            Assert.NotNull(instanceRoot);

            // インスタンスのルートそのもの: 複製しない(所有者はインスタンスの記録であって木ではない)。
            EntityDuplication.Result direct = EntityDuplication.Duplicate(doc, new[] { instanceRoot! }, registry);
            Assert.Empty(direct.Duplicates);
            Assert.Equal(1, direct.SkippedDerived);

            // 直置きの個体: 自分は複製されるが、下にぶら下がる派生個体は飛ばす(保存されない個体を作らない)。
            EntityDuplication.Result holder = EntityDuplication.Duplicate(doc, new[] { doc.GetEntity(holderId) }, registry);
            Entity copy = Assert.Single(holder.Duplicates);
            Assert.Empty(copy.Children);
            Assert.Equal(1, holder.SkippedDerived);
            Assert.Single(prefabs.Instances(doc)); // インスタンスの記録は増えていない
        }

        private static int CountUndoSteps(UndoRedoHistory undo)
        {
            // 戻せる回数を数える(数えた分はやり直して元へ戻す)。
            int steps = 0;
            while (undo.CanUndo)
            {
                undo.Undo();
                steps++;
            }
            for (int i = 0; i < steps; i++)
            {
                undo.Redo();
            }
            return steps;
        }

        // ===== コンポーネントのキー = 定義したドキュメントのスコープ + id(所有 Entity にぶら下げない)=====

        /// <summary>
        /// Level → House → Door の 3 段。Door の Root(1) に、**同じ番号 5** の DoorComponent が 3 個付く:
        /// Door 自身が定義した 5 / House がネストの記録で足した 5 / レベルがインスタンスの記録で足した 5。
        /// House の Switch 6 は Door 由来を(<c>11/#5</c>)、Switch 7 は House が足したものを(<c>#5</c>)指す。
        /// </summary>
        private static (FakeSource Source, PrefabInstanceRecord LevelRecord) MakeThreeDefiners(EntityFactory factory)
        {
            var source = new FakeSource();
            var doorId = new AssetId(1, 0);
            var houseId = new AssetId(2, 0);

            var door = new PrefabAsset { Name = "Door" };
            door.BindSchema(factory.Registry);
            var doorRoot = new Entity("DoorRoot") { Id = new EntityId(1) };
            ComponentInstance doorOwn = factory.CreateComponent("DoorComponent")!;
            doorOwn.Id = new ComponentId(5);
            doorRoot.AddComponent(doorOwn);
            door.Entities.Add(doorRoot);
            source.Add(doorId, door);

            ComponentRecord AddedDoor(bool open)
            {
                ComponentInstance added = factory.CreateComponent("DoorComponent")!;
                added.Values.Fields["_open"] = new ScalarValue(open);
                return new ComponentRecord
                {
                    Id = 5,
                    TypeName = "DoorComponent",
                    Fields = StructValueTaggedCodec.Encode(added.Type, added.Values, factory.Registry),
                };
            }

            var house = new PrefabAsset { Name = "House" };
            house.BindSchema(factory.Registry);
            var houseRoot = new Entity("HouseRoot") { Id = new EntityId(1) };
            foreach ((ulong id, string target) in new[] { (6UL, "11/#5"), (7UL, "#5") })
            {
                ComponentInstance switchComponent = factory.CreateComponent("SwitchComponent")!;
                switchComponent.Id = new ComponentId(id);
                switchComponent.Values.Fields["_door"] = new ScalarValue(target);
                houseRoot.AddComponent(switchComponent);
            }
            house.Entities.Add(houseRoot);
            var nested = new PrefabInstanceRecord { InstanceId = 11, PrefabLow = doorId.Low, PrefabHigh = doorId.High, ParentEntityId = 1 };
            // 追加先のパスは「このインスタンス(11)の中身からの相対」= Door の Root。足したのは House = House のスコープの 5。
            nested.AddedComponents.Add(new AddedComponentRecord { Path = "1", Component = AddedDoor(open: true) });
            house.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData
                {
                    FormatVersion = PrefabExtensionData.CurrentFormatVersion,
                    Instances = { nested },
                }),
            });
            source.Add(houseId, house);

            var levelRecord = new PrefabInstanceRecord { InstanceId = 20, PrefabLow = houseId.Low, PrefabHigh = houseId.High };
            levelRecord.AddedComponents.Add(new AddedComponentRecord { Path = "11/1", Component = AddedDoor(open: false) });
            // 同じ番号 5 への上書きを、定義元ごとに別々に当てる(宛先 = 定義元のスコープ + id)。
            levelRecord.Properties.Add(new PropertyOverrideRecord
            {
                Path = "11", ComponentLocalId = 5, Field = "_open", ValueJson = PropertyValueJson.Export(new ScalarValue(true)),
            });
            levelRecord.Properties.Add(new PropertyOverrideRecord
            {
                Path = "", ComponentLocalId = 5, Field = "_open", ValueJson = PropertyValueJson.Export(new ScalarValue(false)),
            });
            return (source, levelRecord);
        }

        private static bool IsOpen(ComponentInstance door) => ((ScalarValue)door.Values.Field("_open")!).AsBool();

        [Fact]
        public void ThreeDefiners_WithTheSameComponentNumber_ResolveIndependently()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            (FakeSource source, PrefabInstanceRecord levelRecord) = MakeThreeDefiners(factory);

            ulong next = 100;
            PrefabMergeResult result = new PrefabMerger(source, factory).Materialize(
                levelRecord, () => new EntityId(++next), () => new ComponentId(++next));
            Assert.Empty(result.Errors);

            Entity houseRoot = result.Roots.Single();
            Entity doorRoot = houseRoot.Children.Single();
            Assert.Equal(3, doorRoot.Components.Count); // 同型が 3 個。どれも別の個体

            var index = new SceneObjectIndex(result.Roots);
            Assert.Empty(index.DuplicateKeys);
            ComponentInstance fromDoor = index.Resolve(SceneObjectRef.Parse("20/11/#5")).Component!;
            ComponentInstance fromHouse = index.Resolve(SceneObjectRef.Parse("20/#5")).Component!;
            ComponentInstance fromLevel = index.Resolve(SceneObjectRef.Parse("#5")).Component!;
            Assert.Equal(3, new[] { fromDoor, fromHouse, fromLevel }.Distinct().Count());
            Assert.All(new[] { "20/11/#5", "20/#5", "#5" }, key => Assert.Same(doorRoot, index.Resolve(SceneObjectRef.Parse(key)).Entity));

            // 由来: Door 由来と House が足したものは派生(レベルから見ればテンプレートの中身)。レベルが足したものだけがローカル。
            Assert.NotNull(fromDoor.DerivedFrom);
            Assert.NotNull(fromHouse.DerivedFrom);
            Assert.Null(fromLevel.DerivedFrom);
            Assert.Equal(5UL, fromLevel.Id.Value);          // ローカル = 保存されている id のまま
            Assert.NotEqual(fromDoor.Id, fromHouse.Id);     // 派生 = セッションの id(番号が同じでも衝突しない)

            // 上書きは定義元ごとに別の宛先へ当たる(同じ番号 5 でも取り違えない)。
            Assert.True(IsOpen(fromDoor));    // テンプレート false → レベルの上書き true
            Assert.False(IsOpen(fromHouse));  // House が足した値 true → レベルの上書き false
            Assert.False(IsOpen(fromLevel));  // レベルが足した値のまま

            // House の中の参照は、House のスコープで書いた相手へ着く。
            Assert.Equal("20/11/#5", RefOf(houseRoot.Components[0], "_door"));
            Assert.Equal("20/#5", RefOf(houseRoot.Components[1], "_door"));

            // cook: 3 個とも別の cooked id。参照はそれぞれの相手の id になる。
            string json = PrefabJsonWriter.Write(result.Roots, Array.Empty<AssetId>(), registry);
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement entities = document.RootElement.GetProperty("entities");
            ulong[] doorIds = entities[1].GetProperty("components").EnumerateArray().Select(c => c.GetProperty("id").GetUInt64()).ToArray();
            Assert.Equal(3, doorIds.Distinct().Count());
            ulong[] referenced = entities[0].GetProperty("components").EnumerateArray()
                .Select(c => c.GetProperty("properties").GetProperty("_door").GetProperty("component").GetUInt64()).ToArray();
            Assert.Equal(new[] { doorIds[0], doorIds[1] }, referenced); // 並び = Door 由来 → House 追加 → レベル追加
        }

        [Fact]
        public void TwoPlacements_OfTheSameHouse_DoNotCrossWire_AndRemergeKeepsDerivedIds()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            (FakeSource source, PrefabInstanceRecord first) = MakeThreeDefiners(factory);
            var second = new PrefabInstanceRecord { InstanceId = 21, PrefabLow = first.PrefabLow, PrefabHigh = first.PrefabHigh };

            ulong next = 100;
            var merger = new PrefabMerger(source, factory);
            PrefabMergeResult a = merger.Materialize(first, () => new EntityId(++next), () => new ComponentId(++next));
            PrefabMergeResult b = merger.Materialize(second, () => new EntityId(++next), () => new ComponentId(++next));
            var index = new SceneObjectIndex(a.Roots.Concat(b.Roots));
            Assert.Empty(index.DuplicateKeys);

            // それぞれの House の Switch は、自分の House の Door を指す。
            Assert.Equal("21/#5", RefOf(b.Roots.Single().Components[1], "_door"));
            Assert.Same(b.Roots.Single().Children.Single(), index.Resolve(SceneObjectRef.Parse("21/#5")).Entity);
            Assert.Same(a.Roots.Single().Children.Single(), index.Resolve(SceneObjectRef.Parse("20/#5")).Entity);

            // 再マージ: House が足した派生コンポーネントにも同じセッション id を引き継ぐ(churn を出さない)。
            ComponentId before = index.Resolve(SceneObjectRef.Parse("20/#5")).Component!.Id;
            PrefabMergeResult again = merger.Materialize(
                first, () => new EntityId(++next), () => new ComponentId(++next), a.EntityIds, a.ComponentIds);
            Assert.Equal(before, new SceneObjectIndex(again.Roots).Resolve(SceneObjectRef.Parse("20/#5")).Component!.Id);
        }

        [Fact]
        public void LevelCook_ResolvesTheSameKeys_AsTheEditorSession()
        {
            // cook(MaterializeLevel)は最外インスタンスも接頭辞に含めて展開する。記録のパスは「インスタンスの中身からの相対」
            // なので、同じ記録がセッションと同じ相手へ当たる(キーも同じ: 20/11/#5 / 20/#5 / #5)。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            (FakeSource source, PrefabInstanceRecord levelRecord) = MakeThreeDefiners(factory);
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            level.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData
                {
                    FormatVersion = PrefabExtensionData.CurrentFormatVersion,
                    Instances = { levelRecord },
                }),
            });

            ulong next = 100;
            PrefabMergeResult result = new PrefabMerger(source, factory).MaterializeLevel(
                level, () => new EntityId(++next), () => new ComponentId(++next));
            Assert.Empty(result.Errors);

            var index = new SceneObjectIndex(result.Roots);
            Assert.Empty(index.DuplicateKeys);
            ComponentInstance fromDoor = index.Resolve(SceneObjectRef.Parse("20/11/#5")).Component!;
            ComponentInstance fromHouse = index.Resolve(SceneObjectRef.Parse("20/#5")).Component!;
            ComponentInstance fromLevel = index.Resolve(SceneObjectRef.Parse("#5")).Component!;
            Assert.Equal(3, new[] { fromDoor, fromHouse, fromLevel }.Distinct().Count());
            Assert.True(IsOpen(fromDoor));
            Assert.False(IsOpen(fromHouse));
            Assert.False(IsOpen(fromLevel));
            Assert.Equal("20/#5", RefOf(result.Roots.Single().Components[1], "_door"));
        }
    }
}
