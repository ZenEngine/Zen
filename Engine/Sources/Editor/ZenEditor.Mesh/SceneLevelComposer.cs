using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Mesh
{
    /// <summary>作成リストの 1 件(親 → 子の順。<see cref="Entity"/> は子を持たない)。</summary>
    public sealed record ComposedEntity(Entity Entity, EntityId Parent, int Index);

    /// <summary>エンティティ / コンポーネントの id の採番元(エディタ = EntityDocument、取り込み操作 = 新しいアセット内の連番)。</summary>
    public interface IEntityIdSource
    {
        EntityId NextEntityId();

        ComponentId NextComponentId();
    }

    /// <summary>新しいアセットの中だけで使う連番(1 から)。</summary>
    public sealed class SequentialEntityIdSource : IEntityIdSource
    {
        private ulong _nextEntity;
        private ulong _nextComponent;

        public EntityId NextEntityId() => new(++_nextEntity);

        public ComponentId NextComponentId() => new(++_nextComponent);
    }

    /// <summary>
    /// シーンマニフェスト(scene.json)からレベルのエンティティを組み立てる純関数(エディタの Import Into Level と
    /// 取り込み操作 <c>level.import-scene</c> の共有。Docs/Design/GltfFeatureTests.md §4)。
    /// 戻り値は**親 → 子の順の作成リスト**: SceneSync は Created 1 件につき対象 1 体だけを Spawn するので、エディタは
    /// 1 件ずつ CreateEntity として適用する。取り込み操作は <see cref="BuildTree"/> で木にしてレベルへ入れる。
    /// </summary>
    public static class SceneLevelComposer
    {
        /// <summary>
        /// シーンのエンティティ(ルート = シーン名の Transform、ノードごとに Transform + StaticMesh(+ MeshCollider)/
        /// Skinned + Animation、ライト)。<paramref name="strict"/> = true はコンポーネントを作れないノードで例外
        /// (欠けたステージを黙って作らない)、false は飛ばして <paramref name="warnings"/> に残す(エディタの従来挙動)。
        /// 大きさの調整は取り込み(単位変換)で行う = ルートは単位変換なしの Transform。
        /// </summary>
        public static List<ComposedEntity> ComposeScene(
            FbxSceneManifest manifest, string rootName, IReadOnlyDictionary<string, AssetId> meshIds,
            EntityFactory factory, IEntityIdSource ids, bool strict, List<string> warnings)
        {
            var list = new List<ComposedEntity>();
            var root = new Entity { Id = ids.NextEntityId(), Name = rootName, TypeLabel = "TransformComponent" };
            ComponentInstance rootTransform = Create(factory, "TransformComponent", ids, strict, warnings, rootName)
                ?? throw new InvalidOperationException("TransformComponent のスキーマがありません。");
            root.AddComponent(rootTransform);
            list.Add(new ComposedEntity(root, EntityId.None, -1));

            int childIndex = 0;
            foreach (FbxSceneNode node in manifest.Nodes)
            {
                if (node.Geometry == null)
                {
                    continue;
                }
                if (!meshIds.TryGetValue(node.Geometry.File, out AssetId meshId))
                {
                    Fail(strict, warnings, $"node '{node.Name}': メッシュ {node.Geometry.File} が取り込まれていない");
                    continue;
                }

                // skinned ノードは SkinnedMeshComponent + AnimationComponent(既定クリップの入口。
                // クリップ未設定の間はバインドポーズ相当で描画される)。
                string meshTypeName = node.Skinned ? "SkinnedMeshComponent" : "StaticMeshComponent";
                ComponentInstance? transform = Create(factory, "TransformComponent", ids, strict, warnings, node.Name);
                ComponentInstance? meshComponent = Create(factory, meshTypeName, ids, strict, warnings, node.Name);
                if (transform is null || meshComponent is null)
                {
                    continue; // 非 strict: スキーマ未整備(SchemaDump 未生成)= 何もできない
                }
                transform.Values.Fields["_translation"] = Vec3(node.Translation, 0f);
                transform.Values.Fields["_rotation"] = Quat(node.Rotation);
                transform.Values.Fields["_scale"] = Vec3(node.Scale, 1f);

                // マテリアルは entity へ焼かない: slot 対応はメッシュヘッダ(RegistryMeta.MaterialSlots)が
                // 真実で、ランタイムはメッシュ既定として自動で貼る。_overrideMaterials は「この entity だけ
                // 別マテリアル」の差分専用に空けておく(レベル→マテリアルの直接参照も作らない)。
                meshComponent.Values.Fields["_mesh"] = new ScalarValue(meshId.ToString());

                var entity = new Entity { Id = ids.NextEntityId(), Name = node.Name, TypeLabel = meshTypeName };
                entity.AddComponent(transform);
                entity.AddComponent(meshComponent);
                // 当たり判定は明示の MeshCollider(Collision.md D4/§4-3。StaticMesh のみ)。
                if (!node.Skinned && Create(factory, "MeshColliderComponent", ids, strict, warnings, node.Name) is { } collider)
                {
                    entity.AddComponent(collider);
                }
                if (node.Skinned && Create(factory, "AnimationComponent", ids, strict, warnings, node.Name) is { } animation)
                {
                    entity.AddComponent(animation);
                }
                entity.ActiveComponent = meshComponent;
                list.Add(new ComposedEntity(entity, root.Id, childIndex++));
            }

            // ---- ライト → PointLight/DirectionalLight/SpotLightComponent。 ----
            foreach (FbxSceneLight light in manifest.Lights)
            {
                string lightTypeName = light.Type switch
                {
                    1 => "DirectionalLightComponent",
                    2 => "SpotLightComponent",
                    _ => "PointLightComponent",
                };
                ComponentInstance? transform = Create(factory, "TransformComponent", ids, strict, warnings, light.Name);
                ComponentInstance? lightComponent = Create(factory, lightTypeName, ids, strict, warnings, light.Name);
                if (transform is null || lightComponent is null)
                {
                    continue; // スキーマ未整備なら光源はスキップ(メッシュのみ取り込む)
                }
                transform.Values.Fields["_translation"] = Vec3(light.Translation, 0f);
                transform.Values.Fields["_rotation"] = Quat(light.Rotation);
                transform.Values.Fields["_scale"] = Vec3(Array.Empty<float>(), 1f);

                lightComponent.Values.Fields["_color"] = Color(light.Color);
                // FBX の Intensity(多くは 0〜100 規模)をエンジン値へ緩くマッピング(視認できる範囲へクランプ。編集で微調整可)。
                lightComponent.Values.Fields["_intensity"] = new ScalarValue(Math.Clamp(light.Intensity * 0.02f, 0.5f, 10f));
                if (light.Type != 1) // point / spot は減衰半径を持つ
                {
                    lightComponent.Values.Fields["_attenuationRadius"] =
                        new ScalarValue(light.Radius > 0.01f ? light.Radius : 8f);
                }
                if (light.Type == 2) // spot: コーン角(FBX は全角。エンジンは軸からの半角なので 1/2)
                {
                    float inner = light.InnerAngle > 0.01f ? light.InnerAngle * 0.5f : 15f;
                    float outer = light.OuterAngle > 0.01f ? light.OuterAngle * 0.5f : 25f;
                    if (outer <= inner)
                    {
                        outer = inner + 5f;
                    }
                    lightComponent.Values.Fields["_innerConeAngle"] = new ScalarValue(inner);
                    lightComponent.Values.Fields["_outerConeAngle"] = new ScalarValue(outer);
                }

                var lightEntity = new Entity
                {
                    Id = ids.NextEntityId(),
                    Name = string.IsNullOrEmpty(light.Name) ? lightTypeName : light.Name,
                    TypeLabel = lightTypeName,
                };
                lightEntity.AddComponent(transform);
                lightEntity.AddComponent(lightComponent);
                lightEntity.ActiveComponent = lightComponent;
                list.Add(new ComposedEntity(lightEntity, root.Id, childIndex++));
            }
            return list;
        }

        /// <summary>
        /// 標準の環境(GltfFeatureTests.md §4.1): 太陽(DirectionalLight。前方 +Z 側・右上から 45° で当てる)+ SkyAtmosphere
        /// (空の環境光)。値はここが唯一の置き場。変えたら取り込み操作で全ステージを作り直す。雲・フォグ・海は置かない(決定性)。
        /// </summary>
        public static List<ComposedEntity> StandardEnvironment(EntityFactory factory, IEntityIdSource ids)
        {
            // 進行方向 = 回転 × (0,0,-1)(LightBinder)。pitch -45°(下向き)→ yaw +30°(+X 側から)= 前方右上から当たる。
            const double pitch = -45.0 * Math.PI / 180.0;
            const double yaw = 30.0 * Math.PI / 180.0;
            (double px, double pw) = (Math.Sin(pitch * 0.5), Math.Cos(pitch * 0.5));
            (double yy, double yw) = (Math.Sin(yaw * 0.5), Math.Cos(yaw * 0.5));
            // q = qYaw(Y 軸) × qPitch(X 軸)
            float[] sunRotation =
            {
                (float)(yw * px), (float)(yy * pw), (float)(-yy * px), (float)(yw * pw),
            };

            var list = new List<ComposedEntity>();
            var sun = new Entity { Id = ids.NextEntityId(), Name = "Sun", TypeLabel = "DirectionalLightComponent" };
            ComponentInstance sunTransform = Create(factory, "TransformComponent", ids, strict: true, null, "Sun")!;
            sunTransform.Values.Fields["_rotation"] = Quat(sunRotation);
            ComponentInstance sunLight = Create(factory, "DirectionalLightComponent", ids, strict: true, null, "Sun")!;
            sun.AddComponent(sunTransform);
            sun.AddComponent(sunLight);
            sun.ActiveComponent = sunLight;
            list.Add(new ComposedEntity(sun, EntityId.None, -1));

            var sky = new Entity { Id = ids.NextEntityId(), Name = "SkyAtmosphere", TypeLabel = "SkyAtmosphereComponent" };
            sky.AddComponent(Create(factory, "TransformComponent", ids, strict: true, null, "SkyAtmosphere")!);
            ComponentInstance skyComponent = Create(factory, "SkyAtmosphereComponent", ids, strict: true, null, "SkyAtmosphere")!;
            sky.AddComponent(skyComponent);
            sky.ActiveComponent = skyComponent;
            list.Add(new ComposedEntity(sky, EntityId.None, -1));

            // 空の環境光の強さ(既定 1.0 = 物理値。Docs/Design/SkyLight.md)。古い SchemaDump に型が無ければ省く。
            ComponentInstance? skyLightComponent = Create(factory, "SkyLightComponent", ids, strict: false, null, "SkyLight");
            if (skyLightComponent is not null)
            {
                var skyLight = new Entity { Id = ids.NextEntityId(), Name = "SkyLight", TypeLabel = "SkyLightComponent" };
                skyLight.AddComponent(Create(factory, "TransformComponent", ids, strict: true, null, "SkyLight")!);
                skyLight.AddComponent(skyLightComponent);
                skyLight.ActiveComponent = skyLightComponent;
                list.Add(new ComposedEntity(skyLight, EntityId.None, -1));
            }
            return list;
        }

        /// <summary>作成リストを木にする(親の Children へ子を付け、ルートを返す)。</summary>
        public static List<Entity> BuildTree(IEnumerable<ComposedEntity> composed)
        {
            var roots = new List<Entity>();
            var byId = new Dictionary<EntityId, Entity>();
            foreach (ComposedEntity item in composed)
            {
                byId[item.Entity.Id] = item.Entity;
                if (item.Parent == EntityId.None)
                {
                    roots.Add(item.Entity);
                }
                else if (byId.TryGetValue(item.Parent, out Entity? parent))
                {
                    parent.Children.Add(item.Entity);
                }
                else
                {
                    throw new InvalidOperationException($"作成リストの順序が親 → 子になっていない: {item.Entity.Name}");
                }
            }
            return roots;
        }

        private static ComponentInstance? Create(
            EntityFactory factory, string typeName, IEntityIdSource ids, bool strict, List<string>? warnings, string owner)
        {
            ComponentInstance? component = factory.CreateComponent(typeName);
            if (component is null)
            {
                Fail(strict, warnings, $"'{owner}': コンポーネント {typeName} を作れない(スキーマ未整備)");
                return null;
            }
            component.Id = ids.NextComponentId();
            return component;
        }

        private static void Fail(bool strict, List<string>? warnings, string message)
        {
            if (strict)
            {
                throw new InvalidOperationException(message);
            }
            warnings?.Add(message);
        }

        private static StructValue Vec3(IReadOnlyList<float> values, float fallback)
        {
            var result = new StructValue();
            result.Fields["_x"] = new ScalarValue(values.Count > 0 ? values[0] : fallback);
            result.Fields["_y"] = new ScalarValue(values.Count > 1 ? values[1] : fallback);
            result.Fields["_z"] = new ScalarValue(values.Count > 2 ? values[2] : fallback);
            return result;
        }

        private static StructValue Color(IReadOnlyList<float> rgb)
        {
            var result = new StructValue();
            result.Fields["_r"] = new ScalarValue(rgb.Count > 0 ? rgb[0] : 1f);
            result.Fields["_g"] = new ScalarValue(rgb.Count > 1 ? rgb[1] : 1f);
            result.Fields["_b"] = new ScalarValue(rgb.Count > 2 ? rgb[2] : 1f);
            result.Fields["_a"] = new ScalarValue(1f);
            return result;
        }

        private static StructValue Quat(IReadOnlyList<float> values)
        {
            var result = new StructValue();
            result.Fields["_x"] = new ScalarValue(values.Count > 0 ? values[0] : 0f);
            result.Fields["_y"] = new ScalarValue(values.Count > 1 ? values[1] : 0f);
            result.Fields["_z"] = new ScalarValue(values.Count > 2 ? values[2] : 0f);
            result.Fields["_w"] = new ScalarValue(values.Count > 3 ? values[3] : 1f);
            return result;
        }
    }
}
