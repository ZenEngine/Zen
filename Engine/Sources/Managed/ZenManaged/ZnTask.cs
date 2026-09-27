using System.Runtime.CompilerServices;

namespace ZenManaged;

/// <summary>
/// ゲームコード用の独自 awaitable(Unity Awaitable / UniTask の Zen 版)。System.Threading.Tasks を
/// ゲームの正道にしない理由: 壁時計 Delay・ThreadPool 再開・寿命が野良・確保が多い。ZnTask は
///  - **全てゲームスレッド**: 継続はスケジューラ直積みで再開(SyncContext 迂回)。ポンプは play 中のみ
///  - **位相契約**: NextFrame=Update 先頭 / NextFixedStep=固定ステップ冒頭 / NextPreRender=PreRender 冒頭
///    (いずれも同位相のスクリプトディスパッチ前)。Delay(ゲーム時間)/WaitUntil は Update 位相
///  - **寿命自動バインド**: 発行元スクリプトの detach / play 停止 / ホットリロードで自動キャンセル
///    (await 地点へ OperationCanceledException 注入=finally が走ってから連鎖完了する)
///  - **定常 zero-alloc**(v2): ノード・state machine box(runner)・promise を全てプール。
///    promise はバージョントークンで再利用を検証(二重 await/保存越し await は例外で即発覚)
/// 診断はコンソール `script.tasks`(発行元・待ち理由・経過フレーム)。
/// </summary>
[AsyncMethodBuilder(typeof(ZnTaskMethodBuilder))]
public readonly struct ZnTask
{
    internal readonly ZnTaskPromise? Promise; // null = 完了済み
    internal readonly ushort Version;

    internal ZnTask(ZnTaskPromise? promise, ushort version)
    {
        Promise = promise;
        Version = version;
    }

    public static ZnTask Completed => default;

    public ZnTaskAwaiter GetAwaiter() => new(Promise, Version);

    /// <summary>
    /// fire-and-forget の意図表明(await しない)。完了を消費して promise をプールへ返す。
    /// 例外はエラーログ、キャンセルは黙殺(寿命キャンセルの正常経路)。
    /// </summary>
    public void Forget()
    {
        ZnTaskPromise? promise = Promise;
        if (promise == null)
        {
            return;
        }
        ushort version = Version;
        if (promise.IsCompleted(version))
        {
            Consume(promise, version);
        }
        else
        {
            promise.RegisterContinuation(version, () => Consume(promise, version));
        }
    }

    private static void Consume(ZnTaskPromise promise, ushort version)
    {
        try
        {
            promise.GetResult(version);
        }
        catch (OperationCanceledException) { }
        catch (Exception e)
        {
            Native.LogError($"ZnTask faulted (Forget): {e}");
        }
    }

    /// <summary>次フレームの Update 先頭(スクリプトディスパッチ前)で再開する。</summary>
    public static PhaseSignalAwaitable NextFrame() => new(ZnTaskPhase.Update);

    /// <summary>次の固定ステップ冒頭(OnFixedUpdate ディスパッチ前)で再開する。重いフレームでは同一フレームに複数回来る。</summary>
    public static PhaseSignalAwaitable NextFixedStep() => new(ZnTaskPhase.FixedStep);

    /// <summary>次の PreRender(TickGroup::PreRender=OnLateUpdate ディスパッチ前)で再開する。カメラ追従等の最終調整用。</summary>
    public static PhaseSignalAwaitable NextPreRender() => new(ZnTaskPhase.PreRender);

    /// <summary>ゲーム時間で seconds 経過後に再開する(0 以下は次フレーム)。Update 位相。</summary>
    public static DelayAwaitable Delay(float seconds) => new(seconds);

    /// <summary>毎フレーム述語を評価し、真になったフレームで再開する(Update 位相)。述語の例外は await 地点へ伝播。</summary>
    public static WaitUntilAwaitable WaitUntil(Func<bool> predicate) => new(predicate);

    /// <summary>
    /// 全タスクの完了を待つ(全て終わるまで待ってから、最初の失敗/キャンセルを伝播)。
    /// 合成は明示操作なので少量の確保を許容する(ホットループで毎フレーム呼ぶものではない)。
    /// </summary>
    public static ZnTask WhenAll(params ZnTask[] tasks) => ZnTaskCombinators.WhenAll(tasks);

    /// <summary>最初に完了したタスクで再開する(残りは完了時に黙って消費される=promise 回収)。</summary>
    public static ZnTask WhenAny(params ZnTask[] tasks) => ZnTaskCombinators.WhenAny(tasks);

    /// <summary>完了済みの値タスク(確保なし=promise を経由しないインライン値)。</summary>
    public static ZnTask<T> FromResult<T>(T value) => new(value);
}

