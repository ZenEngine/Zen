namespace ZenManaged;

/// <summary>
/// アニメーションの再生 1 件のハンドル(C++ AnimPlaybackHandle = slot_map_key64 の raw と、再生源の種類を運ぶ**値型**)。
/// 作るのは <see cref="SkinnedMeshComponent.PlayAnimation"/> / <see cref="SkinnedMeshComponent.PlayBlendSpace"/>。
/// 状態の真実は native 側(世代付き台帳)にあり、再生は「もう終わっている」ことが普通にある(停止・上位 priority での置換・
/// Entity の破棄)。終わらせる操作(<see cref="Stop"/>)は冪等、値を変える操作は終わった再生では false(GameplayScriptingModel.md §7.3)。
/// 値型なのでホットリロード(collectible ALC)を跨いでも壊れない(GC ハンドルやデリゲートを持たない)。
/// </summary>
public readonly struct AnimPlaybackHandle : IEquatable<AnimPlaybackHandle>
{
    internal AnimPlaybackHandle(ulong raw, bool isBlendSpace)
    {
        Raw = raw;
        IsBlendSpace = isBlendSpace;
    }

    /// <summary>C++ slot_map_key64 の生値(世代+index)。0 = 無効(再生が受け付けられなかった)。</summary>
    public ulong Raw { get; }

    /// <summary>ブレンドスペースの再生か(false = クリップの再生)。</summary>
    public bool IsBlendSpace { get; }

    /// <summary>再生が受け付けられたハンドルか(終わったかどうかは <see cref="IsPlaying"/>)。</summary>
    public bool IsValid => Raw != 0;

    /// <summary>再生状態(終わった・無効なハンドルは Playing=false の既定値)。</summary>
    public unsafe AnimPlaybackStatus Status
    {
        get
        {
            Native.Require(Native.Api.AnimGetStatus != null, "AnimGetStatus");
            if (!IsValid)
            {
                return default;
            }
            float time = 0.0f;
            float rate = 0.0f;
            int fading = 0;
            float blendParameter = 0.0f;
            int playing = Native.Api.AnimGetStatus(Raw, &time, &rate, &fading, &blendParameter);
            return playing != 0
                ? new AnimPlaybackStatus { Playing = true, Time = time, Rate = rate, Fading = fading != 0, BlendParameter = blendParameter }
                : default;
        }
    }

    /// <summary>再生が生きているか(停止・置換・Entity の破棄で false)。</summary>
    public bool IsPlaying => Status.Playing;

    /// <summary>停止(fadeOut&gt;0 は既定クリップ / バインドポーズへのクロスフェード)。終わった・無効なハンドルでは何もしない。</summary>
    public unsafe void Stop(float fadeOut = 0.0f)
    {
        Native.Require(Native.Api.AnimStop != null, "AnimStop");
        if (IsValid)
        {
            Native.Api.AnimStop(Raw, fadeOut);
        }
    }

    /// <summary>再生レートを変える。終わった再生では false。</summary>
    public unsafe bool SetRate(float rate)
    {
        Native.Require(Native.Api.AnimSetRate != null, "AnimSetRate");
        if (!IsPlaying)
        {
            return false;
        }
        Native.Api.AnimSetRate(Raw, rate);
        return true;
    }

    /// <summary>
    /// ブレンドスペースの軸の値(目標値)を変える。資産に追従の時定数があれば評価で滑らかに近づく。毎フレーム呼んでよい
    /// (境界横断 1 回・native は値を置くだけ)。終わった再生では false。クリップの再生のハンドルは引数の誤り(例外)。
    /// </summary>
    public unsafe bool SetBlendParameter(float value)
    {
        Native.Require(Native.Api.AnimSetBlendParameter != null, "AnimSetBlendParameter");
        if (IsValid && !IsBlendSpace)
        {
            throw new InvalidOperationException("AnimPlaybackHandle.SetBlendParameter: クリップの再生のハンドル(ブレンドスペースの再生ではない)。");
        }
        if (!IsPlaying)
        {
            return false;
        }
        Native.Api.AnimSetBlendParameter(Raw, value);
        return true;
    }

    /// <summary>
    /// ClipMarker のイベントを受け取る(§3-6 Dispatcher)。直近の評価(**前フレーム**の PreRender)の発火を buffer へ書き、書いた個数を返す。
    /// buffer に入りきらなかったら <paramref name="truncated"/> = true(残りは捨てられる。次の評価までは同じ発火が native に残る)。
    /// pull 型: ロジックは自分の [Update] 内で状態をポーリングする宣言モデルと整合し(コールバック再入なし)、async は ZnTask.WaitUntil で待てる。
    /// </summary>
    public unsafe int PollEvents(Span<AnimEvent> buffer, out bool truncated)
    {
        Native.Require(Native.Api.AnimPollEvents != null, "AnimPollEvents");
        if (buffer.IsEmpty)
        {
            throw new ArgumentException("AnimPlaybackHandle.PollEvents: buffer が空(切り捨てを伝えられない)。", nameof(buffer));
        }
        truncated = false;
        if (!IsValid)
        {
            return 0;
        }
        int capacity = Math.Min(buffer.Length, 256); // stackalloc 上限(1 フレームの発火数として十分)
        ulong* hashes = stackalloc ulong[capacity];
        float* times = stackalloc float[capacity];
        float* weights = stackalloc float[capacity];
        int total = Native.Api.AnimPollEvents(Raw, hashes, times, weights, capacity); // 戻り = 全部で何件あったか(v47)
        int count = Math.Min(total, capacity);
        for (int i = 0; i < count; i++)
        {
            buffer[i] = new AnimEvent(hashes[i], times[i], weights[i]);
        }
        truncated = total > count;
        return count;
    }

    public bool Equals(AnimPlaybackHandle other) => Raw == other.Raw;
    public override bool Equals(object? obj) => obj is AnimPlaybackHandle other && Equals(other);
    public override int GetHashCode() => Raw.GetHashCode();
    public override string ToString() => $"AnimPlaybackHandle({Raw:x16})";
}

