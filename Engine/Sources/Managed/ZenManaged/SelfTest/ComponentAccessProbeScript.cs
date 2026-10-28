namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: 生成された型付きコンポーネントアクセサ(NativeComponents.g.cs)を
/// 境界越しに実行し、fieldId/typeId(FNV-1a32)とレイアウトが C++ 側と一致していることを検証する。
/// 毎 Update で: PointLight の Intensity += 100 / ReflectionProbe の Shape=Box / StaticMesh の Mesh=固定 Guid。
/// </summary>
[Component]
public sealed class ComponentAccessProbeScript : Component
{
    [Update]
    internal void Update(in TickContext context)
    {
        if (Entity.GetComponent<PointLightComponent>() is { } light)
        {
            light.Intensity += 100.0f;
        }

        // 統一 API の多相一致: 基底 LightComponent で問い合わせ、PointLight 実体の基底フィールドへ書く
        // (C++ 側が light->GetColor() で観測=class 継承の写しが機能している証明)。
        if (Entity.GetComponent<LightComponent>() is { } anyLight)
        {
            anyLight.Color = new Color(0.25f, 0.5f, 0.75f, 1.0f);
        }

        if (Entity.GetComponent<ReflectionProbeComponent>() is { } probe)
        {
            probe.Shape = ReflectionProbeShape.Box;
            // X = EnumerateComponents() の個数(native 4: Transform/PointLight/Probe/StaticMesh + managed 1: 自分)。
            // C++ 側が BoxExtents.X == 5 を確認=統一列挙が両 backend を数えている証明。
            probe.BoxExtents = new System.Numerics.Vector3(Entity.EnumerateComponents().Count(), 8.0f, 9.0f);
        }

        if (Entity.GetComponent<StaticMeshComponent>() is { } mesh && !mesh.Mesh.IsValid)
        {
            mesh.Mesh = new ResourceRef { Low = 0xAB, High = 0xCD };
        }
    }
}
