namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 生成された型付きコンポーネントアクセサ(NativeComponents.g.cs)を
/// 境界越しに実行し、fieldId/typeId(FNV-1a32)とレイアウトが C++ 側と一致していることを検証する。
/// 毎 Update で: PointLight の Intensity += 100 / ReflectionProbe の Shape=Box / StaticMesh の Mesh=固定 Guid。
/// </summary>
public sealed class ComponentAccessProbeScript : ZScript
{
    public override void OnUpdate(float deltaSeconds)
    {
        PointLightComponent light = Entity.GetComponent<PointLightComponent>();
        if (light.IsValid)
        {
            light.Intensity += 100.0f;
        }

        ReflectionProbeComponent probe = Entity.GetComponent<ReflectionProbeComponent>();
        if (probe.IsValid)
        {
            probe.Shape = ReflectionProbeShape.Box;
            probe.BoxExtents = new System.Numerics.Vector3(7.0f, 8.0f, 9.0f);
        }

        StaticMeshComponent mesh = Entity.GetComponent<StaticMeshComponent>();
        if (mesh.IsValid && !mesh.Mesh.IsValid)
        {
            mesh.Mesh = new ResourceRef { Low = 0xAB, High = 0xCD };
        }
    }
}
