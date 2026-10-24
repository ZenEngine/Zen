using System;
using ZenEditor.Core.Assets;
using ZenEditor.Mathematics;

namespace ZenEditor.WorldPartition.Scene
{
    /// <summary>
    /// 配置物のローカル AABB(footprint の元)を引く seam。メッシュ資産の読み込みは非同期なので、
    /// 未取得のときは false を返し、取れた時点で <see cref="Changed"/> を出す(呼び手は再収集する)。
    /// </summary>
    public interface IEntityFootprintProvider
    {
        bool TryGetLocalBounds(Entity entity, out Vector3 min, out Vector3 max);

        /// <summary>非同期に bounds が揃ったとき(UI スレッド)。</summary>
        event Action? Changed;
    }

    /// <summary>bounds を一切返さない(点だけの地図。テスト/ヘッドレス用)。</summary>
    public sealed class NullFootprintProvider : IEntityFootprintProvider
    {
        public static readonly NullFootprintProvider Instance = new();

        public bool TryGetLocalBounds(Entity entity, out Vector3 min, out Vector3 max)
        {
            min = default;
            max = default;
            return false;
        }

        public event Action? Changed { add { } remove { } }
    }
}
