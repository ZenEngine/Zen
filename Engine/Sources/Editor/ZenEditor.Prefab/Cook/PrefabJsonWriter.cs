using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>
    /// cook の**中間形式**(JSON)。C# がネストと上書きを解決してフラット化したエンティティ列を書き、
    /// ネイティブの cook host が reflection で読んでランタイム形式(タグ付きバイナリ)へ変換する。
    ///
    /// <para>
    /// なぜ C# が直接 cooked を書かないか: cooked は **C++ のタグ付きバイナリ**(fieldId = 名前の FNV-1a・
    /// kind・size)で、その意味論の真実は C++ の TypeInfo ただ 1 つ。C# の <c>TaggedBinarySerializer</c> は
    /// 別形式(ZTBS = エディタ同期用)なので、C# で書くと**二つ目の真実**になる。UI レイアウトと同じ規則。
    /// </para>
    ///
    /// <code>
    /// {
    ///   "dependencies": [ { "low": 123, "high": 456 } ],   // 参照アセット(mesh/material)。Imports にも入る
    ///   "entities": [
    ///     { "id": 1, "parent": 0, "index": 0, "name": "Root",
    ///       "components": [ { "type": "TransformComponent", "id": 1, "properties": { "_translation": { "_x": 1.0 } } } ] }
    ///   ]
    /// }
    /// </code>
    /// <para>
    /// プロパティは **名前駆動**(C++ の <c>ReadReflected</c> が読む形)。アセット参照は
    /// <c>{ "low": u64, "high": u64 }</c>(C++ に Guid の文字列 parse が無いため。SceneSync の wire と同形)。
    /// </para>
    /// <para>
    /// オブジェクト参照(Entity / コンポーネント)は、エディタの identity(<see cref="SceneObjectRef"/>)を
    /// **cooked local id** へ変換して <c>{ "entity": u64, "component": u64 }</c> で書く。Entity の id は上の
    /// <c>"id"</c>、コンポーネントの id はコンポーネントの <c>"id"</c>(cooked 単位の中で一意)。ランタイムは spawn の
    /// ときにこの id をハンドルへ変換する。フラット化した木の中に居ない参照先は 0(参照なし)になる。
    /// </para>
    /// </summary>
    public static class PrefabJsonWriter
    {
        /// <summary>
        /// C# スクリプトのコンポーネント型か(scripts.schema.json のオーバーレイ由来)。名前空間付き("Game.Rotator")で
        /// 見分ける ── ネイティブの TypeInfo 名にドットは無い。cook host(C++ reflection)では実体を組めないので、
        /// cooked には <see cref="ScriptComponentTypeName"/>(データアンカー)+ 型名 + ZTFS v2 blob として入れる
        /// (SceneSync の AttachComponent と同じ運び方。復号・適用は managed 側)。
        /// </summary>
        public static bool IsScriptComponentType(ZnClass type) => type.Name.Contains('.');

        /// <summary>スクリプトのアンカーとなるネイティブ型名(C++ <c>ScriptComponent</c>)。cook host / PrefabInstantiator と一致させる。</summary>
        public const string ScriptComponentTypeName = "ScriptComponent";

        public static string Write(
            IReadOnlyList<Entity> roots, IReadOnlyList<AssetId> dependencies, TypeRegistry registry)
        {
            var dependencyArray = new JsonArray();
            foreach (AssetId dependency in dependencies)
            {
                dependencyArray.Add(new JsonObject
                {
                    ["low"] = JsonValue.Create(dependency.Low),
                    ["high"] = JsonValue.Create(dependency.High),
                });
            }

            var entities = new JsonArray();
            ulong next = 1;

            // 先に全個体へ cooked local id を振り、identity → id の表を作る(参照先が後ろに並んでいても引ける)。
            var ids = new CookedIds();
            {
                ulong nextEntity = 1;
                ulong nextComponent = 1;
                void Assign(Entity entity)
                {
                    ulong entityId = nextEntity++;
                    string path = IdentityPath(entity);
                    ids.Entities[path] = entityId;
                    foreach (ComponentInstance component in entity.Components)
                    {
                        ulong componentId = nextComponent++;
                        ids.ComponentIds[component] = componentId;
                        // キー = 定義元のスコープ + id(所有 Entity は含まない)。重複は壊れたデータ = 最初の 1 個を残す。
                        ids.Components.TryAdd(SceneObjectIdentity.ComponentKey(component), (entityId, componentId));
                    }
                    foreach (Entity child in entity.Children)
                    {
                        Assign(child);
                    }
                }
                foreach (Entity topLevel in roots)
                {
                    Assign(topLevel); // Walk と同じ順(親 → 子)= 同じ id になる
                }
            }

            void Walk(Entity entity, ulong parent, int index)
            {
                ulong id = next++;
                entities.Add(WriteEntity(entity, id, parent, index, registry, ids));
                for (int i = 0; i < entity.Children.Count; i++)
                {
                    Walk(entity.Children[i], id, i);
                }
            }

            for (int i = 0; i < roots.Count; i++)
            {
                Walk(roots[i], 0, i); // 親 → 子の順(実体化側は親が先に居ることを前提にできる)
            }

            var root = new JsonObject
            {
                ["dependencies"] = dependencyArray,
                ["entities"] = entities,
            };
            return root.ToJsonString(new JsonSerializerOptions { WriteIndented = true });
        }

        /// <summary>identity → cooked local id の表(1 回の Write の間だけ)。</summary>
        private sealed class CookedIds
        {
            public Dictionary<string, ulong> Entities { get; } = new(StringComparer.Ordinal);
            public Dictionary<string, (ulong Entity, ulong Component)> Components { get; } = new(StringComparer.Ordinal);
            public Dictionary<ComponentInstance, ulong> ComponentIds { get; } = new(ReferenceEqualityComparer.Instance);
        }

        // identity の計算は Core の SceneObjectIdentity(エディタのピッカー / Missing 表示と同じ真実)。
        private static string IdentityPath(Entity entity) => SceneObjectIdentity.EntityPath(entity);


        private static JsonObject WriteEntity(
            Entity entity, ulong id, ulong parent, int index, TypeRegistry registry, CookedIds ids)
        {
            var components = new JsonArray();
            foreach (ComponentInstance component in entity.Components)
            {
                if (IsScriptComponentType(component.Type))
                {
                    // スクリプト: 値は managed 側が読む ZTFS v2(SceneSync の AttachComponent と同一エンコーダ)を
                    // 不透明な blob として運ぶ(cook host は中身を解釈しない)。hex は JSON に安全に載せるためだけの表記。
                    // 値の中のオブジェクト参照は identity → cooked local id の組で入れる(wire ObjectRef)。ランタイムは spawn の
                    // ときに実行時ハンドルへ書き換えてから managed へ渡す(cook host も C++ もスクリプトの型を知らない)。
                    byte[] fields = StructValueTaggedCodec.Encode(component.Type, component.Values, registry, reference =>
                    {
                        if (reference.IsComponent)
                        {
                            return ids.Components.TryGetValue(reference.Key, out var found)
                                ? found
                                : (0UL, 0UL);
                        }
                        return ids.Entities.TryGetValue(reference.Key, out ulong entityId) ? (entityId, 0UL) : (0UL, 0UL);
                    });
                    components.Add(new JsonObject
                    {
                        ["type"] = ScriptComponentTypeName,
                        ["id"] = JsonValue.Create(ids.ComponentIds[component]),
                        ["script"] = component.Type.Name,
                        ["fields"] = Convert.ToHexString(fields),
                    });
                    continue;
                }
                var properties = new JsonObject();
                foreach (Property field in registry.GetAllFields(component.Type))
                {
                    if (component.Values.Field(field.Name) is { } value)
                    {
                        properties[field.Name] = ToNode(value, field.Type, registry, ids);
                    }
                }
                components.Add(new JsonObject
                {
                    ["type"] = component.Type.Name,
                    ["id"] = JsonValue.Create(ids.ComponentIds[component]), // cooked local なコンポーネント id(参照の解決キー)
                    ["properties"] = properties,
                });
            }

            return new JsonObject
            {
                ["id"] = JsonValue.Create(id),
                ["parent"] = JsonValue.Create(parent),
                ["index"] = JsonValue.Create(index),
                ["name"] = entity.Name,
                ["visible"] = entity.Visible, // 永続の可視フラグ(cooked v2。省略時 true は cook host 側の既定)
                ["components"] = components,
            };
        }

        /// <summary>値 → JSON。アセット参照だけは C++ が読める <c>{low, high}</c> へ落とす。</summary>
        private static JsonNode? ToNode(PropertyValue value, ZnTypeRef type, TypeRegistry registry, CookedIds ids)
        {
            if (type.IsObjectRef)
            {
                // エディタの identity → cooked local id。木の中に居ない(Missing / 別の cooked 単位)は 0 = 参照なし。
                ulong entityId = 0;
                ulong componentId = 0;
                if (value is ScalarValue refScalar
                    && SceneObjectRef.TryParse(refScalar.AsString(), out SceneObjectRef reference) && reference.IsValid)
                {
                    if (type.ObjectRef == ObjectRefKind.Entity)
                    {
                        if (!reference.IsComponent)
                        {
                            ids.Entities.TryGetValue(reference.Key, out entityId);
                        }
                    }
                    else if (reference.IsComponent && ids.Components.TryGetValue(reference.Key, out var found))
                    {
                        (entityId, componentId) = found;
                    }
                }
                var node = new JsonObject { ["entity"] = JsonValue.Create(entityId) };
                if (type.ObjectRef == ObjectRefKind.Component)
                {
                    node["component"] = JsonValue.Create(componentId);
                }
                return node;
            }
            if (type.IsResourceRef)
            {
                // エディタ内の表現は Guid 文字列。C++ には Guid の文字列 parse が無いので {low, high} にする。
                AssetId id = value is ScalarValue scalar && AssetId.TryParse(scalar.AsString(), out AssetId parsed)
                    ? parsed
                    : default;
                return new JsonObject
                {
                    ["low"] = JsonValue.Create(id.Low),
                    ["high"] = JsonValue.Create(id.High),
                };
            }

            switch (type.Kind)
            {
                case TypeKind.Struct when registry.Resolve(type) is ZnStruct st && value is StructValue sv:
                {
                    var node = new JsonObject();
                    foreach (Property field in st.Fields)
                    {
                        if (sv.Field(field.Name) is { } child)
                        {
                            node[field.Name] = ToNode(child, field.Type, registry, ids);
                        }
                    }
                    return node;
                }

                case TypeKind.Array or TypeKind.Set when type.Element is { } element && value is ArrayValue av:
                {
                    var node = new JsonArray();
                    foreach (PropertyValue item in av.Items)
                    {
                        node.Add(ToNode(item, element, registry, ids));
                    }
                    return node;
                }

                case TypeKind.Int when type.IntegerType == IntegerType.UInt64 && value is ScalarValue { Boxed: long signed } && signed < 0:
                    // 整数は幅に依らず long で持つ(ZnTypeRef)ので、2^63 以上の uint64(例: 衝突応答の既定 0xAAAA…)は負になっている。
                    // C++ の JsonReader::ReadUInt64 は負の数を受け付けないので、符号を戻して書く。
                    return JsonValue.Create(unchecked((ulong)signed));

                default:
                    // スカラ/enum は既存のコーデックがそのまま使える(数値・真偽・文字列)。
                    return JsonNode.Parse(PropertyValueJson.Export(value));
            }
        }

        /// <summary>コンポーネントのアセット参照(配列も辿る)を集める。Imports と cook 依存の宣言に使う。</summary>
        public static IReadOnlyList<AssetId> CollectAssetReferences(
            IReadOnlyList<Entity> roots, TypeRegistry registry) =>
            CollectAssetReferenceUsages(roots, registry).Keys.ToList();

        /// <summary>
        /// コンポーネントのアセット参照(配列も辿る)と、その使われ方(参照したフィールドの宣言。例 ZNPROPERTY(FullMipResidency)
        /// → <see cref="AssetRefUsage.FullMipResidency"/>)を集める。同じ参照が複数のフィールドから来れば使われ方は OR。
        /// 順序は最初に見つけた順(ImportMap の決定性)。
        /// </summary>
        public static IReadOnlyDictionary<AssetId, AssetRefUsage> CollectAssetReferenceUsages(
            IReadOnlyList<Entity> roots, TypeRegistry registry)
        {
            var found = new Dictionary<AssetId, AssetRefUsage>();
            var order = new List<AssetId>();

            void Collect(PropertyValue? value, ZnTypeRef type, AssetRefUsage usage)
            {
                if (value == null)
                {
                    return;
                }
                if (type.IsResourceRef)
                {
                    if (value is ScalarValue scalar
                        && AssetId.TryParse(scalar.AsString(), out AssetId id) && id.IsValid)
                    {
                        if (found.TryGetValue(id, out AssetRefUsage existing))
                        {
                            found[id] = existing | usage;
                        }
                        else
                        {
                            found.Add(id, usage);
                            order.Add(id);
                        }
                    }
                    return;
                }
                switch (type.Kind)
                {
                    case TypeKind.Struct when registry.Resolve(type) is ZnStruct st && value is StructValue sv:
                        foreach (Property field in st.Fields)
                        {
                            Collect(sv.Field(field.Name), field.Type, UsageOf(field));
                        }
                        break;

                    case TypeKind.Array or TypeKind.Set when type.Element is { } element && value is ArrayValue av:
                        foreach (PropertyValue item in av.Items)
                        {
                            Collect(item, element, usage); // 配列の要素はフィールドの宣言を継ぐ
                        }
                        break;
                }
            }

            void Walk(Entity entity)
            {
                foreach (ComponentInstance component in entity.Components)
                {
                    foreach (Property field in registry.GetAllFields(component.Type))
                    {
                        Collect(component.Values.Field(field.Name), field.Type, UsageOf(field));
                    }
                }
                foreach (Entity child in entity.Children)
                {
                    Walk(child);
                }
            }

            foreach (Entity root in roots)
            {
                Walk(root);
            }
            var ordered = new Dictionary<AssetId, AssetRefUsage>(order.Count);
            foreach (AssetId id in order)
            {
                ordered.Add(id, found[id]);
            }
            return ordered;
        }

        /// <summary>フィールドの宣言から参照の使われ方を決める。</summary>
        private static AssetRefUsage UsageOf(Property field) =>
            (field.Flags & PropertyFlags.FullMipResidency) != 0 ? AssetRefUsage.FullMipResidency : AssetRefUsage.None;
    }
}
