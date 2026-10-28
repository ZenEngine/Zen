namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests の ScriptSpringArmTest)用: 同じ Entity の <see cref="SpringArm"/> にラグを入れる
/// (スクリプトのプロパティを C++ のテストから直接は書けないので、付けた瞬間に設定する)。遮蔽 probe は切る。
/// </summary>
[Component]
public sealed class SpringArmLagProbeScript : Component
{
    public override void OnBeginSimulation()
    {
        if (Entity.GetComponent<SpringArm>() is { } arm)
        {
            arm.EnableCameraLag = true;
            arm.CameraLagSpeed = 10.0f;
            arm.DoCollisionTest = false;
        }
    }
}
