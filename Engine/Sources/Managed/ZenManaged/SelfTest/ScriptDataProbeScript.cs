using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>ScriptingTests / ScriptDataTest 用の ScriptData(継承で登録される=属性なし)。</summary>
public class ProbeDefinition : ScriptData
{
    [ZnProperty] public int Count = 1;
    [ZnProperty] public string Label = "";
    [ZnProperty] public SubclassOf<SubclassProbeRoot> Kind;
}

/// <summary>中間の抽象(作れない)。</summary>
public abstract class ProbeDefinitionBase : ScriptData
{
    [ZnProperty] public float Scale = 1.0f;
}

[CreateMenu("Tests/Derived Probe Definition")]
public sealed class DerivedProbeDefinition : ProbeDefinitionBase
{
    [ZnProperty] public int Extra = 3;
}

/// <summary>
/// ヘッドレステスト用: ScriptDataRef から読んだインスタンスを transform に焼く。
/// position = (Count, Label が "hello" なら 1, 2 回の Load が同じインスタンスなら 1)、scale = (1 + Kind が Leaf に解決, 1, 1)。
/// </summary>
[Component]
public sealed class ScriptDataProbeScript : Component
{
    [ZnProperty] public ScriptDataRef<ProbeDefinition> Data;

    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;
        ProbeDefinition? definition = Data.Load();
        if (definition == null)
        {
            Entity.SetLocalTransform(new Vector3(-1.0f, 0.0f, 0.0f), Quaternion.Identity, Vector3.One);
            return;
        }
        float shared = ReferenceEquals(definition, Data.Load()) ? 1.0f : 0.0f;
        float kind = definition.Kind.Resolve() == typeof(SubclassProbeLeaf) ? 1.0f : 0.0f;
        Entity.SetLocalTransform(new Vector3(definition.Count, definition.Label == "hello" ? 1.0f : 0.0f, shared),
            Quaternion.Identity, new Vector3(1.0f + kind, 1.0f, 1.0f));
    }
}
