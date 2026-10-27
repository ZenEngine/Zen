using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: ブレンドスペースの再生の境界(PlayBlendSpace / SetBlendParameter。
/// Docs/Design/AnimBlendSpace.md §5)を実 CoreCLR 経由で一巡する。テスト側が "anim-target"(SkinnedMeshComponent 付き)と
/// WorldAnimationAttachment を用意しておく契約。結果はビットフラグとして自分の X へ書く(C++ 側が期待値 31 を検証する)。
/// 資産 Guid は未解決参照でよい(再生はハンドル即返し・解決は Gather)。
/// </summary>
[Component]
public sealed class BlendSpaceProbeScript : Component
{
    public static readonly ResAnimBlendSpace BlendSpaceRef = new(0xB5B5, 0x1);
    public static readonly ResourceId<ResAnimClip> ClipRef = new() { Low = 0xA711, High = 0x1 };

    private bool _done;

    [Update]
    internal void Update(in TickContext context)
    {
        if (_done)
        {
            return;
        }
        _done = true;

        SkinnedMeshComponent mesh = World.Find("anim-target").GetComponent<SkinnedMeshComponent>()!;
        int flags = 0;

        // 1: PlayBlendSpace がハンドルを即返しし、状態は再生中(位相の初期値 0)。
        AnimPlaybackHandle blend = mesh.PlayBlendSpace(
            new AnimBlendSpacePlayRequest { BlendSpace = BlendSpaceRef, Parameter = 1.5f, Priority = 3 });
        AnimPlaybackStatus status = blend.Status;
        if (blend.IsValid && blend.IsBlendSpace && status.Playing && status.Time == 0.0f && MathF.Abs(status.Rate - 1.0f) < 1e-4f)
        {
            flags |= 1;
        }

        // 2: 資産が未設定の要求は引数の誤り(例外。native を呼ばない = 現行の再生は続く)。
        try
        {
            _ = mesh.PlayBlendSpace(new AnimBlendSpacePlayRequest());
        }
        catch (ArgumentException)
        {
            if (blend.IsPlaying)
            {
                flags |= 2;
            }
        }

        // 4: SetBlendParameter は生きたハンドルで true で、native の目標値が変わる(初期値 1.5 → 4.0)。無効なハンドルは false。
        if (MathF.Abs(blend.Status.BlendParameter - 1.5f) < 1e-4f && blend.SetBlendParameter(4.0f)
            && MathF.Abs(blend.Status.BlendParameter - 4.0f) < 1e-4f && !default(AnimPlaybackHandle).SetBlendParameter(1.0f))
        {
            flags |= 4;
        }

        // 8: クリップの Play と同じ priority の規則(同等以上で置換 = 旧ハンドルは終わる)。終わったブレンドへの値の変更は false。
        AnimPlaybackHandle clip = mesh.PlayAnimation(new AnimPlayRequest { Clip = ClipRef, Loop = true, Priority = 3 });
        if (clip.IsValid && !blend.IsPlaying && !blend.SetBlendParameter(2.0f))
        {
            flags |= 8;
        }

        // 16: クリップのハンドルへの SetBlendParameter は種類の違うハンドル(例外。再生は続く)→ Stop で終わる。
        bool rejected = false;
        try
        {
            _ = clip.SetBlendParameter(2.0f);
        }
        catch (InvalidOperationException)
        {
            rejected = true;
        }
        bool stillPlaying = clip.IsPlaying;
        clip.Stop();
        if (rejected && stillPlaying && !clip.IsPlaying)
        {
            flags |= 16;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }
}