/// <summary>
/// Play コマンド 1 件(C++ AnimPlayRequest のミラー)。C# Update 位相で発行し、native の Gather
/// (PreRender)が適用する=遅延適用。Clip は AssetId 参照(未ロードでよい。解決/Prefetch は native)。
/// Priority の意味論は最小(AnimationModel.md §2-11): 同一 entity の現行再生より低い Play は
/// 無視(無効ハンドル)、同等以上は置換(旧ハンドル stale)。
/// </summary>
public struct AnimPlayRequest
{
    public ResourceId<ResAnimClip> Clip;
    public bool Loop;
    public float Rate;
    public float Fade;      // クロスフェード秒(0=即切替)
    public int Priority;
    public float StartTime; // クリップ秒(再生開始オフセット)

    public AnimPlayRequest() => Rate = 1.0f;
}

/// <summary>
/// ブレンドスペースの再生要求(Docs/Design/AnimBlendSpace.md §5)。ハンドル・Priority・フェードの意味はクリップの
/// <see cref="AnimPlayRequest"/> と同じ。Parameter は軸の値の初期値(以後は <see cref="AnimPlaybackHandle.SetBlendParameter"/>)。
/// </summary>
public struct AnimBlendSpacePlayRequest
{
    public ResAnimBlendSpace BlendSpace;
    public float Parameter;
    public bool Loop;
    public float Rate;
    public float Fade;      // クロスフェード秒(0=即切替)
    public int Priority;

    public AnimBlendSpacePlayRequest()
    {
        Loop = true;
        Rate = 1.0f;
    }
}