/// <summary>
/// 値を返す ZnTask(`async ZnTask&lt;T&gt;` メソッドの戻り値)。意味論・プール・寿命キャンセルは
/// void 版と同一で、GetResult が T を返す点だけが違う。完了済み値はインライン(promise 非経由=確保なし)。
/// </summary>
[AsyncMethodBuilder(typeof(ZnTaskMethodBuilder<>))]
public readonly struct ZnTask<T>
{
    internal readonly ZnTaskPromise<T>? Promise; // null = 完了済み(Result がインライン値)
    internal readonly ushort Version;
    internal readonly T? Result;

    internal ZnTask(ZnTaskPromise<T> promise, ushort version)
    {
        Promise = promise;
        Version = version;
        Result = default;
    }

    internal ZnTask(T value)
    {
        Promise = null;
        Version = 0;
        Result = value;
    }

    public ZnTaskAwaiter<T> GetAwaiter() => new(this);

    /// <summary>fire-and-forget(値は破棄)。例外はエラーログ、キャンセルは黙殺。</summary>
    public void Forget()
    {
        ZnTaskPromise<T>? promise = Promise;
        if (promise == null)
        {
            return;
        }
        ushort version = Version;
        if (promise.IsCompleted(version))
        {
            Consume(promise, version);
        }
        else
        {
            promise.RegisterContinuation(version, () => Consume(promise, version));
        }
    }

    private static void Consume(ZnTaskPromise<T> promise, ushort version)
    {
        try
        {
            _ = promise.GetResult(version);
        }
        catch (OperationCanceledException) { }
        catch (Exception e)
        {
            Native.LogError($"ZnTask<{typeof(T).Name}> faulted (Forget): {e}");
        }
    }
}

public readonly struct ZnTaskAwaiter<T> : INotifyCompletion
{
    private readonly ZnTask<T> _task;

    internal ZnTaskAwaiter(ZnTask<T> task) => _task = task;

    public bool IsCompleted => _task.Promise == null || _task.Promise.IsCompleted(_task.Version);

    public void OnCompleted(Action continuation)
    {
        if (_task.Promise == null)
        {
            continuation();
            return;
        }
        _task.Promise.RegisterContinuation(_task.Version, continuation);
    }

    public T GetResult() => _task.Promise == null ? _task.Result! : _task.Promise.GetResult(_task.Version);
}

/// <summary>値付き promise(型別プール+version トークン。void 版 ZnTaskPromise と同一の意味論)。</summary>
internal sealed class ZnTaskPromise<T>
{
    private enum Status : byte { Pending, Succeeded, Faulted, Canceled }

    private static readonly Stack<ZnTaskPromise<T>> Pool = new();

    private ushort _version;
    private Status _status;
    private Exception? _exception;
    private Action? _continuation;
    private T? _result;

    public ushort CurrentVersion => _version;

    public static ZnTaskPromise<T> Rent()
    {
        ZnTaskPromise<T> promise = Pool.Count > 0 ? Pool.Pop() : new ZnTaskPromise<T>();
        promise._status = Status.Pending;
        return promise;
    }

    private void ReturnToPool()
    {
        _version++;
        _exception = null;
        _continuation = null;
        _result = default;
        _status = Status.Pending;
        Pool.Push(this);
    }

    private void Validate(ushort version)
    {
        if (_version != version)
        {
            throw new InvalidOperationException(
                "ZnTask<T> の二重 await / 消費済みタスクへのアクセスです(ZnTask は 1 回だけ await できる)");
        }
    }

    public bool IsCompleted(ushort version)
    {
        Validate(version);
        return _status != Status.Pending;
    }

    public void RegisterContinuation(ushort version, Action continuation)
    {
        Validate(version);
        if (_status != Status.Pending)
        {
            continuation();
            return;
        }
        _continuation = continuation;
    }

