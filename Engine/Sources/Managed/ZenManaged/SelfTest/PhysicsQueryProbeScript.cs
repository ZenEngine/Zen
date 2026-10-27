using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 物理クエリ境界(Physics.CastRay / CastRayOnSurfaces / CastBox。interop v32)を
/// 実 CoreCLR 経由で一巡する。テスト側が床(y=0 上面・"floor")と、その上の静的な箱("box"。中心 (0,1,0)・半辺 0.5 =
/// 上面 y=1.5・種別チャネル 1・Visibility(3) を Ignore)を用意し、WorldPhysicsAttachment を登録しておく契約
/// (CastRayOnSurfaces / CastBox も同じ World の物理へ。面の意味論 / 表示レイヤ)。本スクリプトは別エンティティ(reporter)に付け、
/// 結果ビットフラグを自分の X へ書く。
/// 期待値 255 =
///   1  CastRay(真下)が箱の上面(y≈1.5)に当たり Entity が "box"
///   2  CastRay を Visibility チャネルで撃つと箱を素通りして床(y≈0)
///   4  CastRay の種別マスクを WorldStatic だけにすると床
///   8  CastRayOnSurfaces(面の意味論)でも箱の上面・Entity が "box"
///   16 CastBox(半辺 0.2 の箱を真下へ)が箱の上面の手前で止まる(位置 y ≈ 1.5)
///   32 届かない距離は false
///   64 ヒットの ObjectChannel = 1(箱の種別)
///   128 Distance = Fraction × maxDistance(始点 y=10 → 8.5)
/// </summary>
[Component]
public sealed class PhysicsQueryProbeScript : Component
{
    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;

        Entity box = World.Find("box");
        Entity floor = World.Find("floor");
        Vector3 origin = new(0.0f, 10.0f, 0.0f);
        Vector3 down = new(0.0f, -1.0f, 0.0f);
        int flags = 0;

        if (Physics.CastRay(origin, down, 100.0f, out PhysicsHit hit) && Near(hit.Position.Y, 1.5f) && hit.Entity.Equals(box))
        {
            flags |= 1;
            if (hit.ObjectChannel == CollisionChannel.WorldDynamic)
            {
                flags |= 64;
            }
            if (Near(hit.Distance, 8.5f, 0.05f) && Near(hit.Fraction * 100.0f, hit.Distance, 0.01f))
            {
                flags |= 128;
            }
        }
        if (Physics.CastRay(origin, down, 100.0f, out hit, traceChannel: CollisionChannel.Visibility)
            && Near(hit.Position.Y, 0.0f) && hit.Entity.Equals(floor))
        {
            flags |= 2;
        }
        if (Physics.CastRay(origin, down, 100.0f, out hit, objectTypes: CollisionChannel.WorldStatic.ToObjectType())
            && Near(hit.Position.Y, 0.0f))
        {
            flags |= 4;
        }
        if (Physics.CastRayOnSurfaces(origin, down, 100.0f, out hit) && Near(hit.Position.Y, 1.5f) && hit.Entity.Equals(box))
        {
            flags |= 8;
        }
        if (Physics.CastBox(new Vector3(0.2f, 0.2f, 0.2f), origin, Quaternion.Identity, down, 100.0f, out hit)
            && Near(hit.Position.Y, 1.5f, 0.05f) && hit.Entity.Equals(box))
        {
            flags |= 16;
        }
        if (!Physics.CastRay(origin, down, 5.0f, out _) && !Physics.CastRayOnSurfaces(origin, down, 5.0f, out _))
        {
            flags |= 32;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }

    private static bool Near(float actual, float expected, float tolerance = 0.02f) =>
        System.MathF.Abs(actual - expected) <= tolerance;
}
