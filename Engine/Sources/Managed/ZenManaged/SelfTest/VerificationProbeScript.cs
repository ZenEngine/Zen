using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ScriptingTests / ScriptVerificationLoopTest 用(Docs/Design/GameVerificationLoop.md)。tick ごとに
/// <list type="bullet">
///   <item>[SimState] の Counter を +1、ゲームプレイ用乱数("probe" ストリーム)を 1 回引いて Rng に足す(ハッシュ対象)。</item>
///   <item>見た目用乱数を tick 数だけ余分に引く(ゲームプレイ側の列に影響しないことの確認)。</item>
///   <item>アクション "Probe"(Axis1D)の値 × Speed だけ X へ進む(input.inject / PlayTestContext.Inject の確認)。</item>
/// </list>
/// </summary>
[Component]
public sealed partial class VerificationProbeScript : Component
{
    [ZnProperty] public float Speed = 1.0f;

    [SimState] public int Counter;
    [SimState] public float Rng;
    [Inspectable] public string Phase = "idle";
    [Inspectable] public ulong LastTick;

    private ZnRandom? _stream;

    [Update(UpdatePhase.Update)]
    private void Step(in TickContext context)
    {
        _stream ??= ZnRandom.Gameplay.Derive("probe");
        Counter++;
        Rng += _stream.NextFloat();
        for (int i = 0; i < Counter; ++i)
        {
            ZnRandom.Visual.Next32(); // 見た目側は何回引いてもゲームプレイ側に影響しない
        }
        LastTick = ZTime.Tick;
        Phase = Counter % 2 == 0 ? "even" : "odd";
        float axis = Input.GetAction("Probe").Value.X;
        if (axis != 0.0f && Entity.GetLocalTransform(out Vector3 p, out Quaternion q, out Vector3 s))
        {
            Entity.SetLocalTransform(new Vector3(p.X + axis * Speed, p.Y, p.Z), q, s);
        }
    }

    /// <summary>"Probe" を 5 tick 注入して、その後の X を計測するシナリオ(playtest.run の往復の確認)。</summary>
    [PlayTest("selftest.probe", Description = "Inject Probe=1 for 5 ticks and measure the probe's X")]
    public static async ZnTask Run(PlayTestContext ctx)
    {
        Entity probe = ctx.RequireEntity("probe");
        if (!probe.IsValid)
        {
            return;
        }
        float startX = PlayTestContext.Position(probe).X;
        ctx.Inject(0, "Probe", new Vector3(1.0f, 0.0f, 0.0f), holdTicks: 5);
        await ctx.Ticks(6);
        ctx.Measure("deltaX", PlayTestContext.Position(probe).X - startX, tolerance: 0.001);
        ctx.Measure("ticks", (double)(ZTime.Tick - ctx.StartTick));
    }
}