    public T GetResult(ushort version)
    {
        Validate(version);
        if (_status == Status.Pending)
        {
            throw new InvalidOperationException("未完了の ZnTask<T> の GetResult(IsCompleted 前に呼ばれた)");
        }
        Status status = _status;
        Exception? exception = _exception;
        T? result = _result;
        ReturnToPool();
        if (status == Status.Faulted)
        {
            throw exception!;
        }
        if (status == Status.Canceled)
        {
            throw new OperationCanceledException();
        }
        return result!;
    }

    public void SetResult(T value)
    {
        _result = value;
        Complete(Status.Succeeded, null);
    }

    public void SetCanceled() => Complete(Status.Canceled, null);

    public void SetException(Exception exception) => Complete(Status.Faulted, exception);

    private void Complete(Status status, Exception? exception)
    {
        if (_status != Status.Pending)
        {
            return;
        }
        _status = status;
        _exception = exception;
        Action? continuation = _continuation;
        _continuation = null;
        if (continuation != null)
        {
            ZnTaskScheduler.InvokeOrDeferContinuation(continuation); // デバッグ Pause 中は次の進めるフレームへ
        }
        else if (status == Status.Faulted)
        {
            Native.LogError($"ZnTask<{typeof(T).Name}> faulted (unobserved): {exception}");
        }
    }
}

/// <summary>`async ZnTask&lt;T&gt;` メソッドのビルダー(void 版と同一構造。runner 共有)。</summary>
public struct ZnTaskMethodBuilder<T>
{
    private ZnTaskPromise<T>? _promise;
    private IZnTaskRunner? _runner;
    private ushort _version;

    public static ZnTaskMethodBuilder<T> Create() => default;

    public ZnTask<T> Task => new(_promise!, _version);

    public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        _promise = ZnTaskPromise<T>.Rent();
        _version = _promise.CurrentVersion;
        stateMachine.MoveNext();
    }

    public void SetStateMachine(IAsyncStateMachine stateMachine) { }

    public void SetResult(T result)
    {
        _runner?.RequestReturn();
        _promise!.SetResult(result);
    }

    public void SetException(Exception exception)
    {
        _runner?.RequestReturn();
        if (exception is OperationCanceledException)
        {
            _promise!.SetCanceled();
        }
        else
        {
            _promise!.SetException(exception);
        }
    }

    public void AwaitOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : INotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        awaiter.OnCompleted(EnsureRunner(ref stateMachine));
    }

    public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : ICriticalNotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        awaiter.UnsafeOnCompleted(EnsureRunner(ref stateMachine));
    }

    private Action EnsureRunner<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        if (_runner == null)
        {
            ZnTaskRunner<TStateMachine> runner = ZnTaskRunner<TStateMachine>.Rent();
            _runner = runner;              // 先に this(=state machine 内の builder)へ書く
            runner.Machine = stateMachine; // コピーが _runner/_promise を運ぶ(以後は runner 内で実行)
        }
        return _runner.MoveNextAction;
    }
}

/// <summary>ZnTask の再開位相(TickGroup と同じ意味論。スケジューラのポンプ点)。</summary>
public enum ZnTaskPhase : byte
{
    Update = 0,
    FixedStep = 1,
    PreRender = 2,
}

/// <summary>
/// ZnTask の完了状態(プール品)。バージョントークンで「返却後の再利用」を検証する:
/// ZnTask/awaiter は (promise, version) を持ち、GetResult で結果を消費した瞬間にプールへ返る
/// (version がインクリメントされ、古いトークンでのアクセスは例外=単一 await 契約の実行時検証)。
/// 完了は常にゲームスレッド上で起きる。
/// </summary>
internal sealed class ZnTaskPromise
{
    private enum Status : byte { Pending, Succeeded, Faulted, Canceled }

    private static readonly Stack<ZnTaskPromise> Pool = new();

    private ushort _version;
    private Status _status;
    private Exception? _exception;
    private Action? _continuation;

    public ushort CurrentVersion => _version;

    public static ZnTaskPromise Rent()
    {
        ZnTaskPromise promise = Pool.Count > 0 ? Pool.Pop() : new ZnTaskPromise();
        promise._status = Status.Pending;
        return promise;
    }

