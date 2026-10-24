using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: Character 境界(SetMoveVelocity/GroundState/IsGrounded)を
/// 実 CoreCLR 経由で一巡する。テスト側が床+CharacterControllerComponent 付き "char-player" を
/// 用意して接地まで整定させておく契約。本スクリプトは**別エンティティ**(reporter)に付け、
/// 結果ビットフラグを自分の X へ書く(player の transform は物理の書き戻しが正本のため触らない)。
/// 期待値 15 = 1(SetMoveVelocity 成功)| 2(GroundState 読める)| 4(OnGround)| 8(未結線は false)。
/// ジャンプの消費検証は C++ 側(PhysicsTests)が持つため、ここでは境界の成否のみ。
/// </summary>
[Component]
public sealed class CharacterProbeScript : Component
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

        Entity player = World.Find("char-player");
        int flags = 0;
        if (Character.SetMoveVelocity(player, new Vector3(2.0f, 0.0f, 0.0f)))
        {
            flags |= 1; // 以後の固定ステップで +X 2 m/s(C++ 側が移動量を検証)
        }
        if (Character.TryGetGroundState(player, out CharacterGroundState state))
        {
            flags |= 2;
            if (state == CharacterGroundState.OnGround && Character.IsGrounded(player))
            {
                flags |= 4;
            }
        }
        if (!Character.SetMoveVelocity(new Entity(0), Vector3.Zero))
        {
            flags |= 8; // 未結線 entity は false
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }
}
