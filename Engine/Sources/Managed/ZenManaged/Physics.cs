using System.Numerics;

namespace ZenManaged;

/// <summary>
/// 衝突チャネル(Docs/Design/CollisionChannels.md)。エンジン既定は 0..7、プロジェクトのチャネルは 8 以降で、同じ型の値として
/// <c>(CollisionChannel)8</c> のように表す。トレースの引数では <see cref="Any"/> = 相手の応答を見ない(全ボディに当たる)。
/// </summary>
public enum CollisionChannel
{
    Any = -1,
    WorldStatic = 0,
    WorldDynamic = 1,
    Pawn = 2,
    Visibility = 3,
    Camera = 4,
    PhysicsBody = 5,
    Vehicle = 6,
    Destructible = 7,
}

/// <summary>相手の種別の集合(種別 = 相手のボディの <see cref="CollisionChannel"/>。bit = チャネル番号)。</summary>
[System.Flags]
public enum CollisionObjectTypes : uint
{
    None = 0,
    WorldStatic = 1u << 0,
    WorldDynamic = 1u << 1,
    Pawn = 1u << 2,
    Visibility = 1u << 3,
    Camera = 1u << 4,
    PhysicsBody = 1u << 5,
    Vehicle = 1u << 6,
    Destructible = 1u << 7,
    All = 0xFFFFFFFFu,
}

/// <summary><see cref="CollisionChannel"/> から種別の集合を作る(プロジェクトのチャネルにも使う)。</summary>
public static class CollisionChannelExtensions
{
    /// <summary>そのチャネルだけの種別の集合。<see cref="CollisionChannel.Any"/> や範囲外は例外。</summary>
    public static CollisionObjectTypes ToObjectType(this CollisionChannel channel) =>
        (int)channel is >= 0 and < 32
            ? (CollisionObjectTypes)(1u << (int)channel)
            : throw new ArgumentOutOfRangeException(nameof(channel), channel, "種別の集合にできるのはチャネル 0..31 だけ。");
}

/// <summary><see cref="Physics.CastRayOnSurfaces"/> / <see cref="Physics.CastBox"/> のレイヤ(結線元 Entity の表示状態)。エディタ操作は Visible だけ、ゲームは両方を対象にできる。</summary>
[System.Flags]
public enum QueryLayers : uint
{
    Visible = 1u << 0,
    Hidden = 1u << 1,
    All = Visible | Hidden,
}

/// <summary>レイ/スイープのヒット。</summary>
public readonly struct PhysicsHit
{
    public PhysicsHit(Vector3 position, Vector3 normal, float fraction, float distance, Entity entity, CollisionChannel objectChannel)
    {
        Position = position;
        Normal = normal;
        Fraction = fraction;
        Distance = distance;
        Entity = entity;
        ObjectChannel = objectChannel;
    }

    /// <summary>ワールド空間のヒット位置。</summary>
    public Vector3 Position { get; }
    /// <summary>当たった面のワールド法線(単位)。</summary>
    public Vector3 Normal { get; }
    /// <summary>移動量に対する割合 [0,1]。</summary>
    public float Fraction { get; }
    /// <summary>始点からの距離(m)= Fraction × maxDistance。</summary>
    public float Distance { get; }
    /// <summary>当たったボディの結線元 Entity(地形/焼き込み配置はその Entity。不明なら Id 0)。</summary>
    public Entity Entity { get; }
    /// <summary>相手の種別チャネル。</summary>
    public CollisionChannel ObjectChannel { get; }
}