    private void ReturnToPool()
    {
        _version++; // 出回っているトークンを無効化(以後のアクセスは Validate で例外)
        _exception = null;
        _continuation = null;
        _status = Status.Pending;
        Pool.Push(this);
    }

    private void Validate(ushort version)
    {
        if (_version != version)
        {
            throw new InvalidOperationException(
                "ZnTask の二重 await / 消費済みタスクへのアクセスです(ZnTask は 1 回だけ await できる)");
        }
    }

    public bool IsCompleted(ushort version)
    {
        Validate(version);
        return _status != Status.Pending;
    }

    public void RegisterContinuation(ushort version, Action continuation)
    {
        Validate(version);
        if (_status != Status.Pending)
        {
            continuation();
            return;
        }
        _continuation = continuation;
    }

    /// <summary>結果を消費してプールへ返す(失敗は throw)。await の GetResult / Forget の消費経路。</summary>
    public void GetResult(ushort version)
    {
        Validate(version);
        if (_status == Status.Pending)
        {
            throw new InvalidOperationException("未完了の ZnTask の GetResult(IsCompleted 前に呼ばれた)");
        }
        Status status = _status;
        Exception? exception = _exception;
        ReturnToPool();
        if (status == Status.Faulted)
        {
            throw exception!;
        }
        if (status == Status.Canceled)
        {
            throw new OperationCanceledException();
        }
    }

    public void SetResult() => Complete(Status.Succeeded, null);

    public void SetCanceled() => Complete(Status.Canceled, null);

    public void SetException(Exception exception) => Complete(Status.Faulted, exception);

    private void Complete(Status status, Exception? exception)
    {
        if (_status != Status.Pending)
        {
            return;
        }
        _status = status;
        _exception = exception;
        Action? continuation = _continuation;
        _continuation = null;
        if (continuation != null)
        {
            ZnTaskScheduler.InvokeOrDeferContinuation(continuation); // デバッグ Pause 中は次の進めるフレームへ
        }
        else if (status == Status.Faulted)
        {
            // 誰も await/Forget していない失敗はここでしか観測できない(即ログ。後から await されれば通常伝播)。
            Native.LogError($"ZnTask faulted (unobserved): {exception}");
        }
    }
}

public readonly struct ZnTaskAwaiter : INotifyCompletion
{
    private readonly ZnTaskPromise? _promise;
    private readonly ushort _version;

    internal ZnTaskAwaiter(ZnTaskPromise? promise, ushort version)
    {
        _promise = promise;
        _version = version;
    }

    public bool IsCompleted => _promise == null || _promise.IsCompleted(_version);

    public void OnCompleted(Action continuation)
    {
        if (_promise == null)
        {
            continuation();
            return;
        }
        _promise.RegisterContinuation(_version, continuation);
    }

    public void GetResult() => _promise?.GetResult(_version);
}

// ===== async メソッドの実行体(pooled state machine box) =====

internal interface IZnTaskRunner
{
    Action MoveNextAction { get; }
    void RequestReturn();
}

/// <summary>
/// state machine の唯一の heap 置き場(型ごとにプール)。MoveNext デリゲートはコンストラクタで 1 回だけ
/// 作ってキャッシュ=中断ごとの box/デリゲート確保をゼロにする。返却はメソッド完了時
/// (SetResult/SetException が要求し、**MoveNext の実行が返ってから**実施 — 実行中の state machine を
/// 自分でゼロ化しない)。
/// </summary>
internal sealed class ZnTaskRunner<TStateMachine> : IZnTaskRunner where TStateMachine : IAsyncStateMachine
{
    private static readonly Stack<ZnTaskRunner<TStateMachine>> Pool = new();

    public TStateMachine Machine = default!;
    public Action MoveNextAction { get; }
    private bool _returnRequested;

    private ZnTaskRunner() => MoveNextAction = Run;

    public static ZnTaskRunner<TStateMachine> Rent()
        => Pool.Count > 0 ? Pool.Pop() : new ZnTaskRunner<TStateMachine>();

    private void Run()
    {
        Machine.MoveNext();
        if (_returnRequested)
        {
            _returnRequested = false;
            Machine = default!;
            Pool.Push(this);
        }
    }

    public void RequestReturn() => _returnRequested = true;
}

