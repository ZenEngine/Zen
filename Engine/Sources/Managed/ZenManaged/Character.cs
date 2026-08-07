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

/// <summary>
/// キャラクター(CharacterVirtual)操作のサービス契約(Animation と同じ流儀の静的サービス)。
/// エンジンはソルバ止まり=**移動モード・入力解釈・重力の再実装はここでも C# 側でもしない**
/// (境界の詳細は C++ ZnPhysics/PhysicsCharacter.h)。C# は「水平の希望速度+ジャンプ+接地読み」
/// だけで CharacterVirtual を駆動する(AnimationModel.md §2-7: C# が速度を駆動=物理権威)。
/// 対象は CharacterControllerComponent で結線された entity(未結線・物理未添付は false/no-op)。
/// 呼び出しはゲームスレッド(Update 位相)。速度は保持され、次の固定ステップから効く。
/// </summary>
public static class Character
{
    /// <summary>
    /// 水平の希望速度(ワールド m/s。Y 成分は無視=垂直はソルバの重力/ジャンプが持つ)。
    /// 毎フレーム設定し続ける必要はない(保持される)。未結線は false。
    /// </summary>
    public static unsafe bool SetMoveVelocity(Entity entity, in Vector3 horizontalVelocity)
    {
        if (Native.Api.CharacterSetMoveVelocity == null)
        {
            return false;
        }
        return Native.Api.CharacterSetMoveVelocity(
            entity.Id, horizontalVelocity.X, horizontalVelocity.Y, horizontalVelocity.Z) != 0;
    }

    /// <summary>接地していれば次の固定ステップで上向き初速 jumpSpeed(m/s)を与える。未結線は false。</summary>
    public static unsafe bool Jump(Entity entity, float jumpSpeed)
    {
        if (Native.Api.CharacterJump == null)
        {
            return false;
        }
        return Native.Api.CharacterJump(entity.Id, jumpSpeed) != 0;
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
}
