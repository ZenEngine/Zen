using System.Collections.Generic;
using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: ナビゲーション境界(Navigation.* と NavPathFollower。interop v39)を実 CoreCLR 経由で一巡する。
/// テスト側が床(上面 y=0・x,z = ±10)と、x = 0 の壁(z = −10〜+6。z = +6〜+10 が隙間)を置き、WorldNavigation を登録しておく契約。
/// 本スクリプトは別エンティティ(reporter)に付け、結果ビットフラグを自分の X へ書く。期待値 255 =
///   1   Rebuild が成功
///   2   FindPath(−5,0,−5)→(5,0,−5) が Success で、3 点以上(壁の隙間を回り込む)
///   4   その経路の長さが直線(10 m)より 10 m 以上長い
///   8   FindNearestPoint(床の外 (30,0,0))は false、床の上 (3,0,3) は true で y ≈ 0
///   16  Raycast で壁を横切ると Hit、壁の無い向き(z 方向)は Hit しない
///   32  TryFindAgentType("Default") = 既定の種類、無い名前 = false
///   64  NavPathFollower: 始点から歩かせると角を順にたどり、終点で IsFinished・向きはゼロ
///   128 存在しない種類(agent 7)の FindPath は Failed で点が空
/// </summary>
[Component]
public sealed class NavigationProbeScript : Component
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

        int flags = 0;
        if (Navigation.Rebuild())
        {
            flags |= 1;
        }

        var points = new List<Vector3>();
        Vector3 start = new(-5.0f, 0.0f, -5.0f);
        Vector3 end = new(5.0f, 0.0f, -5.0f);
        NavPathStatus status = Navigation.FindPath(start, end, points);
        if (status == NavPathStatus.Success && points.Count >= 3)
        {
            flags |= 2;
        }
        float length = 0.0f;
        for (int i = 1; i < points.Count; ++i)
        {
            length += Vector3.Distance(points[i - 1], points[i]);
        }
        if (length > 20.0f)
        {
            flags |= 4;
        }

        if (!Navigation.FindNearestPoint(new Vector3(30.0f, 0.0f, 0.0f), out _)
            && Navigation.FindNearestPoint(new Vector3(3.0f, 0.0f, 3.0f), out Vector3 nearest) && System.MathF.Abs(nearest.Y) < 0.2f)
        {
            flags |= 8;
        }

        if (Navigation.Raycast(start, end, out NavRaycastHit blocked) && blocked.Hit && blocked.Fraction < 1.0f
            && Navigation.Raycast(start, new Vector3(-5.0f, 0.0f, 5.0f), out NavRaycastHit open) && !open.Hit)
        {
            flags |= 16;
        }

        if (Navigation.TryFindAgentType("Default", out NavAgentType found) && found == NavAgentType.Default
            && !Navigation.TryFindAgentType("NoSuchAgent", out _))
        {
            flags |= 32;
        }

        if (status == NavPathStatus.Success && FollowerReachesTheEnd(points))
        {
            flags |= 64;
        }

        var none = new List<Vector3> { Vector3.One };
        if (Navigation.FindPath(start, end, none, agent: new NavAgentType(7)) == NavPathStatus.Failed && none.Count == 0)
        {
            flags |= 128;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }

    /// <summary>1 歩 0.25 m で向きのとおりに歩かせ、角を順にたどって終点に着くか(歩数の上限つき)。</summary>
    private static bool FollowerReachesTheEnd(List<Vector3> points)
    {
        var follower = new NavPathFollower { ArriveRadius = 0.3f };
        follower.SetPath(points);
        Vector3 position = points[0];
        int lastIndex = follower.NextIndex;
        for (int step = 0; step < 1000; ++step)
        {
            Vector3 direction = follower.Update(position);
            if (follower.NextIndex < lastIndex)
            {
                return false; // 角を戻った
            }
            lastIndex = follower.NextIndex;
            if (follower.IsFinished)
            {
                return direction == Vector3.Zero && Vector3.Distance(position, points[^1]) <= 0.6f;
            }
            position += direction * 0.25f;
        }
        return false;
    }
}