/// <summary>
/// `async ZnTask` メソッドのビルダー。中断時の box は型別プールの runner 1 個だけ:
/// **先に this._runner を設定してから** state machine を runner へコピーする(builder は state machine の
/// フィールドなので、コピーが runner 参照ごと運ばれ、以後の await はキャッシュ済みデリゲート登録のみ=確保ゼロ)。
/// promise の identity は Start で確定させる(以後のコピーが同じ promise を指す)。
/// </summary>
public struct ZnTaskMethodBuilder
{
    private ZnTaskPromise? _promise;
    private IZnTaskRunner? _runner;
    private ushort _version;

    public static ZnTaskMethodBuilder Create() => default;

    public ZnTask Task => new(_promise, _version);

    public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        _promise = ZnTaskPromise.Rent();
        _version = _promise.CurrentVersion;
        stateMachine.MoveNext();
    }

    public void SetStateMachine(IAsyncStateMachine stateMachine) { }

    public void SetResult()
    {
        _runner?.RequestReturn();
        _promise!.SetResult();
    }

    public void SetException(Exception exception)
    {
        _runner?.RequestReturn();
        if (exception is OperationCanceledException)
        {
            _promise!.SetCanceled(); // 寿命キャンセルの正常経路(エラーではない)
        }
        else
        {
            _promise!.SetException(exception);
        }
    }

    public void AwaitOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : INotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        awaiter.OnCompleted(EnsureRunner(ref stateMachine));
    }

    public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : ICriticalNotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        awaiter.UnsafeOnCompleted(EnsureRunner(ref stateMachine));
    }

    private Action EnsureRunner<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        if (_runner == null)
        {
            ZnTaskRunner<TStateMachine> runner = ZnTaskRunner<TStateMachine>.Rent();
            _runner = runner;              // 先に this(=state machine 内の builder)へ書く
            runner.Machine = stateMachine; // コピーが _runner/_promise を運ぶ(以後は runner 内で実行)
        }
        return _runner.MoveNextAction;
    }
}

// ===== プリミティブ awaitable(登録は ZnTaskScheduler へ) =====

public readonly struct PhaseSignalAwaitable
{
    private readonly ZnTaskPhase _phase;
    internal PhaseSignalAwaitable(ZnTaskPhase phase) => _phase = phase;
    public Awaiter GetAwaiter() => new(_phase);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly ZnTaskPhase _phase;
        internal Awaiter(ZnTaskPhase phase) => _phase = phase;
        public bool IsCompleted => false;
        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterSignal(_phase, continuation);
        public void GetResult() => ZnTaskScheduler.ThrowIfResumeInterrupted();
    }
}

public readonly struct DelayAwaitable
{
    private readonly float _seconds;
    public DelayAwaitable(float seconds) => _seconds = seconds;
    public Awaiter GetAwaiter() => new(_seconds);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly float _seconds;
        internal Awaiter(float seconds) => _seconds = seconds;
        public bool IsCompleted => false;
        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterDelay(_seconds, continuation);
        public void GetResult() => ZnTaskScheduler.ThrowIfResumeInterrupted();
    }
}

public readonly struct WaitUntilAwaitable
{
    private readonly Func<bool> _predicate;
    public WaitUntilAwaitable(Func<bool> predicate) => _predicate = predicate;
    public Awaiter GetAwaiter() => new(_predicate);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly Func<bool> _predicate;
        internal Awaiter(Func<bool> predicate) => _predicate = predicate;
        public bool IsCompleted => false;
        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterWaitUntil(_predicate, continuation);
        public void GetResult() => ZnTaskScheduler.ThrowIfResumeInterrupted();
    }
}

/// <summary>
/// ZnTask の継続スケジューラ(ゲームスレッド専用)。位相ごとのポンプ点(ScriptHost が呼ぶ・play 中のみ):
/// Update=Update 冒頭(Delay/WaitUntil もここ)、FixedStep=各固定ステップ冒頭、PreRender=PreRender 冒頭。
/// いずれも同位相のスクリプトディスパッチ前。ポンプ中の新規登録は次のポンプ扱い(「次の◯◯」契約)。
/// ノードはプール(定常 zero-alloc)。
/// </summary>
internal static class ZnTaskScheduler
{
    private enum NodeKind : byte { Signal, Delay, WaitUntil }

