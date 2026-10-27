using System.Collections.Generic;
using System.Numerics;
using System.Text;

namespace ZenManaged;

/// <summary>経路クエリの結果(C++ nav::NavQueryStatus と同じ値)。</summary>
public enum NavPathStatus
{
    /// <summary>目的地まで届いた。</summary>
    Success = 0,
    /// <summary>目的地に届かず、途中の最も近い点まで。</summary>
    Partial = 1,
    /// <summary>始点の近くに歩ける面が無い。</summary>
    NoStartPoly = 2,
    /// <summary>終点の近くに歩ける面が無い。</summary>
    NoEndPoly = 3,
    /// <summary>その他(ナビメッシュが無い・探索の容量不足)。</summary>
    Failed = 4,
    /// <summary>
    /// 経路は見つかったが、角の点が <see cref="Navigation.MaxPathPoints"/> を超えたので先頭から上限までだけ入れた
    /// (managed だけの値。C++ には無い)。
    /// </summary>
    Truncated = 100,
}

/// <summary>歩く人の種類(ナビメッシュの種類。値は番号だけを包む)。<see cref="Default"/> = 0("Default")。</summary>
public readonly record struct NavAgentType(uint Index)
{
    /// <summary>既定の種類("Default")。<c>default</c> も同じ。</summary>
    public static NavAgentType Default => default;
}

/// <summary>歩ける面に沿ったレイの結果。</summary>
public readonly struct NavRaycastHit
{
    /// <summary>途中で歩ける面の縁に当たった。</summary>
    public bool Hit { get; init; }
    /// <summary>当たった位置 = start + (end − start) × Fraction(当たらなければ 1)。</summary>
    public float Fraction { get; init; }
    /// <summary>当たった縁の法線(XZ 平面)。</summary>
    public Vector3 Normal { get; init; }
}

/// <summary>
/// ナビゲーション(Docs/Design/Navigation.md N3)。World のナビメッシュへのクエリ。ゲームスレッド専用。
/// agent = 歩く人の種類(既定 = <see cref="NavAgentType.Default"/>。<see cref="TryFindAgentType"/> で名前から引く)。
/// ナビメッシュは World の形から作る(<see cref="Rebuild"/>、コンソール <c>nav.build</c>)。
/// 届かない・面が無い・ナビメッシュが無いのは普通の結果(false / <see cref="NavPathStatus"/>)。ホストが関数を渡していないのは例外。
/// </summary>
public static class Navigation
{
    /// <summary>1 本の経路で受け取る角の点の上限(超えたら <see cref="NavPathStatus.Truncated"/>)。</summary>
    public const int MaxPathPoints = 256;

    /// <summary>
    /// start → end の経路(角の点の列。始点と終点を含む)を <paramref name="outPoints"/> へ入れる(中身は置き換える)。
    /// 届かないときは <see cref="NavPathStatus.Partial"/> で、終点に最も近い所まで。点が上限を超えたら <see cref="NavPathStatus.Truncated"/>。
    /// </summary>
    public static unsafe NavPathStatus FindPath(in Vector3 start, in Vector3 end, List<Vector3> outPoints, NavAgentType agent = default)
    {
        Native.Require(Native.Api.NavFindPath != null, "NavFindPath");
        outPoints.Clear();
        float* s = stackalloc float[3] { start.X, start.Y, start.Z };
        float* e = stackalloc float[3] { end.X, end.Y, end.Z };
        float* points = stackalloc float[MaxPathPoints * 3];
        int count = 0;
        int status = Native.Api.NavFindPath(s, e, agent.Index, points, MaxPathPoints, &count);
        if (status < 0)
        {
            return NavPathStatus.Failed;
        }
        for (int i = 0; i < count && i < MaxPathPoints; ++i)
        {
            outPoints.Add(new Vector3(points[i * 3 + 0], points[i * 3 + 1], points[i * 3 + 2]));
        }
        return count > MaxPathPoints ? NavPathStatus.Truncated : (NavPathStatus)status;
    }

