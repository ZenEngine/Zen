using ZenEditor.Core.Assets;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// 地図に描く配置物 1 つ(ワールド座標で確定済み)。footprint はメッシュ bounds を XZ に落としたもの
    /// (無ければ <see cref="HasFootprint"/>=false で点として描く)。
    /// </summary>
    public sealed record EntityMapItem(
        EntityId Id,
        string Name,
        double X,
        double Z,
        bool HasFootprint,
        double MinX,
        double MinZ,
        double MaxX,
        double MaxZ)
    {
        public static EntityMapItem Point(EntityId id, string name, double x, double z) =>
            new(id, name, x, z, false, x, z, x, z);
    }
}
