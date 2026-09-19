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
    ///       "components": [ { "type": "TransformComponent", "properties": { "_translation": { "_x": 1.0 } } } ] }
    ///   ]
    /// }
    /// </code>
    /// <para>
    /// プロパティは **名前駆動**(C++ の <c>ReadReflected</c> が読む形)。アセット参照は
    /// <c>{ "low": u64, "high": u64 }</c>(C++ に Guid の文字列 parse が無いため。SceneSync の wire と同形)。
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

            void Walk(Entity entity, ulong parent, int index)
            {
                ulong id = next++;
                entities.Add(WriteEntity(entity, id, parent, index, registry));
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

        private static JsonObject WriteEntity(
            Entity entity, ulong id, ulong parent, int index, TypeRegistry registry)
        {
            var components = new JsonArray();
            foreach (ComponentInstance component in entity.Components)
            {
                if (IsScriptComponentType(component.Type))
                {
                    // スクリプト: 値は managed 側が読む ZTFS v2(SceneSync の AttachComponent と同一エンコーダ)を
                    // 不透明な blob として運ぶ(cook host は中身を解釈しない)。hex は JSON に安全に載せるためだけの表記。
                    byte[] fields = StructValueTaggedCodec.Encode(component.Type, component.Values, registry);
                    components.Add(new JsonObject
                    {
                        ["type"] = ScriptComponentTypeName,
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
                        properties[field.Name] = ToNode(value, field.Type, registry);
                    }
                }
                components.Add(new JsonObject
                {
                    ["type"] = component.Type.Name,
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
        private static JsonNode? ToNode(PropertyValue value, ZnTypeRef type, TypeRegistry registry)
        {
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
                            node[field.Name] = ToNode(child, field.Type, registry);
                        }
                    }
                    return node;
                }

                case TypeKind.Array or TypeKind.Set when type.Element is { } element && value is ArrayValue av:
                {
                    var node = new JsonArray();
                    foreach (PropertyValue item in av.Items)
                    {
                        node.Add(ToNode(item, element, registry));
                    }
                    return node;
                }

                default:
                    // スカラ/enum は既存のコーデックがそのまま使える(数値・真偽・文字列)。
                    return JsonNode.Parse(PropertyValueJson.Export(value));
            }
        }

        /// <summary>コンポーネントのアセット参照(配列も辿る)を集める。Imports と cook 依存の宣言に使う。</summary>
        public static IReadOnlyList<AssetId> CollectAssetReferences(
            IReadOnlyList<Entity> roots, TypeRegistry registry)
        {
            var found = new List<AssetId>();

            void Collect(PropertyValue? value, ZnTypeRef type)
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
                        found.Add(id);
                    }
                    return;
                }
                switch (type.Kind)
                {
                    case TypeKind.Struct when registry.Resolve(type) is ZnStruct st && value is StructValue sv:
                        foreach (Property field in st.Fields)
                        {
                            Collect(sv.Field(field.Name), field.Type);
                        }
                        break;

                    case TypeKind.Array or TypeKind.Set when type.Element is { } element && value is ArrayValue av:
                        foreach (PropertyValue item in av.Items)
                        {
                            Collect(item, element);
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
                        Collect(component.Values.Field(field.Name), field.Type);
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
            return found.Distinct().ToList();
        }
    }
}
