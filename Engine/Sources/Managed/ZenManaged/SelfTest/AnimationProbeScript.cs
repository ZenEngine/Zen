using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: Animation Controller 境界(Play/Stop/SetRate/GetStatus)を
/// 実 CoreCLR 経由で一巡する。テスト側が "anim-target"(SkinnedMeshComponent 付き)と
/// WorldAnimationAttachment を用意しておく契約。結果はビットフラグとして自分の X へ書く
/// (C++ 側が期待値 127 を検証する)。クリップ Guid は未解決参照でよい(Play はハンドル即返し)。
/// </summary>
[Component]
public sealed class AnimationProbeScript : Component
{
    public static readonly SoftResourceRef<AnimClip> ClipRef = new() { Low = 0xA711, High = 0x1 };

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

        // 1: Play がハンドルを即返しする。
        var request = new AnimPlayRequest
        {
            Clip = ClipRef, Loop = true, Rate = 2.0f, Fade = 0.25f, Priority = 5, StartTime = 0.5f,
        };
        AnimPlaybackHandle first = Animation.Play(target, request);
        if (first.IsValid)
        {
            flags |= 1;
        }

        // 2: GetStatus が発行値を返す(適用前=startTime/rate をそのまま観測)。
        AnimPlaybackStatus status = Animation.GetStatus(first);
        if (status.Playing && MathF.Abs(status.Rate - 2.0f) < 1e-4f && MathF.Abs(status.Time - 0.5f) < 1e-4f)
        {
            flags |= 2;
        }

        // 4: 低 priority の Play は無視(無効ハンドル・現行は生存)。
        request.Priority = 1;
        AnimPlaybackHandle low = Animation.Play(target, request);
        if (!low.IsValid && Animation.IsPlaying(first))
        {
            flags |= 4;
        }

        // 8: 同等以上の priority は置換(旧ハンドルは stale)。
        request.Priority = 9;
        AnimPlaybackHandle second = Animation.Play(target, request);
        if (second.IsValid && !Animation.IsPlaying(first) && Animation.IsPlaying(second))
        {
            flags |= 8;
        }

        // 16: SetRate が GetStatus に反映される。
        Animation.SetRate(second, 0.25f);
        if (MathF.Abs(Animation.GetStatus(second).Rate - 0.25f) < 1e-4f)
        {
            flags |= 16;
        }

        // 32: Stop でハンドルが stale になる(以後の操作は no-op)。
        Animation.Stop(second, 0.1f);
        if (!Animation.IsPlaying(second))
        {
            flags |= 32;
        }

        // 64: 存在しない entity への Play は無効ハンドル。
        AnimPlaybackHandle none = Animation.Play(new Entity(0), request);
        if (!none.IsValid)
        {
            flags |= 64;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }
}
