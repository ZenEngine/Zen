using System;
using System.Collections.Generic;
using System.Numerics;

namespace ZenManaged;

/// <summary>キャラクターの接地状態(C++ zen::PhysicsGroundState と値一致)。</summary>
public enum CharacterGroundState
{
    OnGround = 0,   // 歩ける地面の上(ジャンプ可の判定に使う)
    OnSteepGround,  // maxSlope を超える急斜面の上(支えにならない=滑る)
    NotSupported,   // 接触はあるが支えられていない(壁ずり等)
    InAir,          // 空中
}

/// <summary>キャラクターの今の状態(前の固定ステップの結果)。</summary>
public readonly struct CharacterState
{
    public Vector3 Position { get; init; }       // カプセル中心
    public Vector3 Velocity { get; init; }       // ソルバが補正した実効速度
    public CharacterGroundState GroundState { get; init; }
    public Vector3 GroundNormal { get; init; }
    public Vector3 GroundVelocity { get; init; } // 動く足場の速度
}

/// <summary>
/// キャラクター(CharacterVirtual)操作のサービス契約(Docs/Design/CharacterPhysics.md)。
/// エンジンは**移動のロジックを持たない**: 固定ステップごとに、ここで決めた速度(3 成分)で衝突を解くだけ。
/// 2 通りの使い方:
/// - **標準の歩行**: <see cref="SetMoveVelocity"/> / <see cref="Jump"/>。水平の希望速度・接地ならジャンプ・空中は重力の積分を、
///   固定ステップごとにこのクラスが計算する(以前はエンジン内にあった式をそのまま移したもの)。
/// - **直接の操作**: <see cref="SetVelocity"/>。速度を丸ごと決める(バネ・レール・ループ・壁走り)。重力も呼び側が掛ける。
///   呼んだキャラクターは標準の歩行から外れる(SetMoveVelocity / Jump を呼べば戻る)。
/// 対象は CharacterControllerComponent で結線された entity(未結線・物理未添付は false)。ゲームスレッド専用。
/// </summary>
public static class Character
{
    private struct WalkState
    {
        public Vector3 Move;      // 水平の希望速度(保持)
        public float PendingJump; // 次の固定ステップで消費(接地時のみ)
    }

    private static readonly Dictionary<ulong, WalkState> _walkers = new();
    private static readonly List<ulong> _walkerOrder = new(); // 決定的な順(entity id の昇順)

    /// <summary>速度を丸ごと決める(ワールド m/s)。次の固定ステップから効き、次に設定するまで保たれる。標準の歩行から外れる。</summary>
    public static unsafe bool SetVelocity(Entity entity, in Vector3 velocity)
    {
        if (Native.Api.CharacterSetVelocity == null || Native.Api.CharacterSetVelocity(entity.Id, velocity.X, velocity.Y, velocity.Z) == 0)
        {
            return false;
        }
        RemoveWalker(entity.Id);
        return true;
    }

    /// <summary>
    /// 標準の歩行: 水平の希望速度(ワールド m/s。Y は無視)。保持され、固定ステップごとに重力と接地を合わせた速度になる。未結線は false。
    /// </summary>
    public static bool SetMoveVelocity(Entity entity, in Vector3 horizontalVelocity)
    {
        if (!TryGetState(entity, out _))
        {
            return false;
        }
        WalkState walk = GetWalker(entity.Id);
        walk.Move = new Vector3(horizontalVelocity.X, 0.0f, horizontalVelocity.Z);
        _walkers[entity.Id] = walk;
        return true;
    }

    /// <summary>標準の歩行: 接地していれば次の固定ステップで上向き初速 jumpSpeed(m/s)を与える。未結線は false。</summary>
    public static bool Jump(Entity entity, float jumpSpeed)
    {
        if (!TryGetState(entity, out _))
        {
            return false;
        }
        WalkState walk = GetWalker(entity.Id);
        walk.PendingJump = MathF.Max(jumpSpeed, 0.0f);
        _walkers[entity.Id] = walk;
        return true;
    }

    /// <summary>今の状態(前の固定ステップの結果)を読む。未結線は false。</summary>
    public static unsafe bool TryGetState(Entity entity, out CharacterState state)
    {
        state = default;
        if (Native.Api.CharacterGetState == null)
        {
            return false;
        }
        float* values = stackalloc float[12];
        int ground = 0;
        if (Native.Api.CharacterGetState(entity.Id, values, &ground) == 0)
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

    /// <summary>瞬間移動(位置だけ。速度はそのまま)。未結線は false。</summary>
    public static unsafe bool Teleport(Entity entity, in Vector3 position)
        => Native.Api.CharacterTeleport != null && Native.Api.CharacterTeleport(entity.Id, position.X, position.Y, position.Z) != 0;

    /// <summary>ワールドの重力(m/s²。物理が無ければ 0)。</summary>
    public static unsafe Vector3 Gravity
    {
        get
        {
            float* g = stackalloc float[3];
            return Native.Api.PhysicsGetGravity != null && Native.Api.PhysicsGetGravity(g) != 0 ? new Vector3(g[0], g[1], g[2]) : Vector3.Zero;
        }
    }

    /// <summary>接地状態を読む(未結線は false・state は InAir)。</summary>
    public static unsafe bool TryGetGroundState(Entity entity, out CharacterGroundState state)
    {
        state = CharacterGroundState.InAir;
        if (Native.Api.CharacterGetGroundState == null)
        {
            return false;
        }
        int raw = 0;
        if (Native.Api.CharacterGetGroundState(entity.Id, &raw) == 0)
        {
            return false;
        }
        state = (CharacterGroundState)raw;
        return true;
    }

    /// <summary>歩ける地面の上に居るか(ジャンプ可否の判定)。未結線は false。</summary>
    public static bool IsGrounded(Entity entity)
        => TryGetGroundState(entity, out CharacterGroundState state) && state == CharacterGroundState.OnGround;

    /// <summary>
    /// 標準の歩行を 1 固定ステップ進める(ScriptHost が FixedStep のスクリプトの後・物理のステップの前に呼ぶ)。
    /// 速度 = 水平の希望速度 + 垂直(接地なら 0 か要求したジャンプの初速 / 空中は前の速度 + 重力 × dt)。
    /// 順は entity id の昇順(決定的)。結線が外れたキャラクターは忘れる。
    /// </summary>
    internal static unsafe void StepStandardWalking(float deltaSeconds)
    {
        if (_walkers.Count == 0 || Native.Api.CharacterSetVelocity == null)
        {
            return;
        }
        _walkerOrder.Clear();
        _walkerOrder.AddRange(_walkers.Keys);
        _walkerOrder.Sort();
        float gravityY = Gravity.Y;
        foreach (ulong id in _walkerOrder)
        {
            Entity entity = new(id);
            if (!TryGetState(entity, out CharacterState state))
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
    internal static void ResetStandardWalking() => _walkers.Clear();

    private static WalkState GetWalker(ulong id) => _walkers.TryGetValue(id, out WalkState walk) ? walk : default;

    private static void RemoveWalker(ulong id) => _walkers.Remove(id);
}