    /// <summary>点に最も近い歩ける面上の点。見つからない / ナビが無いなら false。</summary>
    public static unsafe bool FindNearestPoint(in Vector3 point, out Vector3 nearest, NavAgentType agent = default)
    {
        Native.Require(Native.Api.NavFindNearestPoint != null, "NavFindNearestPoint");
        nearest = default;
        float* p = stackalloc float[3] { point.X, point.Y, point.Z };
        float* result = stackalloc float[3];
        if (Native.Api.NavFindNearestPoint(p, agent.Index, result) != 1)
        {
            return false;
        }
        nearest = new Vector3(result[0], result[1], result[2]);
        return true;
    }

    /// <summary>start から end へ歩ける面に沿って進み、縁に当たるかを調べる(直進できるか)。始点に面が無い / ナビが無いなら false。</summary>
    public static unsafe bool Raycast(in Vector3 start, in Vector3 end, out NavRaycastHit hit, NavAgentType agent = default)
    {
        Native.Require(Native.Api.NavRaycast != null, "NavRaycast");
        hit = default;
        float* s = stackalloc float[3] { start.X, start.Y, start.Z };
        float* e = stackalloc float[3] { end.X, end.Y, end.Z };
        float* result = stackalloc float[4];
        int code = Native.Api.NavRaycast(s, e, agent.Index, result);
        if (code < 0)
        {
            return false;
        }
        hit = new NavRaycastHit { Hit = code == 1, Fraction = result[0], Normal = new Vector3(result[1], result[2], result[3]) };
        return true;
    }

    /// <summary>歩く人の種類を名前で引く。プロジェクトの設定に無い名前なら false。</summary>
    public static unsafe bool TryFindAgentType(string name, out NavAgentType agent)
    {
        Native.Require(Native.Api.NavFindAgentType != null, "NavFindAgentType");
        byte[] utf8 = Encoding.UTF8.GetBytes(name + "\0");
        int index;
        fixed (byte* p = utf8)
        {
            index = Native.Api.NavFindAgentType(p);
        }
        agent = index >= 0 ? new NavAgentType((uint)index) : default;
        return index >= 0;
    }

    /// <summary>World の形からナビメッシュを作り直す(同期)。全種類が成功したら true(形が無い・作れない種類があれば false)。</summary>
    public static unsafe bool Rebuild()
    {
        Native.Require(Native.Api.NavRebuild != null, "NavRebuild");
        return Native.Api.NavRebuild() == 1;
    }
}

/// <summary>
/// 経路をたどる(Docs/Design/Navigation.md N3)。今の位置から次の角へ向かう水平の向きを返し、角に着いたら次へ進む。
/// 移動そのものはしない(キャラクターなら <c>CharacterControllerComponent.SetMoveVelocity(direction * speed)</c> に渡す)。純 C#・副作用なし。
/// </summary>
public sealed class NavPathFollower
{
    private readonly List<Vector3> _points = new();
    private int _next;

    /// <summary>角に着いたとみなす水平距離。</summary>
    public float ArriveRadius { get; set; } = 0.3f;

    /// <summary>たどっている経路の角の点(始点を含む)。</summary>
    public IReadOnlyList<Vector3> Points => _points;

    /// <summary>次に向かう角の番号(<see cref="Points"/> の添字)。</summary>
    public int NextIndex => _next;

    /// <summary>終点に着いた(または経路が空)。</summary>
    public bool IsFinished => _next >= _points.Count;

    /// <summary>経路を置き換える(先頭 = 始点なので、次は 2 点目から)。</summary>
    public void SetPath(IReadOnlyList<Vector3> points)
    {
        _points.Clear();
        for (int i = 0; i < points.Count; ++i)
        {
            _points.Add(points[i]);
        }
        _next = _points.Count > 1 ? 1 : _points.Count;
    }

    /// <summary>
    /// 今の位置から次の角への水平の単位ベクトル(着いたら次の角へ進めてから計算する)。終点に着いたら <see cref="Vector3.Zero"/>。
    /// </summary>
    public Vector3 Update(in Vector3 position)
    {
        while (_next < _points.Count)
        {
            Vector3 toCorner = _points[_next] - position;
            toCorner.Y = 0.0f;
            float distance = toCorner.Length();
            if (distance > ArriveRadius)
            {
                return toCorner / distance;
            }
            ++_next;
        }
        return Vector3.Zero;
    }
}
