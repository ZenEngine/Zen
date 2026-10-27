using System.Numerics;

namespace ZenManaged;

/// <summary>
/// 剛体の物理の状態を読む口(生成ラッパーに足す。ゲームスレッド専用)。
/// <see cref="Entity.GetWorldTransform"/> が「画面に出ている姿勢」(固定ステップの間を補間した値。最大 1 歩遅れ)なのに対し、
/// ここは**最新の固定ステップの結果**(物理の真実。Docs/Design/PhysicsDisplayInterpolation.md §3.4)。
/// 判定・追跡・ネットワークの同期はこちら、見た目の追従(カメラ・エフェクト)は Transform を読む。
/// </summary>
public sealed partial class RigidBodyComponent
{
    /// <summary>
    /// 物理の位置・回転(ワールド)。まだ読めない(物理が World に無い・形の部品が無い・Static コライダーだけ・個体が外れた)は false。
    /// </summary>
    public unsafe bool TryGetPose(out Vector3 position, out Quaternion rotation)
    {
        Native.Require(Native.Api.RigidBodyGetPose != null, "RigidBodyGetPose");
        position = default;
        rotation = Quaternion.Identity;
        if (!IsValid)
        {
            return false;
        }
        float* pos = stackalloc float[3];
        float* rot = stackalloc float[4];
        if (Native.Api.RigidBodyGetPose(Entity.Id, pos, rot) == 0)
        {
            return false;
        }
        position = new Vector3(pos[0], pos[1], pos[2]);
        rotation = new Quaternion(rot[0], rot[1], rot[2], rot[3]);
        return true;
    }
}
