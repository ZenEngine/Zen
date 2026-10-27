using System.Numerics;

namespace ZenManaged.SelfTest;

/// <summary>
/// ヘッドレステスト(ScriptingTests)用: ClipMarker → AnimEventRecord → Dispatcher → C#(§3-6)の
/// 往復を検証する。テスト側が同じ Guid(Low=0xA71E)の procedural AnimClip(duration=1s・
/// マーカー {0xBEEF, 0.5s})+骨格/スキンメッシュを登録し、Update+PreRender を回す契約。
/// 初回 Update で Play し、以後毎フレーム PollEvents(前フレーム評価の発火が見える)。
/// 結果は自分の transform へ書く: X=ビットフラグ(1=ハンドル/2=受信/4=内容一致)、Y=受信総数。
/// </summary>
[Component]
public sealed class AnimationEventProbeScript : Component
{
    public static readonly ResourceId<ResAnimClip> ClipRef = new() { Low = 0xA71E, High = 0x1 };
    public const ulong MarkerHash = 0xBEEF;

    private AnimPlaybackHandle _handle;
    private bool _started;
    private int _received;
    private bool _detailOk;
    private int _flags;

    [Update]
    internal void Update(in TickContext context)
    {
        if (!_started)
        {
            _started = true;
            _handle = Entity.GetComponent<SkinnedMeshComponent>()!.PlayAnimation(new AnimPlayRequest { Clip = ClipRef, Loop = true, Rate = 1.0f });
            if (_handle.IsValid)
            {
                _flags |= 1;
            }
            return;
        }

        Span<AnimEvent> events = stackalloc AnimEvent[8];
        int count = _handle.PollEvents(events, out bool truncated);
        if (truncated)
        {
            _detailOk = false; // 1 フレームの発火は 1 件の想定。切り捨ては取りこぼし
        }
        for (int i = 0; i < count; i++)
        {
            _received++;
            if (events[i].MarkerHash == MarkerHash
                && MathF.Abs(events[i].ClipTime - 0.5f) < 1e-3f
                && MathF.Abs(events[i].Weight - 1.0f) < 1e-3f)
            {
                _detailOk = true;
            }
        }
        if (_received > 0)
        {
            _flags |= 2;
            if (_detailOk)
            {
                _flags |= 4;
            }
        }

        if (Entity.GetLocalTransform(out _, out Quaternion rotation, out Vector3 scale))
        {
            Entity.SetLocalTransform(new Vector3(_flags, _received, 0.0f), rotation, scale);
        }
    }
}
