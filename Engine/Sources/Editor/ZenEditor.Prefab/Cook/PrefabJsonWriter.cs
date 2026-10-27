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
    /// ネイティブの cook host が検証して cooked エンティティ列('ZPFB' v5)を書く。
    ///
    /// <para>
    /// コンポーネントの値は **ZTFS v2 名前キー document**(<see cref="StructValueTaggedCodec"/>。SceneSync の
    /// AttachComponent・スクリプトの値と同じエンコーダ)を hex で載せる。cook host はそれを解釈し直さずに cooked へ書き、
    /// ランタイムは SceneSync と同じ読み口(C++ <c>ReadComponentValues</c>)で読む = PIE とスタンドアロンで値の形式・読み口が
    /// 1 つ(Docs/Design/PlayPathUnificationPlan.md D1)。v4 までは名前駆動の JSON → C++ reflection → タグ付きバイナリで、
    /// 読み口が 2 本あった(片方だけ String を捨てていた #54)。
    /// </para>
    ///
    /// <code>
    /// {
    ///   "dependencies": [ { "low": 123, "high": 456 } ],   // 参照アセット(mesh/material)。Imports にも入る
    ///   "entities": [
    ///     { "id": 1, "parent": 0, "index": 0, "name": "Root",
    ///       "components": [ { "type": "TransformComponent", "id": 1, "fields": "5A544653..." } ] }
    ///   ]
    /// }
    /// </code>
    /// <para>
    /// オブジェクト参照(Entity / コンポーネント)は、エディタの identity(<see cref="SceneObjectRef"/>)を
    /// **cooked local id** へ変換して wire ObjectRef(16B = entity + component)で書く。Entity の id は上の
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

        /// <summary>
        /// cooked エンティティ列('ZPFB')の版(C++ <c>kCookedEntitiesVersion</c> と一致)。中間 JSON の形(値 = ZTFS v2)は
        /// C# 側で決まり cook ツールのソース閉包に入らないので、cook キャッシュの鍵へ明示的に入れる(形が変われば旧 cooked を使わない)。
        /// </summary>
        public const int CookedEntitiesVersion = 5;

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
            // 値の中のオブジェクト参照: identity → cooked local id の組(wire ObjectRef)。木の中に居ない参照先は (0, 0) = 参照なし。
            (ulong Entity, ulong Component) ToCookedIds(SceneObjectRef reference)
            {
                if (reference.IsComponent)
                {
                    return ids.Components.TryGetValue(reference.Key, out var found) ? found : (0UL, 0UL);
                }
                return ids.Entities.TryGetValue(reference.Key, out ulong entityId) ? (entityId, 0UL) : (0UL, 0UL);
            }

            var components = new JsonArray();
            foreach (ComponentInstance component in entity.Components)
            {
                // 値は ZTFS v2(SceneSync の AttachComponent と同一エンコーダ)。hex は JSON に安全に載せるためだけの表記。
                // native もスクリプトも同じ document で、native はランタイムの ReadComponentValues が、スクリプトは managed が読む。
                byte[] fields = StructValueTaggedCodec.Encode(component.Type, component.Values, registry, ToCookedIds);
                if (IsScriptComponentType(component.Type))
                {
                    // スクリプト: アンカー(ScriptComponent)+ managed 型名 + 不透明な blob(cook host も C++ もスクリプトの型を知らない。
                    // 値の中の参照は spawn のときに実行時ハンドルへ書き換えてから managed へ渡す)。
                    components.Add(new JsonObject
                    {
                        ["type"] = ScriptComponentTypeName,
                        ["id"] = JsonValue.Create(ids.ComponentIds[component]),
                        ["script"] = component.Type.Name,
                        ["fields"] = Convert.ToHexString(fields),
                    });
                    continue;
                }
                components.Add(new JsonObject
                {
                    ["type"] = component.Type.Name,
                    ["id"] = JsonValue.Create(ids.ComponentIds[component]), // cooked local なコンポーネント id(参照の解決キー)
                    ["fields"] = Convert.ToHexString(fields),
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