/// <summary>再生状態(C++ AnimPlaybackStatus のミラー。stale ハンドルは Playing=false の既定値)。</summary>
public readonly struct AnimPlaybackStatus
{
    public bool Playing { get; init; }
    public float Time { get; init; }
    public float Rate { get; init; }
    public bool Fading { get; init; }
    /// <summary>ブレンドスペースの再生の軸の目標値(<see cref="AnimPlaybackHandle.SetBlendParameter"/> の値。クリップの再生は 0)。</summary>
    public float BlendParameter { get; init; }
}

/// <summary>
/// ClipMarker 発火 1 件(C++ AnimEventRecord のミラー)。名前はハッシュのみ運ぶ(FNV-1a 64)。
/// </summary>
public readonly struct AnimEvent
{
    public readonly ulong MarkerHash;
    public readonly float ClipTime; // 発火時刻(クリップ秒)
    public readonly float Weight;   // 発火時のアクティブ側ブレンド重み

    internal AnimEvent(ulong markerHash, float clipTime, float weight)
    {
        MarkerHash = markerHash;
        ClipTime = clipTime;
        Weight = weight;
    }
}

/// <summary>
/// スキンメッシュの再生の入口(AnimationModel.md §2-3。再生の器 = スキンメッシュなので、その部品のメソッド。GameplayScriptingModel.md §7.1)。
/// 遅延適用: 呼んだらハンドルを即返し、native の Gather(PreRender)が適用する。呼び出しはゲームスレッド(Update 位相)から。
/// 再生が受け付けられないことは普通にある(同じ Entity の現行の再生より priority が低い・World にアニメの添付が無い)= 無効なハンドル。
/// 個体が外れた・資産参照が無効なのは例外。
/// </summary>
public sealed partial class SkinnedMeshComponent
{
    /// <summary>
    /// クリップを再生する。既定クリップ(AnimationComponent)より常に優先し、現行の再生とは Priority で置換を判定する。
    /// フェード指定でクロスフェード(フェード中の割り込みも snapshot 経由でポップしない)。
    /// </summary>
    public unsafe AnimPlaybackHandle PlayAnimation(in AnimPlayRequest request)
    {
        Native.Require(Native.Api.AnimPlay != null, "AnimPlay");
        if (!request.Clip.IsValid)
        {
            throw new ArgumentException("SkinnedMeshComponent.PlayAnimation: Clip が無効。", nameof(request));
        }
        RequireAlive(nameof(PlayAnimation));
        ulong raw = Native.Api.AnimPlay(Entity.Id, request.Clip.Low, request.Clip.High,
            request.Loop ? 1 : 0, request.Rate, request.Fade, request.Priority, request.StartTime);
        return new AnimPlaybackHandle(raw, isBlendSpace: false);
    }

    /// <summary>
    /// ブレンドスペースを再生する。資産とサンプルのクリップが揃うまでは現行の再生を続ける。
    /// クリップの再生と同じハンドル(Stop / SetRate / Priority / フェード)で、<see cref="AnimPlaybackStatus.Time"/> は位相(1 周 = 1.0)になる。
    /// </summary>
    public unsafe AnimPlaybackHandle PlayBlendSpace(in AnimBlendSpacePlayRequest request)
    {
        Native.Require(Native.Api.AnimPlayBlendSpace != null, "AnimPlayBlendSpace");
        if (!request.BlendSpace.IsValid)
        {
            throw new ArgumentException("SkinnedMeshComponent.PlayBlendSpace: BlendSpace が無効。", nameof(request));
        }
        RequireAlive(nameof(PlayBlendSpace));
        ulong raw = Native.Api.AnimPlayBlendSpace(Entity.Id, request.BlendSpace.Low, request.BlendSpace.High,
            request.Parameter, request.Loop ? 1 : 0, request.Rate, request.Fade, request.Priority);
        return new AnimPlaybackHandle(raw, isBlendSpace: true);
    }

    private void RequireAlive(string operation)
    {
        if (!IsValid)
        {
            throw new InvalidOperationException($"SkinnedMeshComponent.{operation}: {Entity} の SkinnedMeshComponent が外れている。");
        }
    }
}
