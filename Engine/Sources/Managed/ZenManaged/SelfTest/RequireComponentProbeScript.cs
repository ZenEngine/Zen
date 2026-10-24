namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: [RequireComponent&lt;T&gt;] の自動追加を境界越しに検証する。
/// 素のエンティティへ本スクリプトを attach すると、PointLightComponent(native)が自動追加され、
/// さらに C++ 側の ZNCLASS(RequireComponent = TransformComponent) がカスケードして Transform も生える
/// (C# 宣言 → native 追加 → C++ 宣言の 2 段連鎖の端から端の証明)。
/// </summary>
[Component]
[RequireComponent<PointLightComponent>]
public sealed class RequireComponentProbeScript : Component
{
    public override void OnAddedToWorld()
    {
        // 要求はライフサイクル前に解決済みの契約——ここで既に居るはず。観測は C++ 側テストが行う。
        if (Entity.GetComponent<PointLightComponent>() is { } light)
        {
            light.Intensity = 777.0f; // 「解決済みの実体へ書けた」ことのマーカー
        }
    }
}
