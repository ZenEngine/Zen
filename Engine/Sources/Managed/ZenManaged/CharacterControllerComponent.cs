using System.Numerics;

namespace ZenManaged;

/// <summary>
/// キャラクター(CharacterVirtual)の操作(Docs/Design/CharacterPhysics.md)。生成ラッパーのフィールドに、操作のメソッドを足す。
/// エンジンは**移動のロジックを持たない**: 固定ステップごとに、ここで決めた速度(3 成分)で衝突を解くだけ。
/// 2 通りの使い方:
/// - **標準の歩行**: <see cref="SetMoveVelocity"/> / <see cref="Jump"/>。水平の希望速度・接地ならジャンプ・空中は重力の積分を、
///   固定ステップごとに <see cref="CharacterWalking"/> が計算する。
/// - **直接の操作**: <see cref="SetVelocity"/> / <see cref="Teleport(in Vector3, in Vector3)"/>。速度を丸ごと決める(バネ・レール・ループ・壁走り)。
///   重力も呼び側が掛ける。呼んだキャラクターは標準の歩行から外れる(SetMoveVelocity / Jump を呼べば戻る)。
/// 操作が効かない(コンポーネントが外れた・物理に結線されていない)ときは <see cref="InvalidOperationException"/>(黙って何もしない経路を作らない)。
/// 外れた個体のラッパーは、同じ Entity に付け直した別の個体を操作しない(個体の生存 = <see cref="Component.IsValid"/> を先に確かめる)。
/// 状態の読みは <see cref="TryGetState"/>(読めないことがある問い合わせなので Try)。ゲームスレッド専用。
/// </summary>
public sealed partial class CharacterControllerComponent
{
    /// <summary>今の状態(前の固定ステップの結果)を読む。外れた・物理に結線されていなければ false。</summary>
    public unsafe bool TryGetState(out CharacterState state)
    {
        state = default;
        if (!IsValid)
        {
            return false;
        }
        float* values = stackalloc float[12];
        int ground = 0;
        if (Native.Api.CharacterGetState == null)
        {
            throw MissingApi("CharacterGetState");
        }
        if (Native.Api.CharacterGetState(Entity.Id, values, &ground) == 0)
        {
            return false;
        }
        state = new CharacterState
        {
            Position = new Vector3(values[0], values[1], values[2]),
            Velocity = new Vector3(values[3], values[4], values[5]),
            GroundNormal = new Vector3(values[6], values[7], values[8]),
            GroundVelocity = new Vector3(values[9], values[10], values[11]),
            GroundState = (CharacterGroundState)ground,
        };
        return true;
    }

    /// <summary>接地状態(前の固定ステップの結果)。物理に結線されていなければ例外。</summary>
    public CharacterGroundState GroundState => RequireState().GroundState;

    /// <summary>歩ける地面の上に居るか(ジャンプ可否の判定)。物理に結線されていなければ例外。</summary>
    public bool IsGrounded => GroundState == CharacterGroundState.OnGround;

    /// <summary>速度を丸ごと決める(ワールド m/s)。次の固定ステップから効き、次に設定するまで保たれる。標準の歩行から外れる。</summary>
    public unsafe void SetVelocity(in Vector3 velocity)
    {
        if (Native.Api.CharacterSetVelocity == null)
        {
            throw MissingApi("CharacterSetVelocity");
        }
        RequireAlive(nameof(SetVelocity));
        Check(Native.Api.CharacterSetVelocity(Entity.Id, velocity.X, velocity.Y, velocity.Z), nameof(SetVelocity));
        CharacterWalking.Remove(Entity.Id);
    }

    /// <summary>
    /// 標準の歩行: 水平の希望速度(ワールド m/s。Y は無視)。保持され、固定ステップごとに重力と接地を合わせた速度になる。
    /// </summary>
    public void SetMoveVelocity(in Vector3 horizontalVelocity)
    {
        _ = RequireState();
        CharacterWalking.SetMove(Entity.Id, horizontalVelocity);
    }

    /// <summary>標準の歩行: 接地していれば次の固定ステップで上向き初速 jumpSpeed(m/s)を与える。</summary>
    public void Jump(float jumpSpeed)
    {
        _ = RequireState();
        CharacterWalking.QueueJump(Entity.Id, jumpSpeed);
    }

