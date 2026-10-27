using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 剛体の物理の姿勢の読み口(<see cref="RigidBodyPhysics.TryGetPose"/>)を実 CoreCLR 経由で一巡する。
/// テスト側が Dynamic の剛体 "rigid-box" を落としておく契約。本スクリプトは**別エンティティ**(reporter)に付け、毎 Update で
/// 自分の X = Transform(ワールド)の Y、Y = 物理の位置の Y、Z = 読めたフラグ(1 = Transform / 2 = 物理)を書く。
/// </summary>
[Component]
public sealed class RigidBodyPoseProbeScript : Component
{
    [Update]
    internal void Update(in TickContext context)
    {
        Entity box = World.Find("rigid-box");
        float shownY = 0.0f;
        float physicsY = 0.0f;
        int flags = 0;
        if (box.GetWorldTransform(out Vector3 shown, out _))
        {
            flags |= 1;
            shownY = shown.Y;
        }
        if (box.GetComponent<RigidBodyComponent>() is { } rigidBody && rigidBody.TryGetPose(out Vector3 physics, out _))
        {
            flags |= 2;
            physicsY = physics.Y;
        }
        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(shownY, physicsY, flags), rotation, scale);
        }
    }
}