/// <summary>
/// 物理クエリのサービス(ワールド全体への問い合わせなので静的サービス。GameplayScriptingModel.md §7.1。ゲームスレッド専用)。
/// <list type="bullet">
///   <item><see cref="CastRay"/> / <see cref="CastSphere"/> / <see cref="CastBox"/> = World の物理のボディへのレイ・スイープ(closest-hit)。
///     開始時点で重なっている相手は Fraction 0 で返る。</item>
///   <item><see cref="CastRayOnSurfaces"/> = 形状を**面**として扱うレイ(壁にめり込んだ点から落としても壁で止まらず床に当たる。Collision.md §3-8)。</item>
/// </list>
/// 編集中の World でも静的ボディに答える。フィルタ(Docs/Design/CollisionChannels.md): <c>traceChannel</c> = 相手の応答がそのチャネルに
/// Block のボディだけ、<c>objectTypes</c> = 相手の種別の集合、<c>layers</c> = 結線元 Entity の表示 / 非表示。既定は全ボディ。
/// 当たらない・World に物理が無いのは普通の結果(false)。ホストが関数を渡していないのは例外(§7.3)。
/// </summary>
public static class Physics
{
    /// <summary>ボディへの closest-hit レイ。</summary>
    public static unsafe bool CastRay(in Vector3 origin, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        CollisionChannel traceChannel = CollisionChannel.Any, CollisionObjectTypes objectTypes = CollisionObjectTypes.All)
    {
        Native.Require(Native.Api.PhysicsCastRay != null, "PhysicsCastRay");
        hit = default;
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.PhysicsCastRay(o, d, maxDistance, (int)traceChannel, (uint)objectTypes, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>
    /// 球のスイープ(半径 radius の球を origin から direction へ maxDistance 進める。closest-hit)。
    /// Fraction = 球の**中心**が止まる位置の割合(表面から radius ぶん手前)。細い隙間や縁で抜けないカメラの遮蔽 probe(SpringArm)向け。
    /// </summary>
    public static unsafe bool CastSphere(in Vector3 origin, float radius, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        CollisionChannel traceChannel = CollisionChannel.Any, CollisionObjectTypes objectTypes = CollisionObjectTypes.All)
    {
        Native.Require(Native.Api.PhysicsCastSphere != null, "PhysicsCastSphere");
        hit = default;
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.PhysicsCastSphere(o, radius, d, maxDistance, (int)traceChannel, (uint)objectTypes, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>箱のスイープ(halfExtents の箱を position/rotation に置き、direction へ maxDistance 動かす。closest-hit)。</summary>
    public static unsafe bool CastBox(in Vector3 halfExtents, in Vector3 position, in Quaternion rotation,
        in Vector3 direction, float maxDistance, out PhysicsHit hit,
        CollisionChannel traceChannel = CollisionChannel.Any, CollisionObjectTypes objectTypes = CollisionObjectTypes.All,
        QueryLayers layers = QueryLayers.All)
    {
        Native.Require(Native.Api.QueryCastBox != null, "QueryCastBox");
        hit = default;
        float* h = stackalloc float[3] { halfExtents.X, halfExtents.Y, halfExtents.Z };
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* r = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.QueryCastBox(h, p, r, d, maxDistance, (uint)layers, (int)traceChannel, (uint)objectTypes, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>形状を面として扱う closest-hit レイ。layers で結線元 Entity の表示 / 非表示を選べる。</summary>
    public static unsafe bool CastRayOnSurfaces(in Vector3 origin, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        CollisionChannel traceChannel = CollisionChannel.Any, CollisionObjectTypes objectTypes = CollisionObjectTypes.All,
        QueryLayers layers = QueryLayers.All)
    {
        Native.Require(Native.Api.QueryCastRay != null, "QueryCastRay");
        hit = default;
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.QueryCastRay(o, d, maxDistance, (uint)layers, (int)traceChannel, (uint)objectTypes, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>
    /// この固定ステップの最初に配った重なりのイベント全部(配った順。Docs/Design/OverlapEvents.md §4)。マネージャ型のゲームコードや試験用。
    /// 固定ステップの外(Update)から読むと直近の固定ステップの分。
    /// </summary>
    public static IReadOnlyList<OverlapEvent> OverlapEventsThisStep => ScriptHost.OverlapEventsThisStep;

    /// <summary>ワールドの重力(m/s²)。World に物理が無ければ例外(物理の無い World で重力を読むのは呼び手の誤り)。</summary>
    public static unsafe Vector3 Gravity
    {
        get
        {
            Native.Require(Native.Api.PhysicsGetGravity != null, "PhysicsGetGravity");
            float* g = stackalloc float[3];
            if (Native.Api.PhysicsGetGravity(g) == 0)
            {
                throw new InvalidOperationException("Physics.Gravity: World に物理が無い。");
            }
            return new Vector3(g[0], g[1], g[2]);
        }
    }

    private static unsafe PhysicsHit Make(float* result, float maxDistance, ulong entity, int channel) =>
        new(new Vector3(result[0], result[1], result[2]), new Vector3(result[3], result[4], result[5]),
            result[6], result[6] * maxDistance, new Entity(entity), (CollisionChannel)channel);
}
