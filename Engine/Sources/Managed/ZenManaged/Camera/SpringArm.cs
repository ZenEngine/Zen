using System.Numerics;

namespace ZenManaged;

/// <summary>
/// スプリングアーム(カメラブーム。Docs/Design/SpringArm.md)。**カメラの Entity に付ける**同梱スクリプト。
/// 根元(<see cref="Pivot"/>。無効なら親 Entity)のワールド姿勢 + <see cref="TargetOffset"/> から後方(根元の +Z)へ
/// <see cref="TargetArmLength"/> 伸ばした先端 + <see cref="SocketOffset"/>(アーム空間)に、この Entity を置く。
/// 遮蔽物があれば球スイープ(<see cref="Physics.CastSphere"/>。相手の応答が Block のボディだけ)で手前へ引き寄せ、位置/向きのラグで
/// 滑らかに追従する。描画の直前(PreRender。CameraDirector が視点を確定する前)に 1 回置く。
/// 親の回転を継がない軸(<see cref="InheritPitch"/> / <see cref="InheritYaw"/> / <see cref="InheritRoll"/> = false)は根元の
/// **ローカル**回転のその軸を使う(オイラー ZXY 分解。ジンバル付近では値が飛び得る)。
/// この Entity に親がいれば親のローカル座標で書く(親のスケールは直接の親の分だけ割り戻す)。
/// </summary>
[Component, AddComponentMenu("Camera/Spring Arm")]
public sealed partial class SpringArm : Component // partial = private の [Update] をジェネレータが呼ぶためのサンク先
{
    /// <summary>アームの根元(追う相手)。無効なら、この Entity の親。</summary>
    [ZnProperty] public Entity Pivot;

    /// <summary>ブームの長さ(m)。</summary>
    [ZnProperty] public float TargetArmLength = 3.0f;

    /// <summary>先端へ足すアーム空間のオフセット(肩越し = X)。</summary>
    [ZnProperty] public Vector3 SocketOffset;

    /// <summary>根元へ足すワールド空間のオフセット。</summary>
    [ZnProperty] public Vector3 TargetOffset;

    /// <summary>遮蔽物の球スイープを行うか。</summary>
    [ZnProperty] public bool DoCollisionTest = true;

    /// <summary>球スイープの半径(m)。</summary>
    [ZnProperty] public float ProbeSize = 0.12f;

    /// <summary>球スイープのトレースチャネル(既定 Camera。相手の応答が Block のボディだけに当たる。CollisionChannels.md)。</summary>
    [ZnProperty] public CollisionChannel ProbeChannel = CollisionChannel.Camera;

    /// <summary>根元の位置を指数減衰で遅らせる。</summary>
    [ZnProperty] public bool EnableCameraLag;
    /// <summary>位置のラグの速さ(1/秒。0 以下 = 即追従)。</summary>
    [ZnProperty] public float CameraLagSpeed = 10.0f;
    /// <summary>遅れの最大距離(m。0 = 無制限)。</summary>
    [ZnProperty] public float CameraLagMaxDistance;

    /// <summary>アームの向きを遅らせる。</summary>
    [ZnProperty] public bool EnableCameraRotationLag;
    /// <summary>向きのラグの速さ(1/秒。0 以下 = 即追従)。</summary>
    [ZnProperty] public float CameraRotationLagSpeed = 10.0f;

    [ZnProperty] public bool InheritPitch = true;
    [ZnProperty] public bool InheritYaw = true;
    [ZnProperty] public bool InheritRoll = true;

    private const float PositionEpsilon = 1.0e-5f;
    private const float RotationEpsilon = 1.0e-6f;

    private Vector3 _laggedOrigin;
    private Quaternion _laggedRotation = Quaternion.Identity;
    private bool _initialized;

    /// <summary>ラグの状態を捨てる(次の評価で根元へスナップ)。やり直しやワープの直後に。</summary>
    public void ResetLag() => _initialized = false;

    /// <summary>指数減衰の追従率(1 − e^(−speed·dt))。speed ≤ 0 = 即追従。dt ≤ 0 = 据え置き。</summary>
    public static float LagAlpha(float speed, float deltaSeconds)
    {
        if (speed <= 0.0f)
        {
            return 1.0f;
        }
        return deltaSeconds <= 0.0f ? 0.0f : 1.0f - MathF.Exp(-speed * deltaSeconds);
    }