    private sealed class Node
    {
        public Action? Continuation;
        public NodeKind Kind;
        public ZnTaskPhase Phase;
        public float Remaining;
        public Func<bool>? Predicate;
        public object? Owner;
        public string OwnerName = "";
        public ulong StartFrame;
        public bool Done;
        // デバッグ Pause 中に完了した async の続き(RegisterDeferredContinuation)。キャンセル(Play 停止)では
        // 続きを実行せずに捨てる: 続きは完了済みの結果を読んで通常どおり進んでしまい、停止中にゲームのコードが走るため。
        public bool DropOnCancel;
    }

    private static readonly Stack<Node> NodePool = new();
    private static readonly List<Node>[] PendingByPhase = { new(), new(), new() };
    private static readonly List<Node> Processing = new();

    // 発行元スクリプトの周囲文脈(ScriptHost がスクリプト呼び出しの周りで設定。再開時はノードから復元)。
    internal static object? CurrentOwner;
    internal static string CurrentOwnerName = "";

    // 再開理由の受け渡し(単一スレッドなので static で足りる。awaiter.GetResult が消費する)。
    private static bool _resumeCanceled;
    private static Exception? _resumeException;

    // プロファイリング(ScriptHost が Boot で設定)。ResumeProfiler=(owner, elapsedTicks) の集計先、
    // ProfileZones=per-owner の Tracy/PIX ゾーンを張るか(プロファイラ無効ビルドは false=コストゼロ)。
    internal static Action<object?, long>? ResumeProfiler;
    internal static bool ProfileZones;

    internal static void ThrowIfResumeInterrupted()
    {
        if (_resumeException is { } exception)
        {
            _resumeException = null;
            throw exception;
        }
        if (_resumeCanceled)
        {
            _resumeCanceled = false;
            throw new OperationCanceledException();
        }
    }

    private static Node RentNode()
    {
        Node node = NodePool.Count > 0 ? NodePool.Pop() : new Node();
        node.Owner = CurrentOwner;
        node.OwnerName = CurrentOwnerName;
        node.StartFrame = ZTime.FrameNumber;
        node.Done = false;
        node.DropOnCancel = false;
        return node;
    }

