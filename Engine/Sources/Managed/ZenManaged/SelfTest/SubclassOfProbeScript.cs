using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>ScriptingTests / ScriptSubclassOfTest 用: 型参照の候補階層の根。</summary>
[SubclassRoot]
public class SubclassProbeRoot
{
}

/// <summary>作れない中間(schema では constructible:false)。</summary>
public abstract class SubclassProbeAbstract : SubclassProbeRoot
{
}

[FormerName("ZenManaged.SelfTest.SubclassProbeOldLeaf")] // 旧名で保存された型参照も引ける
public class SubclassProbeLeaf : SubclassProbeAbstract
{
}

/// <summary>ScriptingTests / ScriptSubclassOfTest 用: 旧名でアタッチされても改名後の型として動く(position.X = 7)。</summary>
[Component, FormerName("ZenManaged.SelfTest.OldFormerNameProbe")]
public sealed class FormerNameProbeScript : Component
{
    [Update]
    internal void Update(in TickContext context)
        => Entity.SetLocalTransform(new Vector3(7.0f, 0.0f, 0.0f), Quaternion.Identity, Vector3.One);
}

/// <summary>
/// ヘッドレステスト用: <see cref="SubclassOf{T}"/> フィールドへ ZTFS の型名が適用され、名前から型を引けることを
/// transform に焼く。position = (Choice が Leaf に解決, Choice から作ったインスタンスが Leaf, Choices の数×10 + 解決できた数)、
/// scale = (1 + Narrow が解決できない, 1 + Of&lt;Leaf&gt;() の保存名が完全名, 1 + 抽象は解決できるが作れない)。
/// </summary>
[Component]
public sealed class SubclassOfProbeScript : Component
{
    [ZnProperty] public SubclassOf<SubclassProbeRoot> Choice;
    [ZnProperty] public List<SubclassOf<SubclassProbeRoot>> Choices = new();
    [ZnProperty] public SubclassOf<SubclassProbeLeaf> Narrow; // 根の名前を入れる = 派生でないので解決しない

    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;
        float resolved = Choice.Resolve() == typeof(SubclassProbeLeaf) ? 1.0f : 0.0f;
        float created = Choice.CreateInstance() is SubclassProbeLeaf ? 1.0f : 0.0f;
        float list = Choices.Count * 10 + Choices.Count(static c => c.Resolve() != null);
        float narrow = Narrow.Resolve() == null && !Narrow.IsEmpty ? 1.0f : 0.0f;
        float canonical = SubclassOf<SubclassProbeRoot>.Of<SubclassProbeLeaf>().TypeName == typeof(SubclassProbeLeaf).FullName ? 1.0f : 0.0f;
        var abstractRef = new SubclassOf<SubclassProbeRoot>(typeof(SubclassProbeAbstract).FullName);
        float abstractOk = abstractRef.Resolve() == typeof(SubclassProbeAbstract) && abstractRef.CreateInstance() == null ? 1.0f : 0.0f;
        Entity.SetLocalTransform(new Vector3(resolved, created, list), Quaternion.Identity,
            new Vector3(1.0f + narrow, 1.0f + canonical, 1.0f + abstractOk));
    }
}
