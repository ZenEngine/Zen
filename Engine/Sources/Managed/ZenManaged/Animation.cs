namespace ZenManaged;

/// <summary>
/// アニメーション再生ハンドル(C++ AnimPlaybackHandle=slot_map_key64 の raw をそのまま運ぶ**値型**)。
/// 状態の真実は native 側(世代付き台帳)にあり、stale(Stop 済み・上位 priority で置換済み・
/// entity 破棄済み)なハンドルへの操作は全て no-op。値型なのでホットリロード(collectible ALC)を
/// 跨いでも壊れない(GC ハンドルやデリゲートを持たない)。
/// </summary>
public readonly struct AnimPlaybackHandle : IEquatable<AnimPlaybackHandle>
{
    /// <summary>C++ slot_map_key64 の生値(世代+index)。0 = 無効。</summary>
    public ulong Raw { get; init; }

    public bool IsValid => Raw != 0;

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
/// <see cref="AnimPlayRequest"/> と同じ。Parameter は軸の値の初期値(以後は <see cref="Animation.SetBlendParameter"/>)。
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
/// アニメーション再生の Controller 契約(AnimationModel.md §2-3)。Component のミューテーションではなく
/// サービス呼び出し=native の WorldAnimationAttachment へ委譲する。呼び出しはゲームスレッド
/// (Update 位相)から。エンジン未接続(ヘッドレス)や attachment 未登録時は無効ハンドル/no-op。
/// </summary>
public static class Animation
{
    /// <summary>
    /// クリップ再生(ハンドル即返し・適用は次の Gather)。既定クリップ(AnimationComponent)より
    /// 常に優先し、現行の Play とは Priority で置換判定する。フェード指定でクロスフェード
    /// (フェード中の割り込みも snapshot 経由でポップしない)。
    /// </summary>
    public static unsafe AnimPlaybackHandle Play(Entity entity, in AnimPlayRequest request)
    {
        if (Native.Api.AnimPlay == null)
        {
            return default;
        }
        ulong raw = Native.Api.AnimPlay(entity.Id, request.Clip.Low, request.Clip.High,
            request.Loop ? 1 : 0, request.Rate, request.Fade, request.Priority, request.StartTime);
        return new AnimPlaybackHandle { Raw = raw };
    }

    /// <summary>
    /// ブレンドスペースの再生(ハンドル即返し・適用は次の Gather)。資産とサンプルのクリップが揃うまでは現行の再生を続ける。
    /// クリップの <see cref="Play"/> と同じハンドルで、Stop / SetRate / Priority / フェード(snapshot 経由)も共通。
    /// <see cref="AnimPlaybackStatus.Time"/> は位相(1 周 = 1.0)になる。
    /// </summary>
    public static unsafe AnimPlaybackHandle PlayBlendSpace(Entity entity, in AnimBlendSpacePlayRequest request)
    {
        if (Native.Api.AnimPlayBlendSpace == null || !request.BlendSpace.IsValid)
        {
            return default;
        }
        ulong raw = Native.Api.AnimPlayBlendSpace(entity.Id, request.BlendSpace.Low, request.BlendSpace.High,
            request.Parameter, request.Loop ? 1 : 0, request.Rate, request.Fade, request.Priority);
        return new AnimPlaybackHandle { Raw = raw };
    }

    /// <summary>
    /// ブレンドスペースの軸の値(目標値)を更新する。資産に追従の時定数があれば評価で滑らかに近づく。
    /// stale・クリップ再生のハンドルは no-op。毎フレーム呼んでよい(境界横断 1 回・native は値を置くだけ)。
    /// </summary>
    public static unsafe void SetBlendParameter(AnimPlaybackHandle handle, float value)
    {
        if (Native.Api.AnimSetBlendParameter != null && handle.IsValid)
        {
            Native.Api.AnimSetBlendParameter(handle.Raw, value);
        }
    }

    /// <summary>停止(fadeOut>0 は既定クリップ/バインドポーズへのクロスフェード)。stale は no-op。</summary>
    public static unsafe void Stop(AnimPlaybackHandle handle, float fadeOut = 0.0f)
    {
        if (Native.Api.AnimStop != null && handle.IsValid)
        {
            Native.Api.AnimStop(handle.Raw, fadeOut);
        }
    }

    /// <summary>再生レート変更(stale は no-op)。</summary>
    public static unsafe void SetRate(AnimPlaybackHandle handle, float rate)
    {
        if (Native.Api.AnimSetRate != null && handle.IsValid)
        {
            Native.Api.AnimSetRate(handle.Raw, rate);
        }
    }

    /// <summary>再生状態(stale は Playing=false の既定値)。</summary>
    public static unsafe AnimPlaybackStatus GetStatus(AnimPlaybackHandle handle)
    {
        if (Native.Api.AnimGetStatus == null || !handle.IsValid)
        {
            return default;
        }
        float time = 0.0f;
        float rate = 0.0f;
        int fading = 0;
        int playing = Native.Api.AnimGetStatus(handle.Raw, &time, &rate, &fading);
        return playing != 0
            ? new AnimPlaybackStatus { Playing = true, Time = time, Rate = rate, Fading = fading != 0 }
            : default;
    }

    /// <summary>ハンドルが生きているか(停止・置換・entity 破棄で false)。</summary>
    public static bool IsPlaying(AnimPlaybackHandle handle) => GetStatus(handle).Playing;

    /// <summary>
    /// ClipMarker イベントの pull(§3-6 Dispatcher)。直近評価(**前フレーム** PreRender)の発火を
    /// buffer へ書き、実個数を返す(超過分は切り捨て。バッファは次の評価まで native 側に保持)。
    /// pull 型を採用: ロジックは自分の [Update] 内で状態をポーリングする宣言モデルと整合し
    /// (コールバック再入なし・境界横断は呼んだときだけ)、async は ZnTask.WaitUntil で待てる。
    /// </summary>
    public static unsafe int PollEvents(AnimPlaybackHandle handle, Span<AnimEvent> buffer)
    {
        if (Native.Api.AnimPollEvents == null || !handle.IsValid || buffer.IsEmpty)
        {
            return 0;
        }
        int capacity = Math.Min(buffer.Length, 256); // stackalloc 上限(1 フレームの発火数として十分)
        ulong* hashes = stackalloc ulong[capacity];
        float* times = stackalloc float[capacity];
        float* weights = stackalloc float[capacity];
        int count = Native.Api.AnimPollEvents(handle.Raw, hashes, times, weights, capacity);
        for (int i = 0; i < count; i++)
        {
            buffer[i] = new AnimEvent(hashes[i], times[i], weights[i]);
        }
        return count;
    }
}
