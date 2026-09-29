namespace ZenManaged;

/// <summary>見え方の先読みの状態(C++ zen::ViewPrefetchStatus と値一致)。Waiting 以外は終端。</summary>
public enum CameraPrefetchState
{
    Unknown = 0,
    Waiting,
    Ready,
    Degraded,  // 待つものは無いが失敗がある(予算・読み出し)= 粗いまま進む
    TimedOut,  // 上限を過ぎた
    Cancelled,
}

/// <summary>視点切替のブレンド曲線(C++ zen::CameraBlendCurve と値一致)。</summary>
public enum CameraBlendCurve
{
    Linear = 0,
    SmoothStep,
    EaseIn,  // ゆっくり出て速く着く
    EaseOut, // 速く出てゆっくり着く
}

/// <summary>
/// 「今どのカメラ Entity を映すか」を指示するサービス(C++ CameraDirector への 1:1 委譲。
/// Docs/Design/CameraModel.md §12: エンジン本体は薄い Director、Rig/優先度/選択器は上位パッケージ)。
/// ゲームロジックは判断だけを持ち、ブレンドの時計・割込み・source 消失・履歴リセットは Director の契約。
/// 対象は CameraComponent を持つ Entity(姿勢は sibling の Transform)。指示が無い間は最初の
/// CameraComponent が自動で選ばれる。呼び出しはゲームスレッド(Update 位相)。適用は同フレームの
/// LateUpdate(描画前)。blendSeconds&lt;=0 はカット(テンポラル履歴がリセットされる)。
/// </summary>
public static class Camera
{
    /// <summary>メイン View(プレイヤー 0 のビューポート)。</summary>
    public const int MainView = 0;

    /// <summary>映すカメラ Entity を指定する。同じ Entity の再指定は再遷移しない。未結線(添付なし)は false。</summary>
    public static unsafe bool SetTarget(Entity entity, float blendSeconds = 0.0f,
        CameraBlendCurve curve = CameraBlendCurve.SmoothStep, int view = MainView)
    {
        if (Native.Api.CameraSetTarget == null)
        {
            return false;
        }
        return Native.Api.CameraSetTarget(view, entity.Id, blendSeconds, (int)curve) != 0;
    }

    /// <summary>明示指定を外し、自動選択(最初の CameraComponent)へ戻す。</summary>
    public static unsafe bool ClearTarget(float blendSeconds = 0.0f,
        CameraBlendCurve curve = CameraBlendCurve.SmoothStep, int view = MainView)
    {
        if (Native.Api.CameraClearTarget == null)
        {
            return false;
        }
        return Native.Api.CameraClearTarget(view, blendSeconds, (int)curve) != 0;
    }

    /// <summary>
    /// 次のショットのカメラ Entity の今の姿勢で、見え方のテクスチャを先読みする(切り替える前に揃える)。戻り値のチケットで
    /// <see cref="GetPrefetchState"/> を聞き、揃った(か失敗・時間切れ)らカットする。<paramref name="maxWaitSeconds"/> を
    /// 過ぎると必ず終端になる(待ち続けない)。使わなくなったら <see cref="CancelPrefetch"/>。出せなければ 0。
    /// </summary>
    public static unsafe uint PrefetchTarget(Entity entity, float maxWaitSeconds = 2.0f, int view = MainView)
    {
        if (Native.Api.CameraPrefetchTarget == null)
        {
            return 0;
        }
        return Native.Api.CameraPrefetchTarget(view, entity.Id, maxWaitSeconds);
    }

    /// <summary>先読みの状態(<see cref="CameraPrefetchState.Waiting"/> 以外は終端)。</summary>
    public static unsafe CameraPrefetchState GetPrefetchState(uint ticket)
    {
        if (Native.Api.CameraGetPrefetchState == null)
        {
            return CameraPrefetchState.Unknown;
        }
        return (CameraPrefetchState)Native.Api.CameraGetPrefetchState(ticket);
    }

    /// <summary>先読みを打ち切る(要求を返す)。終端済み・無効は何もしない。</summary>
    public static unsafe void CancelPrefetch(uint ticket)
    {
        if (Native.Api.CameraCancelPrefetch != null)
        {
            Native.Api.CameraCancelPrefetch(ticket);
        }
    }

    /// <summary>明示の不連続(テレポート等)。進行中のブレンドを捨てて即着地し、テンポラル履歴をリセットする。</summary>
    public static unsafe bool Cut(int view = MainView)
    {
        if (Native.Api.CameraCut == null)
        {
            return false;
        }
        return Native.Api.CameraCut(view) != 0;
    }
}
