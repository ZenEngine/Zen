using System.Numerics;

namespace ZenManaged;

/// <summary>エンジン既定の衝突チャネル(bit 0..7。Docs/Design/CollisionChannels.md。プロジェクトのチャネルは 8 以降)。</summary>
public static class CollisionChannel
{
    /// <summary>トレースチャネル未指定(相手の応答を見ない = 全ボディに当たる)。</summary>
    public const int Any = -1;
    public const int WorldStatic = 0;
    public const int WorldDynamic = 1;
    public const int Pawn = 2;
    public const int Visibility = 3;
    public const int Camera = 4;
    public const int PhysicsBody = 5;
    public const int Vehicle = 6;
    public const int Destructible = 7;

    /// <summary>種別マスク: 全チャネル。</summary>
    public const uint AllObjectTypes = 0xFFFFFFFFu;

    /// <summary>チャネル番号 → 種別マスクのビット。</summary>
    public static uint ObjectTypeBit(int channel) => channel is >= 0 and < 32 ? 1u << channel : 0u;
}

/// <summary>QueryCastRay / QueryCastBox のレイヤ(結線元 Entity の表示状態)。エディタ操作は Visible だけ、ゲームは両方を対象にできる。</summary>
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
    public PhysicsHit(Vector3 position, Vector3 normal, float fraction, float distance, Entity entity, int objectChannel)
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
    /// <summary>相手の種別チャネル(CollisionChannel)。</summary>
    public int ObjectChannel { get; }
}

/// <summary>
/// 剛体の物理の状態を読む口(<see cref="RigidBodyComponent"/> の拡張。ゲームスレッド専用)。
/// <see cref="Entity.GetWorldTransform"/> が「画面に出ている姿勢」(固定ステップの間を補間した値。最大 1 歩遅れ)なのに対し、
/// ここは**最新の固定ステップの結果**(物理の真実。Docs/Design/PhysicsDisplayInterpolation.md §3.4)。
/// 判定・追跡・ネットワークの同期はこちら、見た目の追従(カメラ・エフェクト)は Transform を読む。
/// </summary>
public static class RigidBodyPhysics
{
    /// <summary>物理の位置・回転(ワールド)。未結線(物理が World に無い・solid 部品が無い・Static コライダーだけ)は false。</summary>
    public static unsafe bool TryGetPose(this RigidBodyComponent rigidBody, out Vector3 position, out Quaternion rotation)
    {
        position = default;
        rotation = Quaternion.Identity;
        if (Native.Api.RigidBodyGetPose == null)
        {
            return false;
        }
        float* pos = stackalloc float[3];
        float* rot = stackalloc float[4];
        if (Native.Api.RigidBodyGetPose(rigidBody.Entity.Id, pos, rot) == 0)
        {
            return false;
        }
        position = new Vector3(pos[0], pos[1], pos[2]);
        rotation = new Quaternion(rot[0], rot[1], rot[2], rot[3]);
        return true;
    }
}