    /// <summary>
    /// 瞬間移動し、速度も決める(位置はカプセル中心。速度は次の固定ステップから効く = <see cref="SetVelocity"/> と同じ)。標準の歩行から外れる。
    /// 位置と速度は必ず一緒に決める(位置だけ動かして前の速度が残る、という罠を作らない)。
    /// 注: 位置はその場で変わる(直後の <see cref="TryGetState"/> は新しい位置を返す)が、速度と接地は次の固定ステップまで前の結果のまま(#67)。
    /// </summary>
    public unsafe void Teleport(in Vector3 position, in Vector3 velocity)
    {
        if (Native.Api.CharacterTeleport == null)
        {
            throw MissingApi("CharacterTeleport");
        }
        RequireAlive(nameof(Teleport));
        Check(Native.Api.CharacterTeleport(Entity.Id, position.X, position.Y, position.Z), nameof(Teleport));
        SetVelocity(velocity);
    }

    /// <summary>瞬間移動して止める(<see cref="Teleport(in Vector3, in Vector3)"/> の速度 0)。</summary>
    public void Teleport(in Vector3 position) => Teleport(position, Vector3.Zero);

    private CharacterState RequireState()
    {
        if (!TryGetState(out CharacterState state))
        {
            throw NotWired("状態の読み");
        }
        return state;
    }

    private void RequireAlive(string operation)
    {
        if (!IsValid)
        {
            throw NotWired(operation);
        }
    }

    private void Check(int result, string operation)
    {
        if (result == 0)
        {
            throw NotWired(operation);
        }
    }

    // ホストが関数を渡していない = ホストとの取り決めの誤り(実行時の状況では起きない)。
    private static InvalidOperationException MissingApi(string name) =>
        new($"CharacterControllerComponent: ホストが {name} を渡していない(interop の結線漏れ)。");

    private InvalidOperationException NotWired(string operation) =>
        new($"CharacterControllerComponent.{operation}: {Entity} のキャラクターが物理に結線されていない(コンポーネントが外れた・物理の無い World・結線前)。");
}

/// <summary>
/// 標準の歩行の状態(希望速度・ジャンプの予約)と、固定ステップごとの速度の計算。ScriptHost が FixedStep のスクリプトの後・
/// 物理のステップの前に <see cref="Step"/> を呼ぶ。
/// </summary>
internal static class CharacterWalking
{
    private struct WalkState
    {
        public Vector3 Move;      // 水平の希望速度(保持)
        public float PendingJump; // 次の固定ステップで消費(接地時のみ)
    }

    private static readonly Dictionary<ulong, WalkState> _walkers = new();
    private static readonly List<ulong> _walkerOrder = new(); // 決定的な順(entity id の昇順)

    internal static void SetMove(ulong entity, in Vector3 horizontalVelocity)
    {
        WalkState walk = Get(entity);
        walk.Move = new Vector3(horizontalVelocity.X, 0.0f, horizontalVelocity.Z);
        _walkers[entity] = walk;
    }

    internal static void QueueJump(ulong entity, float jumpSpeed)
    {
        WalkState walk = Get(entity);
        walk.PendingJump = MathF.Max(jumpSpeed, 0.0f);
        _walkers[entity] = walk;
    }

    internal static void Remove(ulong entity) => _walkers.Remove(entity);

    /// <summary>
    /// 標準の歩行を 1 固定ステップ進める。速度 = 水平の希望速度 + 垂直(接地なら 0 か要求したジャンプの初速 / 空中は前の速度 + 重力 × dt)。
    /// 順は entity id の昇順(決定的)。結線が外れたキャラクターは忘れる。
    /// </summary>
    internal static unsafe void Step(float deltaSeconds)
    {
        if (_walkers.Count == 0 || Native.Api.CharacterSetVelocity == null)
        {
            return;
        }
        _walkerOrder.Clear();
        _walkerOrder.AddRange(_walkers.Keys);
        _walkerOrder.Sort();
        float gravityY = Physics.Gravity.Y;
        foreach (ulong id in _walkerOrder)
        {
            if (!new CharacterControllerComponent(new Entity(id)).TryGetState(out CharacterState state))
            {
                _walkers.Remove(id);
                continue;
            }
            WalkState walk = _walkers[id];
            float vertical = state.Velocity.Y;
            if (state.GroundState == CharacterGroundState.OnGround)
            {
                vertical = walk.PendingJump > 0.0f ? walk.PendingJump : 0.0f;
            }
            else
            {
                vertical += gravityY * deltaSeconds;
            }
            walk.PendingJump = 0.0f;
            _walkers[id] = walk;
            _ = Native.Api.CharacterSetVelocity(id, walk.Move.X, vertical, walk.Move.Z);
        }
    }

    /// <summary>play の終わり・スクリプトの作り直しで標準の歩行の記録を捨てる。</summary>
    internal static void Reset() => _walkers.Clear();

    private static WalkState Get(ulong id) => _walkers.TryGetValue(id, out WalkState walk) ? walk : default;
}
