using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Sync;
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

            public void Remove(AssetId id) => _prefabs.Remove(id);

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

            // native の値も ZTFS v2(cooked v5)。参照は wire ObjectRef(cooked local id の組)。
            byte[] fields = FieldsOf(switchNode);
            Assert.Equal((doorEntityId, 0UL), ReadObjectRef(fields, "_anchor")); // Entity 参照の component 側は 0
            Assert.Equal((doorEntityId, doorComponentId), ReadObjectRef(fields, "_door"));

            List<(ulong Entity, ulong Component)> others = ReadObjectRefArray(fields, "_others");
            Assert.Equal(entities[0].GetProperty("id").GetUInt64(), others[0].Entity);
            Assert.Equal(0UL, others[1].Entity); // 参照なし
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
            byte[] fields = FieldsOf(document.RootElement.GetProperty("entities")[0].GetProperty("components")[0]);
            Assert.Equal((0UL, 0UL), ReadObjectRef(fields, "_anchor"));
            Assert.Equal((0UL, 0UL), ReadObjectRef(fields, "_door"));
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

        /// <summary>中間 JSON のコンポーネントの値(hex の ZTFS v2 document)。</summary>
        private static byte[] FieldsOf(JsonElement component) => Convert.FromHexString(component.GetProperty("fields").GetString()!);

        /// <summary>ZTFS v2 の blob から、名前つきの wire ObjectRef(16B)を読む。</summary>
        private static (ulong Entity, ulong Component) ReadObjectRef(byte[] blob, string fieldName)
        {
            (byte wire, byte[] payload) = ReadTopLevelField(blob, fieldName);
            Assert.Equal(16, wire); // wire ObjectRef
            return ToObjectRef(payload);
        }

        /// <summary>ZTFS v2 の blob から、名前つきの配列(要素は wire ObjectRef)を読む。</summary>
        private static List<(ulong Entity, ulong Component)> ReadObjectRefArray(byte[] blob, string fieldName)
        {
            (byte wire, byte[] payload) = ReadTopLevelField(blob, fieldName);
            Assert.Equal(8, wire); // wire Array
            int at = 0;
            ulong count = ReadVarUInt(payload, ref at);
            var items = new List<(ulong, ulong)>();
            for (ulong i = 0; i < count; i++)
            {
                byte itemWire = payload[at++];
                int length = (int)ReadVarUInt(payload, ref at);
                Assert.Equal(16, itemWire);
                items.Add(ToObjectRef(payload.AsSpan(at, length).ToArray()));
                at += length;
            }
            return items;
        }

        private static (ulong Entity, ulong Component) ToObjectRef(byte[] payload)
        {
            Assert.Equal(16, payload.Length);
            return (BitConverter.ToUInt64(payload, 0), BitConverter.ToUInt64(payload, 8));
        }

        /// <summary>document 直下のフィールド 1 個(record = 名前長 varint・名前・wire u8・長さ varint・中身)。</summary>
        private static (byte Wire, byte[] Payload) ReadTopLevelField(byte[] blob, string fieldName)
        {
            int at = 6; // 'ZTFS' + version
            while (at < blob.Length)
            {
                int nameLength = (int)ReadVarUInt(blob, ref at);
                string name = System.Text.Encoding.UTF8.GetString(blob, at, nameLength);
                at += nameLength;
                byte wire = blob[at++];
                int length = (int)ReadVarUInt(blob, ref at);
                if (name == fieldName)
                {
                    return (wire, blob.AsSpan(at, length).ToArray());
                }
                at += length;
            }
            throw new InvalidOperationException($"{fieldName} が document にありません");
        }

        private static ulong ReadVarUInt(byte[] data, ref int at)
        {
            ulong result = 0;
            for (int shift = 0; ; shift += 7)
            {
                byte b = data[at++];
                result |= (ulong)(b & 0x7F) << shift;
                if ((b & 0x80) == 0)
                {
                    return result;
                }
            }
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
        public void Duplicate_PrefabInstanceRoot_CopiesThePlacementAsANewInstance()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            var prefabId = new AssetId(1, 0);
            source.Add(prefabId, MakeTemplate(factory));
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var undo = new UndoRedoHistory();
            var doc = new EntityDocument(level, undo, new[] { prefabs });

            Entity original = prefabs.Instantiate(doc, prefabId, EntityId.None, 0)!;
            Assert.NotNull(original);
            doc.ApplyLocalChange(new SetEntityFolder(original.Id, "Props"));
            // 原本への上書き(保存前の編集): Door を開け、Switch の _anchor(テンプレートでは Door)を**同じインスタンスの** Root へ向ける。
            Entity originalDoor = original.Children[1];
            ComponentInstance doorComponent = originalDoor.Components.Single();
            var openValues = (StructValue)doorComponent.Values.Clone();
            openValues.Fields["_open"] = new ScalarValue(true);
            doc.ApplyLocalChange(new SetComponentValuesChange(originalDoor.Id, doorComponent, openValues));
            ComponentInstance switchComponent = original.Children[0].Components.Single();
            var anchorValues = (StructValue)switchComponent.Values.Clone();
            anchorValues.Fields["_anchor"] = new ScalarValue(SceneObjectIdentity.Of(original).ToString());
            doc.ApplyLocalChange(new SetComponentValuesChange(original.Children[0].Id, switchComponent, anchorValues));
            // テンプレートと同じ値へ戻した明示の上書き(記録が真実 = 値が同じでも上書きのまま)。
            var templateOthers = (StructValue)switchComponent.Values.Clone();
            var changedOthers = (StructValue)switchComponent.Values.Clone();
            changedOthers.Fields["_others"] = new ArrayValue();
            doc.ApplyLocalChange(new SetComponentValuesChange(original.Children[0].Id, switchComponent, changedOthers));
            doc.ApplyLocalChange(new SetComponentValuesChange(original.Children[0].Id, switchComponent, templateOthers));
            var switchLink = (PrefabLink)switchComponent.DerivedFrom!;
            // インスタンス側で追加したコンポーネント(Root に Switch をもう 1 つ)。直置きの Lamp が指す。
            ComponentInstance addedComponent = factory.CreateComponent("SwitchComponent")!;
            addedComponent.Id = doc.AllocateComponentId();
            doc.ApplyLocalChange(new AddComponentChange(original.Id, addedComponent));
            // 直置きの Lamp がインスタンスの Door を指す。Lamp とインスタンスを**一緒に**複製すると、複製側どうしで繋がる。
            EntityId lampId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(lampId, EntityId.None, 1, "Lamp"));
            ComponentInstance lampComponent = factory.CreateComponent("SwitchComponent")!;
            lampComponent.Id = doc.AllocateComponentId();
            lampComponent.Values.Fields["_door"] = new ScalarValue(SceneObjectIdentity.Of(doorComponent).ToString());
            var lampTargets = new ArrayValue();
            lampTargets.Items.Add(new ScalarValue(SceneObjectIdentity.Of(addedComponent).ToString()));
            lampComponent.Values.Fields["_others"] = lampTargets;
            doc.ApplyLocalChange(new AddComponentChange(lampId, lampComponent));

            int stepsBefore = CountUndoSteps(undo);
            EntityDuplication.Result result = EntityDuplication.Duplicate(doc, new[] { original, doc.GetEntity(lampId) }, registry);
            Assert.Equal(2, result.Duplicates.Count);
            Entity copy = result.Duplicates[0];
            Entity lampCopy = result.Duplicates[1];
            Assert.Equal(0, result.SkippedDerived);
            Assert.Equal(new[] { "Root", "Root", "Lamp", "Lamp" }, level.Entities.Select(e => e.Name));

            // 新しいインスタンスとして元の直後に並ぶ(記録が 2 つ・InstanceId は別・フォルダは原本と同じ)。
            Assert.Equal(2, prefabs.Instances(doc).Count);
            var copyLink = Assert.IsType<PrefabLink>(copy.DerivedFrom);
            Assert.NotEqual(((PrefabLink)original.DerivedFrom!).InstanceId, copyLink.InstanceId);
            Assert.Same(copy, level.Entities[1]);
            Assert.Equal("Props", copy.FolderPath);
            Assert.Equal(new[] { "Switch", "Door" }, copy.Children.Select(e => e.Name));

            // 上書きは原本の今の状態のまま。参照は複製側の中を指す(テンプレート由来も上書きも)。原本は変わらない。
            var index = new SceneObjectIndex(doc);
            Entity copyDoor = copy.Children[1];
            Assert.True(IsOpen(copyDoor.Components.Single()));
            ComponentInstance copySwitch = copy.Children[0].Components.Single();
            Assert.Same(copyDoor.Components.Single(), index.Resolve(SceneObjectRef.Parse(RefOf(copySwitch, "_door"))).Component);
            Assert.Same(copy, index.Resolve(SceneObjectRef.Parse(RefOf(copySwitch, "_anchor"))).Entity);
            Assert.Same(original, index.Resolve(SceneObjectRef.Parse(RefOf(switchComponent, "_anchor"))).Entity);
            // 明示の上書きの記録も写る(値がテンプレートと同じでも)。
            Assert.True(prefabs.IsOverridden(doc, switchLink, "_others"));
            Assert.True(prefabs.IsOverridden(doc, (PrefabLink)copySwitch.DerivedFrom!, "_others"));
            // 追加したコンポーネントは新しい id で複製され、一緒に複製した Lamp の参照は複製側の追加コンポーネントを指す。
            ComponentInstance copiedAdded = copy.Components.Single(c => c.DerivedFrom == null);
            Assert.NotEqual(addedComponent.Id, copiedAdded.Id);
            string copiedLampTarget = ((ScalarValue)((ArrayValue)lampCopy.Components.Single().Values.Field("_others")!).Items[0]).AsString();
            Assert.Same(copiedAdded, index.Resolve(SceneObjectRef.Parse(copiedLampTarget)).Component);
            Assert.Same(copyDoor.Components.Single(),
                index.Resolve(SceneObjectRef.Parse(RefOf(lampCopy.Components.Single(), "_door"))).Component);
            Assert.Same(doorComponent, index.Resolve(SceneObjectRef.Parse(RefOf(lampComponent, "_door"))).Component);

            // 保存 → 再読み込み: 2 つの配置がそれぞれの上書きを持って戻る。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            var reopenedPrefabs = new PrefabLevelExtension(source, factory);
            var reopened = new EntityDocument(loaded, new UndoRedoHistory(), new[] { reopenedPrefabs });
            Assert.Equal(2, reopenedPrefabs.Instances(reopened).Count);
            List<Entity> roots = loaded.Entities.Where(e => e.DerivedFrom is PrefabLink).ToList();
            Assert.Equal(2, roots.Count);
            var reopenedIndex = new SceneObjectIndex(reopened);
            foreach (Entity root in roots)
            {
                Assert.True(IsOpen(root.Children[1].Components.Single()));
                Assert.Equal("Props", root.FolderPath);
                Assert.Same(root,
                    reopenedIndex.Resolve(SceneObjectRef.Parse(RefOf(root.Children[0].Components.Single(), "_anchor"))).Entity);
            }

            // 1 操作 = 1 Undo(配置の記録も一緒に戻る)。
            undo.Undo();
            Assert.Equal(stepsBefore, CountUndoSteps(undo));
            Assert.Single(prefabs.Instances(doc));
            Assert.Equal(new[] { "Root", "Lamp" }, level.Entities.Select(e => e.Name));
            undo.Redo(); // やり直しで配置の記録も戻る
            Assert.Equal(2, prefabs.Instances(doc).Count);
            Assert.Equal(new[] { "Root", "Root", "Lamp", "Lamp" }, level.Entities.Select(e => e.Name));
        }

        [Fact]
        public void Duplicate_PlainParentCarriesItsPrefabInstance_AndSkipsPartsOfAnInstance()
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

            // Holder ─ [Before, <インスタンス>, After]
            EntityId holderId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(holderId, EntityId.None, 0, "Holder"));
            EntityId beforeId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(beforeId, holderId, 0, "Before"));
            Entity? instanceRoot = prefabs.Instantiate(doc, prefabId, holderId, 1);
            Assert.NotNull(instanceRoot);
            EntityId afterId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(afterId, holderId, 2, "After"));

            // 直置きの親を複製すると、下の Prefab 配置も新しいインスタンスとして同じ位置に付いてくる。
            EntityDuplication.Result holder = EntityDuplication.Duplicate(doc, new[] { doc.GetEntity(holderId) }, registry);
            Entity copy = Assert.Single(holder.Duplicates);
            Assert.Equal(0, holder.SkippedDerived);
            Assert.Equal(new[] { "Before", "Root", "After" }, copy.Children.Select(e => e.Name));
            Assert.IsType<PrefabLink>(copy.Children[1].DerivedFrom);
            Assert.Equal(2, prefabs.Instances(doc).Count);

            // 配置の中に置いた**別の配置**も、配置を複製すると一緒に付いてくる(並びも原本どおり)。
            //   Root ─ [B(別の配置), X(追加), Switch, Door, H(追加) ─ [C(別の配置)]]
            Entity? placedB = prefabs.Instantiate(doc, prefabId, instanceRoot!.Id, 0);
            Assert.NotNull(placedB);
            EntityId xId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(xId, instanceRoot.Id, 1, "X"));
            EntityId hId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(hId, instanceRoot.Id, 4, "H"));
            Entity? placedC = prefabs.Instantiate(doc, prefabId, hId, 0);
            Assert.NotNull(placedC);
            Assert.Equal(new[] { "Root", "X", "Switch", "Door", "H" }, instanceRoot.Children.Select(e => e.Name));
            Assert.Equal(4, prefabs.Instances(doc).Count);

            EntityDuplication.Result carried = EntityDuplication.Duplicate(doc, new[] { instanceRoot }, registry);
            Entity carriedCopy = Assert.Single(carried.Duplicates);
            Assert.Equal(new[] { "Root", "X", "Switch", "Door", "H" }, carriedCopy.Children.Select(e => e.Name));
            ulong copyInstance = ((PrefabLink)carriedCopy.DerivedFrom!).InstanceId;
            var carriedB = Assert.IsType<PrefabLink>(carriedCopy.Children[0].DerivedFrom);
            Assert.NotEqual(((PrefabLink)placedB!.DerivedFrom!).InstanceId, carriedB.InstanceId);
            Assert.NotEqual(copyInstance, carriedB.InstanceId);
            Assert.Null(carriedCopy.Children[1].DerivedFrom); // X は追加個体のまま
            // H の下の C は**配置として 1 つだけ**(追加個体の木として二重に実体化しない)。
            Entity carriedC = Assert.Single(carriedCopy.Children[4].Children);
            var carriedCLink = Assert.IsType<PrefabLink>(carriedC.DerivedFrom);
            Assert.NotEqual(((PrefabLink)placedC!.DerivedFrom!).InstanceId, carriedCLink.InstanceId);
            Assert.Equal(new[] { "Switch", "Door" }, carriedC.Children.Select(e => e.Name));
            Assert.Equal(7, prefabs.Instances(doc).Count);

            // 保存 → 再読み込みでも同じ(H の下の C が二重にならず、並びも保たれる)。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            _ = new EntityDocument(loaded, new UndoRedoHistory(), new[] { new PrefabLevelExtension(source, factory) });
            Entity reopenedHolder = loaded.Entities.First(e => e.Name == "Holder"); // 原本(複製は後ろ)
            Assert.Equal(new[] { "Before", "Root", "Root", "After" }, reopenedHolder.Children.Select(e => e.Name));
            Entity reopenedRoot = reopenedHolder.Children[1];
            Assert.Equal(new[] { "Root", "X", "Switch", "Door", "H" }, reopenedRoot.Children.Select(e => e.Name));
            Entity reopenedC = Assert.Single(reopenedRoot.Children[4].Children);
            Assert.IsType<PrefabLink>(reopenedC.DerivedFrom);

            // インスタンスの中の個体(配置ルートでない派生個体)は単独では複製できない = 見送り。
            EntityDuplication.Result part = EntityDuplication.Duplicate(doc, new[] { instanceRoot.Children.Single(e => e.Name == "Door") }, registry);
            Assert.Empty(part.Duplicates);
            Assert.Equal(1, part.SkippedDerived);
            Assert.Equal(7, prefabs.Instances(doc).Count);
        }

        [Fact]
        public void Reopen_KeepsSiblingOrder_OfSeveralPlacementsUnderOneParent()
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

            // A(配置)の下: 作った順は B → C だが、並びは [C, X(追加), B, Switch, Door]。
            Entity a = prefabs.Instantiate(doc, prefabId, EntityId.None, 0)!;
            Entity b = prefabs.Instantiate(doc, prefabId, a.Id, 0)!;
            Entity c = prefabs.Instantiate(doc, prefabId, a.Id, 0)!;
            EntityId xId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(xId, a.Id, 1, "X"));
            ulong bInstance = ((PrefabLink)b.DerivedFrom!).InstanceId;
            ulong cInstance = ((PrefabLink)c.DerivedFrom!).InstanceId;
            Assert.Equal(new[] { "Root", "X", "Root", "Switch", "Door" }, a.Children.Select(e => e.Name));

            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            _ = new EntityDocument(loaded, new UndoRedoHistory(), new[] { new PrefabLevelExtension(source, factory) });

            Entity reopenedA = Assert.Single(loaded.Entities);
            Assert.Equal(new[] { "Root", "X", "Root", "Switch", "Door" }, reopenedA.Children.Select(e => e.Name));
            Assert.Equal(cInstance, ((PrefabLink)reopenedA.Children[0].DerivedFrom!).InstanceId);
            Assert.Equal(bInstance, ((PrefabLink)reopenedA.Children[2].DerivedFrom!).InstanceId);
        }

        // ===== コピー&ペースト: EntityReference.md §4 =====

        private sealed class RecordingBridge : ISceneSyncBridge
        {
            public List<SceneSyncMessage> Sent { get; } = new();
#pragma warning disable CS0067
            public event Action<SceneSyncMessage>? Received;
#pragma warning restore CS0067
            public void Send(SceneSyncMessage message) => Sent.Add(message);
        }

        /// <summary>
        /// レベル: A(Prefab 配置。Switch._anchor を Root へ上書き・Root に追加コンポーネント)と、直置きの Lamp
        /// (A の Door と、直置きの Other を指す)と Other。
        /// </summary>
        private static (EntityDocument Doc, UndoRedoHistory Undo, LevelAsset Level, PrefabLevelExtension Prefabs, Entity A, Entity Lamp, Entity Other)
            MakeClipboardScene(TypeRegistry registry, EntityFactory factory, FakeSource source)
        {
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var undo = new UndoRedoHistory();
            var doc = new EntityDocument(level, undo, new[] { prefabs });
            Entity a = prefabs.Instantiate(doc, new AssetId(1, 0), EntityId.None, 0)!;
            ComponentInstance switchComponent = a.Children[0].Components.Single();
            var values = (StructValue)switchComponent.Values.Clone();
            values.Fields["_anchor"] = new ScalarValue(SceneObjectIdentity.Of(a).ToString());
            doc.ApplyLocalChange(new SetComponentValuesChange(a.Children[0].Id, switchComponent, values));
            ComponentInstance added = factory.CreateComponent("SwitchComponent")!;
            added.Id = doc.AllocateComponentId();
            doc.ApplyLocalChange(new AddComponentChange(a.Id, added));

            EntityId otherId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(otherId, EntityId.None, 1, "Other"));
            EntityId lampId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(lampId, EntityId.None, 2, "Lamp"));
            ComponentInstance lampComponent = factory.CreateComponent("SwitchComponent")!;
            lampComponent.Id = doc.AllocateComponentId();
            lampComponent.Values.Fields["_door"] = new ScalarValue(SceneObjectIdentity.Of(a.Children[1].Components.Single()).ToString());
            lampComponent.Values.Fields["_anchor"] = new ScalarValue(SceneObjectIdentity.Of(doc.GetEntity(otherId)).ToString());
            doc.ApplyLocalChange(new AddComponentChange(lampId, lampComponent));
            return (doc, undo, level, prefabs, a, doc.GetEntity(lampId), doc.GetEntity(otherId));
        }

        private static IEnumerable<ulong> AllIds(IEnumerable<Entity> entities) =>
            entities.SelectMany(e => new[] { e.Id.Value }.Concat(AllIds(e.Children)));

        [Fact]
        public void CopyPaste_SameLevel_MakesNewPlacementWithFreshIds_ReachesRuntime_AndIsOneUndo()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            source.Add(new AssetId(1, 0), MakeTemplate(factory));
            (EntityDocument doc, UndoRedoHistory undo, LevelAsset level, PrefabLevelExtension prefabs, Entity a, Entity lamp, Entity other)
                = MakeClipboardScene(registry, factory, source);

            string? text = EntityClipboard.Copy(doc, new[] { a, lamp }, factory, out int skipped);
            Assert.NotNull(text);
            Assert.Equal(0, skipped);
            Assert.True(EntityClipboard.IsPayload(text));
            // コピーは原本を変えない(記録も並びも)。
            Assert.Single(prefabs.Instances(doc));
            Assert.Equal(new[] { "Root", "Other", "Lamp" }, level.Entities.Select(e => e.Name));

            // コピーの後で原本を消しても、貼るのはコピーした時点の写し。
            doc.ApplyLocalChanges(doc.DeleteChangesFor(a), "Delete");
            Assert.Empty(prefabs.Instances(doc));

            var bridge = new RecordingBridge();
            using var sync = new SceneSyncService(bridge);
            sync.Attach(doc);
            bridge.Sent.Clear();
            HashSet<ulong> idsBefore = AllIds(level.Entities).ToHashSet();
            int stepsBefore = CountUndoSteps(undo);

            EntityDuplication.Result? result = EntityClipboard.Paste(doc, text!, EntityId.None, level.Entities.Count, factory);
            Assert.NotNull(result);
            Assert.Equal(2, result!.Duplicates.Count);
            Entity pastedA = result.Duplicates[0];
            Entity pastedLamp = result.Duplicates[1];
            Assert.Equal(new[] { "Other", "Lamp", "Root", "Lamp" }, level.Entities.Select(e => e.Name));

            // id: 貼った個体は既存と衝突しない新しい id。配置は新しいインスタンス(記録 1 件)。
            Assert.DoesNotContain(pastedLamp.Id.Value, idsBefore);
            Assert.Equal(pastedLamp.Id, doc.GetEntity(pastedLamp.Id).Id);
            PrefabInstanceRecord record = Assert.Single(prefabs.Instances(doc));
            var pastedLink = Assert.IsType<PrefabLink>(pastedA.DerivedFrom);
            Assert.Equal(record.InstanceId, pastedLink.InstanceId);
            Assert.NotEqual(((PrefabLink)a.DerivedFrom!).InstanceId, pastedLink.InstanceId); // 消した番号を再利用しない
            ComponentInstance pastedAdded = pastedA.Components.Single(c => c.DerivedFrom == null);
            Assert.NotNull(pastedAdded);

            // 上書きは写しのまま。参照: 集合の中 → 貼った側、集合の外(Other)→ 同じレベルなのでそのまま。
            var index = new SceneObjectIndex(doc);
            ComponentInstance pastedSwitch = pastedA.Children[0].Components.Single();
            Assert.Same(pastedA, index.Resolve(SceneObjectRef.Parse(RefOf(pastedSwitch, "_anchor"))).Entity);
            ComponentInstance pastedLampComponent = pastedLamp.Components.Single();
            Assert.Same(pastedA.Children[1].Components.Single(),
                index.Resolve(SceneObjectRef.Parse(RefOf(pastedLampComponent, "_door"))).Component);
            Assert.Same(other, index.Resolve(SceneObjectRef.Parse(RefOf(pastedLampComponent, "_anchor"))).Entity);

            // ランタイムへ: 貼った全個体(配置の中身も)が Spawn される。
            var spawned = bridge.Sent.OfType<SpawnEntity>().Select(m => m.Id).ToHashSet();
            foreach (ulong id in AllIds(result.Duplicates))
            {
                Assert.Contains(new EntityId(id), spawned);
            }

            // 1 操作 = 1 Undo: 取り消すと記録ごと消え、ランタイムにも Destroy が届く。やり直しで戻る。
            Assert.Equal(stepsBefore + 1, CountUndoSteps(undo));
            bridge.Sent.Clear();
            undo.Undo();
            Assert.Empty(prefabs.Instances(doc));
            Assert.Equal(new[] { "Other", "Lamp" }, level.Entities.Select(e => e.Name));
            Assert.Contains(bridge.Sent.OfType<DestroyEntity>(), m => m.Id == pastedA.Id);
            undo.Redo();
            Assert.Single(prefabs.Instances(doc));
            Assert.Equal(new[] { "Other", "Lamp", "Root", "Lamp" }, level.Entities.Select(e => e.Name));

            // 保存 → 再読み込みで貼った配置が戻る。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            var reopenedPrefabs = new PrefabLevelExtension(source, factory);
            _ = new EntityDocument(loaded, new UndoRedoHistory(), new[] { reopenedPrefabs });
            Entity reopened = loaded.Entities.Single(e => e.DerivedFrom is PrefabLink);
            Assert.Equal(new[] { "Switch", "Door" }, reopened.Children.Select(e => e.Name));
            Assert.Single(reopened.Components, c => c.DerivedFrom == null); // 追加コンポーネントも保存される
        }

        [Fact]
        public void CopyPaste_IntoAnotherLevel_ClearsOutsideRefs_KeepsInsideRefs()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            source.Add(new AssetId(1, 0), MakeTemplate(factory));
            (EntityDocument doc, _, _, _, Entity a, Entity lamp, _) = MakeClipboardScene(registry, factory, source);
            string text = EntityClipboard.Copy(doc, new[] { a, lamp }, factory, out _)!;

            // 別のレベル(拡張も別インスタンス)。既に個体と配置がある = 番号が重なりやすい状態。
            var otherLevel = new LevelAsset { Name = "M" };
            otherLevel.BindSchema(registry);
            var otherPrefabs = new PrefabLevelExtension(source, factory);
            var other = new EntityDocument(otherLevel, new UndoRedoHistory(), new[] { otherPrefabs });
            Entity existing = otherPrefabs.Instantiate(other, new AssetId(1, 0), EntityId.None, 0)!;
            EntityId plainId = other.AllocateEntityId();
            other.ApplyLocalChange(new CreateEntity(plainId, EntityId.None, 1, "Plain"));
            HashSet<ulong> idsBefore = AllIds(otherLevel.Entities).ToHashSet();

            EntityDuplication.Result result = EntityClipboard.Paste(other, text, EntityId.None, otherLevel.Entities.Count, factory)!;
            Assert.Equal(2, result.Duplicates.Count);
            Entity pastedA = result.Duplicates[0];
            Entity pastedLamp = result.Duplicates[1];
            Assert.DoesNotContain(pastedLamp.Id.Value, idsBefore);
            Assert.Equal(2, otherPrefabs.Instances(other).Count);
            Assert.NotEqual(((PrefabLink)existing.DerivedFrom!).InstanceId, ((PrefabLink)pastedA.DerivedFrom!).InstanceId);

            var index = new SceneObjectIndex(other);
            ComponentInstance lampComponent = pastedLamp.Components.Single();
            // 集合の中 → 貼った側の Door(既存の配置の Door ではない)。
            Assert.Same(pastedA.Children[1].Components.Single(), index.Resolve(SceneObjectRef.Parse(RefOf(lampComponent, "_door"))).Component);
            // 集合の外(元のレベルの Other)→ 相手が居ないので空。
            Assert.Equal(string.Empty, RefOf(lampComponent, "_anchor"));
            Assert.Empty(index.DuplicateKeys);
        }

        [Fact]
        public void CopyPaste_OnlyTheSecondPlacement_KeepsTemplateInternalRefsInside()
        {
            // InstanceId 2 の配置だけをコピー: 一時ドキュメントでは別の番号になり、テンプレート由来の内部参照
            // (Switch._door = "#30" / _anchor = "3")は実体化で写し先の番号になる。それを集合の外と取り違えない。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            source.Add(new AssetId(1, 0), MakeTemplate(factory));
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { prefabs });
            _ = prefabs.Instantiate(doc, new AssetId(1, 0), EntityId.None, 0)!;
            Entity second = prefabs.Instantiate(doc, new AssetId(1, 0), EntityId.None, 1)!;
            Assert.Equal(2UL, ((PrefabLink)second.DerivedFrom!).InstanceId);
            string text = EntityClipboard.Copy(doc, new[] { second }, factory, out _)!;

            void AssertPointsInside(EntityDocument target, Entity pasted)
            {
                var index = new SceneObjectIndex(target);
                ComponentInstance pastedSwitch = pasted.Children[0].Components.Single();
                Assert.Same(pasted.Children[1].Components.Single(), index.Resolve(SceneObjectRef.Parse(RefOf(pastedSwitch, "_door"))).Component);
                Assert.Same(pasted.Children[1], index.Resolve(SceneObjectRef.Parse(RefOf(pastedSwitch, "_anchor"))).Entity);
            }

            Entity pastedHere = Assert.Single(EntityClipboard.Paste(doc, text, EntityId.None, 2, factory)!.Duplicates);
            AssertPointsInside(doc, pastedHere);

            var otherLevel = new LevelAsset { Name = "M" };
            otherLevel.BindSchema(registry);
            var other = new EntityDocument(otherLevel, new UndoRedoHistory(), new[] { new PrefabLevelExtension(source, factory) });
            Entity pastedThere = Assert.Single(EntityClipboard.Paste(other, text, EntityId.None, 0, factory)!.Duplicates);
            AssertPointsInside(other, pastedThere);
        }

        [Fact]
        public void CopyPaste_ElementAndWholeArrayOverrides_AreRewrittenOnce()
        {
            // _others[0] を内部の個体へ変えた後に要素を足す → 上書きは "_others[0]" と "_others" の両方が残る。
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            source.Add(new AssetId(1, 0), MakeTemplate(factory));
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var prefabs = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { prefabs });
            _ = prefabs.Instantiate(doc, new AssetId(1, 0), EntityId.None, 0)!;
            Entity second = prefabs.Instantiate(doc, new AssetId(1, 0), EntityId.None, 1)!;
            Entity switchEntity = second.Children[0];
            ComponentInstance switchComponent = switchEntity.Components.Single();

            var elementEdit = (StructValue)switchComponent.Values.Clone();
            ((ArrayValue)elementEdit.Fields["_others"]).Items[0] = new ScalarValue(SceneObjectIdentity.Of(second.Children[1]).ToString());
            doc.ApplyLocalChange(new SetComponentValuesChange(switchEntity.Id, switchComponent, elementEdit));
            var grow = (StructValue)switchComponent.Values.Clone();
            ((ArrayValue)grow.Fields["_others"]).Items.Add(new ScalarValue(string.Empty));
            doc.ApplyLocalChange(new SetComponentValuesChange(switchEntity.Id, switchComponent, grow));
            var link = (PrefabLink)switchComponent.DerivedFrom!;
            Assert.True(prefabs.IsOverridden(doc, link, "_others[0]"));

            string text = EntityClipboard.Copy(doc, new[] { second }, factory, out _)!;
            var otherLevel = new LevelAsset { Name = "M" };
            otherLevel.BindSchema(registry);
            var other = new EntityDocument(otherLevel, new UndoRedoHistory(), new[] { new PrefabLevelExtension(source, factory) });
            Entity pasted = Assert.Single(EntityClipboard.Paste(other, text, EntityId.None, 0, factory)!.Duplicates);

            var others = (ArrayValue)pasted.Children[0].Components.Single().Values.Field("_others")!;
            Assert.Equal(3, others.Items.Count);
            Assert.Same(pasted.Children[1], new SceneObjectIndex(other).Resolve(SceneObjectRef.Parse(((ScalarValue)others.Items[0]).AsString())).Entity);
        }

        [Fact]
        public void Paste_ReportsPlacementsWhosePrefabIsGone()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var source = new FakeSource();
            source.Add(new AssetId(1, 0), MakeTemplate(factory));
            (EntityDocument doc, _, LevelAsset level, _, Entity a, Entity lamp, _) = MakeClipboardScene(registry, factory, source);
            string text = EntityClipboard.Copy(doc, new[] { a, lamp }, factory, out _)!;

            source.Remove(new AssetId(1, 0)); // コピーの後で Prefab が消えた
            EntityDuplication.Result result = EntityClipboard.Paste(doc, text, EntityId.None, level.Entities.Count, factory)!;
            Entity pasted = Assert.Single(result.Duplicates); // 直置きの Lamp だけ貼れる
            Assert.Equal("Lamp", pasted.Name);
            Assert.Equal(1, result.SkippedDerived);          // 欠けた配置を数える(黙って欠けさせない)
        }

        [Fact]
        public void Paste_RejectsForeignOrBrokenText()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(registry);
            var doc = new EntityDocument(level, new UndoRedoHistory());
            Assert.False(EntityClipboard.IsPayload("hello"));
            Assert.Null(EntityClipboard.Paste(doc, "hello", EntityId.None, 0, factory));
            Assert.Null(EntityClipboard.Paste(doc, EntityClipboard.Header + "\nasset:x\n1\n!!!notbase64", EntityId.None, 0, factory));
            Assert.Null(EntityClipboard.Paste(doc, EntityClipboard.Header + "\nasset:x\n1\nAAAA", EntityId.None, 0, factory));
            Assert.Null(EntityClipboard.Paste(doc, EntityClipboard.Header + "\nasset:x\nAAAA", EntityId.None, 0, factory)); // 行が足りない
            Assert.Empty(level.Entities);
        }

        // ===== フォルダ v2: Prefab の配置の中身(Docs/Design/OutlinerFolders.md §2)=====

        [Fact]
        public void PlacementContents_Folders_SurviveSave_AndTemplateUpdatesReachUnchangedItems()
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
            Entity root = prefabs.Instantiate(doc, prefabId, EntityId.None, 0)!;
            Entity door = root.Children[1];

            // 配置の中身を整理: Door を Root の "Parts" へ、Root に空フォルダ "Empty"、インスタンス側で追加した個体も "Parts" へ。
            doc.ApplyLocalChange(new SetEntityFolder(door.Id, "Parts"));
            doc.ApplyLocalChange(new AddEntityFolder(root.Id, "Empty"));
            EntityId addedId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(addedId, root.Id, 2, "Added"));
            doc.ApplyLocalChange(new SetEntityFolder(addedId, "Parts"));

            // 保存 → 読み込み: 派生個体の所属(項目ごとの上書き)・空フォルダ・追加個体の所属が戻る。
            doc.Session.PrepareForSave();
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(level);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            LevelPersistence.Hydrate(loaded, factory);
            var reopenedPrefabs = new PrefabLevelExtension(source, factory);
            var reopened = new EntityDocument(loaded, new UndoRedoHistory(), new[] { reopenedPrefabs });
            Entity reopenedRoot = Assert.Single(loaded.Entities);
            Assert.Equal("Parts", reopenedRoot.Children.Single(e => e.Name == "Door").FolderPath);
            Assert.Equal("Parts", reopenedRoot.Children.Single(e => e.Name == "Added").FolderPath);
            Assert.Equal(string.Empty, reopenedRoot.Children.Single(e => e.Name == "Switch").FolderPath);
            Assert.Equal(new[] { "Empty" }, reopenedRoot.ChildFolders);

            // テンプレート側で Switch と Door をフォルダへ入れて保存 → 伝播: 変えていない Switch には届き、上書きした Door は保つ。
            PrefabAsset updated = MakeTemplate(factory);
            updated.Entities[0].Children[0].FolderPath = "Controls";
            updated.Entities[0].Children[1].FolderPath = "Openings";
            source.Add(prefabId, updated);
            reopenedPrefabs.Propagate(reopened, prefabId);
            Assert.Equal("Controls", reopenedRoot.Children.Single(e => e.Name == "Switch").FolderPath);
            Assert.Equal("Parts", reopenedRoot.Children.Single(e => e.Name == "Door").FolderPath);
            Assert.Equal(new[] { "Empty" }, reopenedRoot.ChildFolders);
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
                .Select(c => ReadObjectRef(FieldsOf(c), "_door").Component).ToArray();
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