/// <summary>
/// 物理クエリのサービス契約(ワールド全体への問い合わせなので静的サービス。GameplayScriptingModel.md「API の入口の決まり」。ゲームスレッド専用)。
/// <list type="bullet">
///   <item><see cref="CastRay"/> = シミュレーションのボディ(PhysicsWorld)へのレイ。動くもの(Dynamic/Kinematic/キャラクターの押し相手)を含む。</item>
///   <item><see cref="QueryCastRay"/> / <see cref="QueryCastBox"/> = 同じ World の物理へ面の意味論 + 表示レイヤで(Collision.md §3-8)。編集中の World でも
///     コライダー/地形の形状に答える(床スナップ・配置と同じ層)。</item>
/// </list>
/// フィルタは UE と同じ 2 軸(Docs/Design/CollisionChannels.md): <c>traceChannel</c>(ByChannel = 相手の応答が Block のボディだけ)と
/// <c>objectTypeMask</c>(ByObjectType = 相手の種別ビット)。既定は全ボディ。
/// </summary>
public static class Physics
{
    /// <summary>シミュレーションのボディへの closest-hit レイ。物理が World に無い/ミスは false。</summary>
    public static unsafe bool CastRay(in Vector3 origin, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        int traceChannel = CollisionChannel.Any, uint objectTypeMask = CollisionChannel.AllObjectTypes)
    {
        hit = default;
        if (Native.Api.PhysicsCastRay == null)
        {
            return false;
        }
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.PhysicsCastRay(o, d, maxDistance, traceChannel, objectTypeMask, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>
    /// シミュレーションのボディへの球スイープ(半径 radius の球を origin から direction へ maxDistance 進める。closest-hit)。
    /// Fraction = 球の**中心**が止まる位置の割合(表面から radius ぶん手前)。フィルタはレイと同じ(traceChannel に Block で応答する
    /// ボディだけ)。細い隙間や縁で抜けないカメラの遮蔽 probe(SpringArm)向け。物理が World に無い/ミスは false。
    /// </summary>
    public static unsafe bool CastSphere(in Vector3 origin, float radius, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        int traceChannel = CollisionChannel.Any, uint objectTypeMask = CollisionChannel.AllObjectTypes)
    {
        hit = default;
        if (Native.Api.PhysicsCastSphere == null)
        {
            return false;
        }
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.PhysicsCastSphere(o, radius, d, maxDistance, traceChannel, objectTypeMask, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>
    /// 面の意味論の closest-hit レイ(形状を面として扱う = 壁にめり込んだ点から落としても壁で止まらず床に当たる)。layers で
    /// 結線元 Entity の表示 / 非表示を選べる。相手は CastRay と同じ World の物理(編集中も静的ボディは立っている。Collision.md §3-8)。
    /// </summary>
    public static unsafe bool QueryCastRay(in Vector3 origin, in Vector3 direction, float maxDistance, out PhysicsHit hit,
        QueryLayers layers = QueryLayers.All, int traceChannel = CollisionChannel.Any, uint objectTypeMask = CollisionChannel.AllObjectTypes)
    {
        hit = default;
        if (Native.Api.QueryCastRay == null)
        {
            return false;
        }
        float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.QueryCastRay(o, d, maxDistance, (uint)layers, traceChannel, objectTypeMask, result, &entity, &channel) != 1)
        {
            return false;
        }
        hit = Make(result, maxDistance, entity, channel);
        return true;
    }

    /// <summary>
    /// ボディ無しクエリ層への箱のスイープ(halfExtents の箱を position/rotation に置き、direction へ maxDistance 動かす)。
    /// 開始時点で重なっている相手は Fraction 0 で返る。
    /// </summary>
    public static unsafe bool QueryCastBox(in Vector3 halfExtents, in Vector3 position, in Quaternion rotation,
        in Vector3 direction, float maxDistance, out PhysicsHit hit,
        QueryLayers layers = QueryLayers.All, int traceChannel = CollisionChannel.Any, uint objectTypeMask = CollisionChannel.AllObjectTypes)
    {
        hit = default;
        if (Native.Api.QueryCastBox == null)
        {
            return false;
        }
        float* h = stackalloc float[3] { halfExtents.X, halfExtents.Y, halfExtents.Z };
        float* p = stackalloc float[3] { position.X, position.Y, position.Z };
        float* r = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
        float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
        float* result = stackalloc float[7];
        ulong entity = 0;
        int channel = 0;
        if (Native.Api.QueryCastBox(h, p, r, d, maxDistance, (uint)layers, traceChannel, objectTypeMask, result, &entity, &channel) != 1)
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

    /// <summary>ワールドの重力(m/s²。物理が無ければ 0)。</summary>
    public static unsafe Vector3 Gravity
    {
        get
        {
            float* g = stackalloc float[3];
            return Native.Api.PhysicsGetGravity != null && Native.Api.PhysicsGetGravity(g) != 0 ? new Vector3(g[0], g[1], g[2]) : Vector3.Zero;
        }
    }

    private static unsafe PhysicsHit Make(float* result, float maxDistance, ulong entity, int channel) =>
        new(new Vector3(result[0], result[1], result[2]), new Vector3(result[3], result[4], result[5]),
            result[6], result[6] * maxDistance, new Entity(entity), channel);
}
