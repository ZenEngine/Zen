using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: アニメの再生の境界(SkinnedMeshComponent.PlayAnimation / AnimPlaybackHandle)を
/// 実 CoreCLR 経由で一巡する。テスト側が "anim-target"(SkinnedMeshComponent 付き)と
/// WorldAnimationAttachment を用意しておく契約。結果はビットフラグとして自分の X へ書く
/// (C++ 側が期待値 127 を検証する)。クリップ Guid は未解決参照でよい(Play はハンドル即返し)。
/// </summary>
[Component]
public sealed class AnimationProbeScript : Component
{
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

        // 1: Play がハンドルを即返しする。
        var request = new AnimPlayRequest
        {
            Clip = ClipRef, Loop = true, Rate = 2.0f, Fade = 0.25f, Priority = 5, StartTime = 0.5f,
        };
        AnimPlaybackHandle first = mesh.PlayAnimation(request);
        if (first.IsValid)
        {
            flags |= 1;
        }

        // 2: Status が発行値を返す(適用前=startTime/rate をそのまま観測)。
        AnimPlaybackStatus status = first.Status;
        if (status.Playing && MathF.Abs(status.Rate - 2.0f) < 1e-4f && MathF.Abs(status.Time - 0.5f) < 1e-4f)
        {
            flags |= 2;
        }

        // 4: 低 priority の Play は無視(無効ハンドル・現行は生存)。
        request.Priority = 1;
        AnimPlaybackHandle low = mesh.PlayAnimation(request);
        if (!low.IsValid && first.IsPlaying)
        {
            flags |= 4;
        }

        // 8: 同等以上の priority は置換(旧ハンドルは stale)。
        request.Priority = 9;
        AnimPlaybackHandle second = mesh.PlayAnimation(request);
        if (second.IsValid && !first.IsPlaying && second.IsPlaying)
        {
            flags |= 8;
        }

        // 16: SetRate が Status に反映される(生きている再生では true)。
        if (second.SetRate(0.25f) && MathF.Abs(second.Status.Rate - 0.25f) < 1e-4f)
        {
            flags |= 16;
        }

        // 32: Stop で終わる。終わった再生への Stop は冪等(例外にならない)、値の変更は false。
        second.Stop(0.1f);
        second.Stop();
        if (!second.IsPlaying && !second.SetRate(1.0f))
        {
            flags |= 32;
        }

        // 64: 無効なクリップの再生は引数の誤り(例外)。
        try
        {
            _ = mesh.PlayAnimation(new AnimPlayRequest());
        }
        catch (ArgumentException)
        {
            flags |= 64;
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(flags, 0.0f, 0.0f), rotation, scale);
        }
    }
}
