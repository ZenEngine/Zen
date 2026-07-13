using System.Collections.Generic;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// エンティティのテンプレート資産。中身は**レベルと同じエンティティツリー**(<see cref="EntityAsset"/>)で、
    /// 単一ルートを想定する。配置済みインスタンスは、このツリーを実体化した**派生エンティティ**として現れ、
    /// レベルには「参照 + 疎な上書き」しか保存されない(マージ結果を焼くと更新が伝播できなくなる)。
    ///
    /// <para>
    /// ネスト(Prefab の中の Prefab)も専用フィールドを持たず、**レベルと同じ拡張ブロブ**
    /// (<see cref="EntityAsset.Extensions"/> / Kind = "prefab")に載る。経路を 2 本にしないため。
    /// </para>
    ///
    /// <para>型 ID はランタイムの <c>ResPrefab::kTypeId</c>('PRFB')と一致させること。</para>
    /// </summary>
    [AssetType(0x50524642u)] // 'PRFB'
    public sealed class PrefabAsset : EntityAsset
    {
    }

    /// <summary>"New > Prefab"。ルート 1 個(既定コンポーネント付き)の空テンプレートを作る。</summary>
    public sealed class PrefabFactory : IAssetFactory
    {
        private readonly EntityFactory? _entities;

        /// <param name="entities">スキーマ(null 可。無ければコンポーネント無しのルートだけを作る)。</param>
        public PrefabFactory(EntityFactory? entities = null) => _entities = entities;

        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options)
        {
            var asset = new PrefabAsset { Name = "Prefab" };
            if (_entities == null)
            {
                // スキーマが無いと Capture できない(Persisted getter が pending を返す)ので DTO を直に置く。
                asset.Persisted = new List<EntityRecord>
                {
                    new EntityRecord { Id = 1, Name = "Root" },
                };
                return asset;
            }

            asset.BindSchema(_entities.Registry); // 以後 Persisted getter が実体から Capture する
            var root = new Entity("Root") { Id = new EntityId(1) };
            if (_entities.CreateDefaultComponent() is { } component)
            {
                component.Id = new ComponentId(1);
                root.AddComponent(component);
            }
            asset.Entities.Add(root);
            return asset;
        }
    }
}
