using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.WorldPartition.Scene
{
    /// <summary>
    /// メッシュ系コンポーネントの <c>_mesh</c> 参照から <see cref="StaticMeshAsset.Summary"/> の bounds を引く。
    /// 資産は id ごとに 1 回だけ非同期ロードして結果(無い場合も)をキャッシュし、揃ったら <see cref="Changed"/>。
    /// </summary>
    public sealed class MeshFootprintProvider : IEntityFootprintProvider
    {
        private const string MeshField = "_mesh";

        private readonly IAssetManager _assets;
        private readonly Dictionary<AssetId, (Vector3 Min, Vector3 Max)?> _cache = new();
        private readonly HashSet<AssetId> _pending = new();

        public MeshFootprintProvider(IAssetManager assets) => _assets = assets;

        public event Action? Changed;

        public bool TryGetLocalBounds(Entity entity, out Vector3 min, out Vector3 max)
        {
            min = default;
            max = default;
            foreach (ComponentInstance component in entity.Components)
            {
                if (component.Values.Field(MeshField) is not ScalarValue scalar
                    || !AssetId.TryParse(scalar.AsString(), out AssetId meshId) || !meshId.IsValid)
                {
                    continue;
                }
                if (_cache.TryGetValue(meshId, out (Vector3 Min, Vector3 Max)? bounds))
                {
                    if (bounds is { } b)
                    {
                        min = b.Min;
                        max = b.Max;
                        return true;
                    }
                    continue; // 解決不能(StaticMesh でない等)は次のコンポーネントへ
                }
                if (_pending.Add(meshId))
                {
                    _ = ResolveAsync(meshId);
                }
            }
            return false;
        }

        private async Task ResolveAsync(AssetId meshId)
        {
            (Vector3, Vector3)? result = null;
            try
            {
                AssetHandle<StaticMeshAsset> handle = await _assets.LoadAssetAsync<StaticMeshAsset>(meshId);
                if (_assets.TryGet(handle, out StaticMeshAsset mesh) && !mesh.Summary.IsEmpty)
                {
                    MeshSummary s = mesh.Summary;
                    result = (new Vector3(s.BoundsMinX, s.BoundsMinY, s.BoundsMinZ),
                              new Vector3(s.BoundsMaxX, s.BoundsMaxY, s.BoundsMaxZ));
                }
            }
            catch (Exception)
            {
                // 壊れた/型違いの参照は「footprint 無し」として点で描く(地図を止めない)。
            }
            _pending.Remove(meshId);
            _cache[meshId] = result;
            if (result != null)
            {
                Changed?.Invoke();
            }
        }
    }
}