    [Update(UpdatePhase.PreRender)]
    private void Place(in TickContext context)
    {
        Entity pivot = Pivot.IsValid ? Pivot : Entity.Parent;
        if (!pivot.IsValid || !pivot.GetWorldTransform(out Vector3 pivotPosition, out Quaternion pivotRotation))
        {
            return;
        }
        Quaternion pivotLocalRotation = pivotRotation;
        if (!(InheritPitch && InheritYaw && InheritRoll) && pivot.GetLocalTransform(out _, out Quaternion local, out _))
        {
            pivotLocalRotation = local;
        }

        // 1. 根元と向き(ラグはワールド空間で。初回はスナップ)。
        Vector3 targetOrigin = pivotPosition + TargetOffset;
        Quaternion targetRotation = ResolveArmRotation(pivotRotation, pivotLocalRotation);
        if (!_initialized)
        {
            _laggedOrigin = targetOrigin;
            _laggedRotation = targetRotation;
            _initialized = true;
        }
        float dt = context.DeltaSeconds;
        Vector3 origin = targetOrigin;
        if (EnableCameraLag)
        {
            origin = Vector3.Lerp(_laggedOrigin, targetOrigin, LagAlpha(CameraLagSpeed, dt));
            if (CameraLagMaxDistance > 0.0f)
            {
                Vector3 lag = origin - targetOrigin;
                float distance = lag.Length();
                if (distance > CameraLagMaxDistance)
                {
                    origin = targetOrigin + lag * (CameraLagMaxDistance / distance);
                }
            }
        }
        Quaternion rotation = targetRotation;
        if (EnableCameraRotationLag)
        {
            rotation = Quaternion.Normalize(Quaternion.Lerp(_laggedRotation, targetRotation, LagAlpha(CameraRotationLagSpeed, dt)));
        }
        _laggedOrigin = origin;
        _laggedRotation = rotation;

        // 2. 先端 = 根元から後方(+Z)へ長さぶん + アーム空間の SocketOffset。
        Vector3 back = Vector3.Transform(Vector3.UnitZ, rotation);
        Vector3 endpoint = origin + back * TargetArmLength + Vector3.Transform(SocketOffset, rotation);

        // 3. 遮蔽物: 根元 → 先端へ球をスイープし、当たれば手前へ(ProbeChannel に Block で応答するボディだけ)。
        if (DoCollisionTest && ProbeSize > 0.0f)
        {
            Vector3 sweep = endpoint - origin;
            float distance = sweep.Length();
            if (distance > PositionEpsilon
                && Physics.CastSphere(origin, ProbeSize, sweep / distance, distance, out PhysicsHit hit, ProbeChannel))
            {
                endpoint = origin + sweep * hit.Fraction; // 球の中心が止まる位置(表面から ProbeSize ぶん手前)
            }
        }

        // 4. 置く(親がいれば親のローカルへ。スケールは自分のまま)。変化が無ければ書かない(描画の flush を毎フレーム起こさない)。
        if (!Entity.GetLocalTransform(out Vector3 currentPosition, out Quaternion currentRotation, out Vector3 scale))
        {
            return;
        }
        Vector3 position = endpoint;
        Entity parent = Entity.Parent;
        if (parent.IsValid && parent.GetWorldTransform(out Vector3 parentPosition, out Quaternion parentRotation))
        {
            Quaternion inverse = Quaternion.Inverse(parentRotation);
            position = Vector3.Transform(endpoint - parentPosition, inverse);
            if (parent.GetLocalTransform(out _, out _, out Vector3 parentScale))
            {
                position = new Vector3(
                    parentScale.X != 0.0f ? position.X / parentScale.X : position.X,
                    parentScale.Y != 0.0f ? position.Y / parentScale.Y : position.Y,
                    parentScale.Z != 0.0f ? position.Z / parentScale.Z : position.Z);
            }
            rotation = Quaternion.Normalize(inverse * rotation);
        }
        if (Vector3.DistanceSquared(currentPosition, position) <= PositionEpsilon * PositionEpsilon
            && MathF.Abs(Quaternion.Dot(currentRotation, rotation)) >= 1.0f - RotationEpsilon)
        {
            return;
        }
        Entity.SetLocalTransform(position, rotation, scale);
    }

    /// <summary>親を継ぐ軸はワールド回転、継がない軸は根元のローカル回転(オイラー ZXY 分解で混ぜる)。</summary>
    private Quaternion ResolveArmRotation(in Quaternion world, in Quaternion local)
    {
        if (InheritPitch && InheritYaw && InheritRoll)
        {
            return world;
        }
        Vector3 worldEuler = ToEulerZXY(world); // x = pitch / y = yaw / z = roll
        Vector3 localEuler = ToEulerZXY(local);
        return FromEulerZXY(
            InheritPitch ? worldEuler.X : localEuler.X,
            InheritYaw ? worldEuler.Y : localEuler.Y,
            InheritRoll ? worldEuler.Z : localEuler.Z);
    }

    /// <summary>C++ の Quaternion::ToEulerZXYEx と同じ分解(外部回転 Z → X → Y)。</summary>
    internal static Vector3 ToEulerZXY(in Quaternion q)
    {
        float sx = 2.0f * (q.X * q.W - q.Y * q.Z);
        float ww = q.W * q.W;
        if (MathF.Abs(sx) < 0.99999f)
        {
            return new Vector3(
                MathF.Asin(sx),
                MathF.Atan2(2.0f * (q.X * q.Z + q.Y * q.W), 2.0f * (ww + q.Z * q.Z) - 1.0f),
                MathF.Atan2(2.0f * (q.X * q.Y + q.Z * q.W), 2.0f * (ww + q.Y * q.Y) - 1.0f));
        }
        return new Vector3(
            MathF.Asin(sx),
            MathF.Atan2(2.0f * (q.Y * q.W - q.X * q.Z), 2.0f * (ww + q.X * q.X) - 1.0f),
            0.0f);
    }

    /// <summary>C++ の Quaternion::FromEulerZXYEx と同じ合成。</summary>
    internal static Quaternion FromEulerZXY(float x, float y, float z)
    {
        (float sx, float cx) = MathF.SinCos(x * 0.5f);
        (float sy, float cy) = MathF.SinCos(y * 0.5f);
        (float sz, float cz) = MathF.SinCos(z * 0.5f);
        return new Quaternion(
            cx * sy * sz + sx * cy * cz,
            cx * sy * cz - sx * cy * sz,
            cx * cy * sz - sx * sy * cz,
            sx * sy * sz + cx * cy * cz);
    }
}
