using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: ワールド姿勢の読み口(<see cref="Entity.GetWorldTransform"/>)を実 CoreCLR 経由で一巡する。
/// 物理で動く Entity の Transform は固定ステップの間を補間した値(Docs/Design/PhysicsDisplayInterpolation.md §3.4)で、
/// <see cref="CharacterControllerComponent.TryGetState"/> は固定ステップの結果のまま。テスト側が床+CharacterControllerComponent 付き "char-player" を
/// 歩かせておく契約。本スクリプトは**別エンティティ**(reporter)に付け、毎 Update で
/// 自分の X = Transform(ワールド)の X、Y = 物理の位置の X、Z = 読めたフラグ(1 = Transform / 2 = 物理)を書く。
/// </summary>
[Component]
public sealed class DisplayPoseProbeScript : Component
{
    [Update]
    internal void Update(in TickContext context)
    {
        Entity player = World.Find("char-player");
        float shownX = 0.0f;
        float physicsX = 0.0f;
        int flags = 0;
        if (player.GetWorldTransform(out Vector3 shown, out _))
        {
            flags |= 1;
            shownX = shown.X;
        }
        if (player.GetComponent<CharacterControllerComponent>() is { } character && character.TryGetState(out CharacterState state))
        {
            flags |= 2;
            physicsX = state.Position.X;
        }
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(shownX, physicsX, flags), rotation, scale);
        }
    }
}
