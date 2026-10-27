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
/// ビュー(ローカルプレイヤーのビューポート 1 つ)。値は番号だけを包む。<see cref="Main"/> = プレイヤー 0(<c>default</c> も同じ)。
/// <see cref="Exists"/> = カメラの添付がそのビューを作ったか(今は View 0 だけが自動で作られる)。<see cref="Camera"/> の操作は在るビューだけ、
/// <see cref="Screen"/> のフェードは描画側がそのビューのフェードを持つときだけ効き、どちらも効かないビューへの操作は例外
/// (GameplayScriptingModel.md §7.4)。在るかどうかが状況で変わる呼び手は、状態を変える前に <see cref="Exists"/> で確かめる。
/// </summary>
public readonly record struct View(int Index)
{
    /// <summary>メインのビュー(プレイヤー 0)。</summary>
    public static View Main => default;

    /// <summary>ローカルプレイヤーのビュー(番号 = ローカルプレイヤー番号)。</summary>
    public static View ForPlayer(int localPlayerIndex) =>
        localPlayerIndex >= 0 ? new View(localPlayerIndex) : throw new ArgumentOutOfRangeException(nameof(localPlayerIndex));

    /// <summary>このビューが在るか(カメラの添付が作ったビューか)。</summary>
    public unsafe bool Exists
    {
        get
        {
            Native.Require(Native.Api.CameraViewExists != null, "CameraViewExists");
            return Native.Api.CameraViewExists(Index) != 0;
        }
    }

    internal InvalidOperationException Missing(string operation) =>
        new($"{operation}: ビュー {Index} が無い(カメラの添付が作っていない。在るかは View.Exists)。");
}

/// <summary>
/// 見え方の先読み 1 件(<see cref="Camera.TryPrefetchTarget"/> の結果。値はチケットだけを包む)。<see cref="State"/> が
/// <see cref="CameraPrefetchState.Waiting"/> 以外になれば終端。使わなくなったら <see cref="Cancel"/>(冪等)。
/// </summary>
public readonly record struct CameraPrefetch(uint Ticket)
{
    /// <summary>今の状態(終端したもの・取り消したものは終端の値のまま)。</summary>
    public unsafe CameraPrefetchState State
    {
        get
        {
            Native.Require(Native.Api.CameraGetPrefetchState != null, "CameraGetPrefetchState");
            return (CameraPrefetchState)Native.Api.CameraGetPrefetchState(Ticket);
        }
    }

    /// <summary>先読みを打ち切る(要求を返す)。終端済みに呼んでも何もしない。</summary>
    public unsafe void Cancel()
    {
        Native.Require(Native.Api.CameraCancelPrefetch != null, "CameraCancelPrefetch");
        Native.Api.CameraCancelPrefetch(Ticket);
    }
}

/// <summary>
/// 「今どのカメラ Entity を映すか」を指示するサービス(ビューへの操作なので静的サービス。C++ CameraDirector への 1:1 委譲。
/// Docs/Design/CameraModel.md §12: エンジン本体は薄い Director、Rig/優先度/選択器は上位パッケージ)。
/// ゲームロジックは判断だけを持ち、ブレンドの時計・割込み・source 消失・履歴リセットは Director の契約。
/// 対象は CameraComponent を持つ Entity(姿勢は sibling の Transform)。指示が無い間は最初の
/// CameraComponent が自動で選ばれる。呼び出しはゲームスレッド(Update 位相)。適用は同フレームの
/// LateUpdate(描画前)。blendSeconds&lt;=0 はカット(テンポラル履歴がリセットされる)。
/// 在らないビューへの操作は例外(<see cref="View.Exists"/>)。
/// </summary>
public static class Camera
{
    /// <summary>映すカメラ Entity を指定する。同じ Entity の再指定は再遷移しない。無効・破棄済みの目標は引数の誤り(例外)。</summary>
    public static unsafe void SetTarget(Entity target, float blendSeconds = 0.0f,
        CameraBlendCurve curve = CameraBlendCurve.SmoothStep, View view = default)
    {
        Native.Require(Native.Api.CameraSetTarget != null, "CameraSetTarget");
        RequireTarget(target, nameof(SetTarget));
        if (Native.Api.CameraSetTarget(view.Index, target.Id, blendSeconds, (int)curve) == 0)
        {
            throw view.Missing(nameof(SetTarget));
        }
    }

    /// <summary>明示指定を外し、自動選択(最初の CameraComponent)へ戻す。</summary>
    public static unsafe void ClearTarget(float blendSeconds = 0.0f,
        CameraBlendCurve curve = CameraBlendCurve.SmoothStep, View view = default)
    {
        Native.Require(Native.Api.CameraClearTarget != null, "CameraClearTarget");
        if (Native.Api.CameraClearTarget(view.Index, blendSeconds, (int)curve) == 0)
        {
            throw view.Missing(nameof(ClearTarget));
        }
    }

    /// <summary>
    /// 次のショットのカメラ Entity の今の姿勢で、見え方のテクスチャを先読みする(切り替える前に揃える)。揃った(か失敗・時間切れ)ら
    /// カットする。<paramref name="maxWaitSeconds"/> を過ぎると必ず終端になる(待ち続けない)。
    /// 出せないのは普通に起きる(描画の無い実行・目標にカメラが無い)ので false。在らないビューは例外。
    /// </summary>
    public static unsafe bool TryPrefetchTarget(Entity target, out CameraPrefetch prefetch, float maxWaitSeconds = 2.0f,
        View view = default)
    {
        Native.Require(Native.Api.CameraPrefetchTarget != null, "CameraPrefetchTarget");
        RequireTarget(target, nameof(TryPrefetchTarget));
        if (!view.Exists)
        {
            throw view.Missing(nameof(TryPrefetchTarget));
        }
        uint ticket = Native.Api.CameraPrefetchTarget(view.Index, target.Id, maxWaitSeconds);
        prefetch = new CameraPrefetch(ticket);
        return ticket != 0;
    }

    // 目標は生きた Entity であること(無効・破棄済みは引数の誤り。黙って自動選択へ落とさない。GameplayScriptingModel.md §7.3)。
    private static void RequireTarget(Entity target, string operation)
    {
        if (!target.IsAlive)
        {
            throw new ArgumentException($"Camera.{operation}: 目標 {target} が無効か破棄済み。", nameof(target));
        }
    }

    /// <summary>明示の不連続(テレポート等)。進行中のブレンドを捨てて即着地し、テンポラル履歴をリセットする。</summary>
    public static unsafe void Cut(View view = default)
    {
        Native.Require(Native.Api.CameraCut != null, "CameraCut");
        if (Native.Api.CameraCut(view.Index) == 0)
        {
            throw view.Missing(nameof(Cut));
        }
    }
}