    /// <summary>
    /// async の完了で待ち手を再開する入口(ZnTaskPromise.Complete)。デバッグ Pause でゲームを止めている間は、
    /// その場で呼ばずに Update 位相の保留へ積み、次の進めるフレームで再開する(PlayPause.md §3.1 最終行・§5)。
    /// </summary>
    internal static void InvokeOrDeferContinuation(Action continuation)
    {
        if (!ScriptHost.Halted)
        {
            continuation();
            return;
        }
        Node node = RentNode();
        node.Kind = NodeKind.Signal;
        node.Phase = ZnTaskPhase.Update;
        node.Continuation = continuation;
        node.DropOnCancel = true;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    private static void RecycleNode(Node node)
    {
        node.Continuation = null;
        node.Predicate = null;
        node.Owner = null;
        node.OwnerName = "";
        NodePool.Push(node);
    }

    internal static void RegisterSignal(ZnTaskPhase phase, Action continuation)
    {
        Node node = RentNode();
        node.Kind = NodeKind.Signal;
        node.Phase = phase;
        node.Continuation = continuation;
        PendingByPhase[(int)phase].Add(node);
    }

    internal static void RegisterDelay(float seconds, Action continuation)
    {
        Node node = RentNode();
        node.Kind = NodeKind.Delay;
        node.Phase = ZnTaskPhase.Update;
        node.Remaining = seconds;
        node.Continuation = continuation;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    internal static void RegisterWaitUntil(Func<bool> predicate, Action continuation)
    {
        Node node = RentNode();
        node.Kind = NodeKind.WaitUntil;
        node.Phase = ZnTaskPhase.Update;
        node.Predicate = predicate;
        node.Continuation = continuation;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    private static void Resume(Node node, bool canceled, Exception? fault)
    {
        if (node.Done)
        {
            return;
        }
        node.Done = true;
        if (canceled && node.DropOnCancel)
        {
            return; // Pause 中に完了した async の続きは、停止では実行しない(Node.DropOnCancel)
        }
        object? previousOwner = CurrentOwner;
        string previousOwnerName = CurrentOwnerName;
        CurrentOwner = node.Owner;
        CurrentOwnerName = node.OwnerName;
        _resumeCanceled = canceled;
        _resumeException = fault;
        bool zone = ProfileZones && node.OwnerName.Length > 0;
        if (zone)
        {
            Native.ProfileScriptBegin(node.OwnerName);
        }
        long startTicks = System.Diagnostics.Stopwatch.GetTimestamp();
        try
        {
            node.Continuation!();
        }
        finally
        {
            ResumeProfiler?.Invoke(node.Owner, System.Diagnostics.Stopwatch.GetTimestamp() - startTicks);
            if (zone)
            {
                Native.ProfileScriptEnd();
            }
            _resumeCanceled = false;
            _resumeException = null;
            CurrentOwner = previousOwner;
            CurrentOwnerName = previousOwnerName;
        }
    }

    /// <summary>位相のポンプ(ScriptHost が呼ぶ・play 中のみ・同位相ディスパッチ前)。deltaSeconds は Update のみ使用。</summary>
    internal static void Pump(ZnTaskPhase phase, float deltaSeconds)
    {
        List<Node> pending = PendingByPhase[(int)phase];
        if (pending.Count == 0)
        {
            return;
        }
        // ポンプ中の新規登録(再 await)は pending へ入り、次のポンプまで走らない(「次の◯◯」契約)。
        Processing.AddRange(pending);
        pending.Clear();
        for (int index = 0; index < Processing.Count; ++index)
        {
            if (ScriptHost.Halted)
            {
                // デバッグ Pause: 直前に再開した継続が準備完了の瞬間を作った(PlayPause.md §5)。まだ処理していない
                // 継続は実行せず、順序を保ったまま保留の先頭へ戻す(次の進めるフレームで同じ順に再開する)。
                List<Node> remaining = Processing.GetRange(index, Processing.Count - index);
                remaining.RemoveAll(static n => n.Done);
                pending.InsertRange(0, remaining);
                foreach (Node done in Processing.GetRange(index, Processing.Count - index))
                {
                    if (done.Done)
                    {
                        RecycleNode(done);
                    }
                }
                break;
            }
            Node node = Processing[index];
            if (node.Done)
            {
                RecycleNode(node); // ポンプ中の detach キャンセル等で処理済み
                continue;
            }
            switch (node.Kind)
            {
            case NodeKind.Signal:
                Resume(node, canceled: false, fault: null);
                RecycleNode(node);
                break;
            case NodeKind.Delay:
                node.Remaining -= deltaSeconds;
                if (node.Remaining <= 0.0f)
                {
                    Resume(node, canceled: false, fault: null);
                    RecycleNode(node);
                }
                else
                {
                    pending.Add(node); // 継続待ち
                }
                break;
            case NodeKind.WaitUntil:
                bool satisfied;
                try
                {
                    satisfied = node.Predicate!();
                }
                catch (Exception e)
                {
                    Resume(node, canceled: false, fault: e); // 述語の例外は await 地点へ
                    RecycleNode(node);
                    break;
                }
                if (satisfied)
                {
                    Resume(node, canceled: false, fault: null);
                    RecycleNode(node);
                }
                else
                {
                    pending.Add(node);
                }
                break;
            }
        }
        Processing.Clear();
    }

    /// <summary>発行元スクリプトの継続を全キャンセルする(detach/リロード。await 地点へ OCE 注入)。</summary>
    internal static void CancelOwner(object owner) => CancelWhere(node => ReferenceEquals(node.Owner, owner));

    /// <summary>全継続をキャンセルする(play→edit 遷移・shutdown)。</summary>
    internal static void CancelAll() => CancelWhere(static _ => true);

    private static void CancelWhere(Func<Node, bool> match)
    {
        // resume(=スクリプトの finally)中に新規登録が起きても安全なよう、先に対象を確定してから畳む。
        // Processing 内(ポンプ中のキャンセル)のノードは Done を立てるだけ=ポンプループが回収する。
        List<Node>? matched = null;
        foreach (List<Node> pending in PendingByPhase)
        {
            CollectMatching(pending, match, ref matched);
        }
        CollectMatching(Processing, match, ref matched);
        if (matched == null)
        {
            return;
        }
        foreach (Node node in matched)
        {
            Resume(node, canceled: true, fault: null);
        }
        foreach (List<Node> pending in PendingByPhase)
        {
            for (int i = pending.Count - 1; i >= 0; --i)
            {
                if (pending[i].Done)
                {
                    RecycleNode(pending[i]);
                    pending.RemoveAt(i);
                }
            }
        }
    }

    private static void CollectMatching(List<Node> nodes, Func<Node, bool> match, ref List<Node>? matched)
    {
        foreach (Node node in nodes)
        {
            if (!node.Done && match(node))
            {
                (matched ??= new List<Node>()).Add(node);
            }
        }
    }

    /// <summary>未完了タスクの一覧をログする(コンソール `script.tasks`。UniTask Tracker 相当の簡易版)。</summary>
    internal static void DumpTasks()
    {
        int count = 0;
        foreach (List<Node> pending in PendingByPhase)
        {
            DumpList(pending, ref count);
        }
        DumpList(Processing, ref count);
        Native.LogInfo($"ZnTask: 未完了 {count} 件");
    }

    private static void DumpList(List<Node> nodes, ref int count)
    {
        foreach (Node node in nodes)
        {
            if (node.Done)
            {
                continue;
            }
            count++;
            string owner = node.OwnerName.Length > 0 ? node.OwnerName : "(no owner)";
            string detail = node.Kind switch
            {
                NodeKind.Delay => $"Delay(残り {node.Remaining:F2}s)",
                NodeKind.WaitUntil => "WaitUntil",
                _ => node.Phase switch
                {
                    ZnTaskPhase.FixedStep => "NextFixedStep",
                    ZnTaskPhase.PreRender => "NextPreRender",
                    _ => "NextFrame",
                },
            };
            Native.LogInfo($"  {owner}: {detail}, 経過 {ZTime.FrameNumber - node.StartFrame} フレーム");
        }
    }
}

/// <summary>WhenAll/WhenAny(明示的な合成操作=少量の確保を許容。ホットループ用ではない)。</summary>
internal static class ZnTaskCombinators
{
    public static ZnTask WhenAll(ZnTask[] tasks)
    {
        ZnTaskPromise promise = ZnTaskPromise.Rent();
        ushort version = promise.CurrentVersion;
        int remaining = tasks.Length;
        Exception? firstFailure = null;
        if (remaining == 0)
        {
            promise.SetResult();
            return new ZnTask(promise, version);
        }
        foreach (ZnTask task in tasks)
        {
            Observe(task, exception =>
            {
                firstFailure ??= exception;
                if (--remaining == 0)
                {
                    CompleteWith(promise, firstFailure);
                }
            });
        }
        return new ZnTask(promise, version);
    }

    public static ZnTask WhenAny(ZnTask[] tasks)
    {
        ZnTaskPromise promise = ZnTaskPromise.Rent();
        ushort version = promise.CurrentVersion;
        bool resolved = false;
        if (tasks.Length == 0)
        {
            promise.SetResult();
            return new ZnTask(promise, version);
        }
        foreach (ZnTask task in tasks)
        {
            Observe(task, exception =>
            {
                if (resolved)
                {
                    return; // 敗者は消費だけ(promise 回収は Observe が済ませている)
                }
                resolved = true;
                CompleteWith(promise, exception);
            });
        }
        return new ZnTask(promise, version);
    }

    /// <summary>タスクを消費して完了を報告する(例外/キャンセルは引数で渡す。null=成功)。</summary>
    private static void Observe(ZnTask task, Action<Exception?> report)
    {
        ZnTaskPromise? promise = task.Promise;
        if (promise == null)
        {
            report(null);
            return;
        }
        ushort version = task.Version;
        void Consume()
        {
            try
            {
                promise.GetResult(version);
                report(null);
            }
            catch (Exception e)
            {
                report(e);
            }
        }
        if (promise.IsCompleted(version))
        {
            Consume();
        }
        else
        {
            promise.RegisterContinuation(version, Consume);
        }
    }

    private static void CompleteWith(ZnTaskPromise promise, Exception? failure)
    {
        switch (failure)
        {
        case null:
            promise.SetResult();
            break;
        case OperationCanceledException:
            promise.SetCanceled();
            break;
        default:
            promise.SetException(failure);
            break;
        }
    }
}
