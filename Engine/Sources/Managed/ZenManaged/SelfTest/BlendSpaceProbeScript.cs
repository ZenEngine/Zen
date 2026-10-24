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

        Entity target = World.Find("anim-target");
        int flags = 0;

        // 1: PlayBlendSpace がハンドルを即返しし、状態は再生中(位相の初期値 0)。
        AnimPlaybackHandle blend = Animation.PlayBlendSpace(target,
            new AnimBlendSpacePlayRequest { BlendSpace = BlendSpaceRef, Parameter = 1.5f, Priority = 3 });
        AnimPlaybackStatus status = Animation.GetStatus(blend);
        if (blend.IsValid && status.Playing && status.Time == 0.0f && MathF.Abs(status.Rate - 1.0f) < 1e-4f)
        {
            flags |= 1;
        }

        // 2: 資産が未設定の要求は無効ハンドル(native を呼ばない)。
        if (!Animation.PlayBlendSpace(target, new AnimBlendSpacePlayRequest()).IsValid && Animation.IsPlaying(blend))
        {
            flags |= 2;
        }

        // 4: SetBlendParameter は生きたハンドルに効き、再生は続く(stale でもクリップのハンドルでも落ちない)。
        Animation.SetBlendParameter(blend, 4.0f);
        Animation.SetBlendParameter(default, 1.0f);
        if (Animation.IsPlaying(blend))
        {
            flags |= 4;
        }

        // 8: クリップの Play と同じ priority の規則(同等以上で置換 = 旧ハンドル stale)。
        AnimPlaybackHandle clip = Animation.Play(target, new AnimPlayRequest { Clip = ClipRef, Loop = true, Priority = 3 });
        if (clip.IsValid && !Animation.IsPlaying(blend))
        {
            flags |= 8;
        }

        // 16: クリップのハンドルへの SetBlendParameter は no-op(再生は続く)→ Stop で stale。
        Animation.SetBlendParameter(clip, 2.0f);
        bool stillPlaying = Animation.IsPlaying(clip);
        Animation.Stop(clip);
        if (stillPlaying && !Animation.IsPlaying(clip))
        {
            flags |= 16;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }
}
