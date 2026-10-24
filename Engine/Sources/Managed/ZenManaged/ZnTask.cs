using System.Runtime.CompilerServices;
using System.Text;

namespace ZenManaged;

/// <summary>
/// ゲームのシミュレーションが所有する構造化 async(Docs/Design/ZnTask.md)。System.Threading.Tasks を
/// ゲームの正道にしない理由: 壁時計 Delay・ThreadPool 再開・寿命が野良・確保が多い。ZnTask は
///  - **全てシミュレーションのスレッド**: 継続はスケジューラ直積みで再開(SyncContext 迂回)。ポンプは play 中のみ
///  - **位相契約**: NextFrame=Update 先頭 / NextFixedStep=固定ステップ冒頭 / NextPreRender=PreRender 冒頭
///    (いずれも同位相のスクリプトディスパッチ前)。Delay(スコープの時計の期限)/WaitUntil は Update 位相
///  - **寿命 = スコープ(<see cref="TaskScope"/>)**: タスクは起動時の現在スコープに属し、スコープの Cancel で
///    await 地点へ OperationCanceledException が入る(finally が同期で走る)。Abort では再開しない
///  - **待機登録**: 中断中のメソッドは待ち元(スケジューラのノード / 別タスクの完了)への登録をスコープに所有され、
///    Cancel・Abort で必ず外れる(別タスクを待っている継続も止まる)
///  - **定常 zero-alloc**: ノード・state machine box(runner)・promise を全てプール。
///    promise はバージョントークンで再利用を検証(二重 await/保存越し await は例外で即発覚)
/// 診断はコンソール `script.tasks`(スコープの木・待ち元・起動/最終再開フレーム)。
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
    /// 例外はエラーログ、キャンセルは黙殺(寿命キャンセルの正常経路)。寿命は起動したスコープのまま。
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
            ZnTaskScheduler.Report($"ZnTask faulted (Forget): {e}");
        }
    }

    /// <summary>次フレームの Update 先頭(スクリプトディスパッチ前)で再開する。</summary>
    public static PhaseSignalAwaitable NextFrame() => new(ZnTaskPhase.Update, default);

    /// <inheritdoc cref="NextFrame()"/>
    public static PhaseSignalAwaitable NextFrame(CancellationToken cancellationToken) => new(ZnTaskPhase.Update, cancellationToken);

    /// <summary>次の固定ステップ冒頭(OnFixedUpdate ディスパッチ前)で再開する。重いフレームでは同一フレームに複数回来る。</summary>
    public static PhaseSignalAwaitable NextFixedStep() => new(ZnTaskPhase.FixedStep, default);

    /// <inheritdoc cref="NextFixedStep()"/>
    public static PhaseSignalAwaitable NextFixedStep(CancellationToken cancellationToken) => new(ZnTaskPhase.FixedStep, cancellationToken);

    /// <summary>次の PreRender(TickGroup::PreRender=OnLateUpdate ディスパッチ前)で再開する。カメラ追従等の最終調整用。</summary>
    public static PhaseSignalAwaitable NextPreRender() => new(ZnTaskPhase.PreRender, default);

    /// <inheritdoc cref="NextPreRender()"/>
    public static PhaseSignalAwaitable NextPreRender(CancellationToken cancellationToken) => new(ZnTaskPhase.PreRender, cancellationToken);

    /// <summary>
    /// 現在のスコープの時計で seconds 経過後に再開する(期限 = 登録時の時刻 + seconds。0 以下は次フレーム)。Update 位相。
    /// </summary>
    public static DelayAwaitable Delay(float seconds) => new(seconds, default);

    /// <inheritdoc cref="Delay(float)"/>
    public static DelayAwaitable Delay(float seconds, CancellationToken cancellationToken) => new(seconds, cancellationToken);

    /// <summary>毎フレーム述語を評価し、真になったフレームで再開する(Update 位相)。述語の例外は await 地点へ伝播。</summary>
    public static WaitUntilAwaitable WaitUntil(Func<bool> predicate) => new(predicate, default);

    /// <inheritdoc cref="WaitUntil(Func{bool})"/>
    public static WaitUntilAwaitable WaitUntil(Func<bool> predicate, CancellationToken cancellationToken) => new(predicate, cancellationToken);

    /// <summary>
    /// 借りたタスクの完了をすべて待つ(全て終わるまで待ってから、最初の失敗/キャンセルを伝播)。**借りたタスクは止めない**
    /// (所有していないため)。合成は明示操作なので少量の確保を許容する(ホットループで毎フレーム呼ぶものではない)。
    /// </summary>
    public static ZnTask WhenAll(params ZnTask[] tasks) => ZnTaskCombinators.WhenAll(tasks);

    /// <summary>
    /// 競争(Docs/Design/ZnTask.md §6)。子スコープを作り、その中で各タスクを起動して**所有**する。最初に終わったもの
    /// (成功でも失敗でも)が勝ち、子スコープを Cancel して負けたタスクの後始末を同期で終えてから、勝者の番号を返す
    /// (勝者が失敗ならその例外)。
    /// </summary>
    public static ZnTask<int> Race(params Func<ZnTask>[] factories) => ZnTaskCombinators.Race(factories);

    /// <summary><see cref="Race(Func{ZnTask}[])"/> の値版。勝者の番号と値を返す。</summary>
    public static ZnTask<(int Index, T Value)> Race<T>(params Func<ZnTask<T>>[] factories) => ZnTaskCombinators.Race(factories);

    /// <summary>完了済みの値タスク(確保なし=promise を経由しないインライン値)。</summary>
    public static ZnTask<T> FromResult<T>(T value) => new(value);

    /// <summary>キャンセル済みのタスク(await すると OperationCanceledException)。</summary>
    public static ZnTask FromCanceled()
    {
        ZnTaskPromise promise = ZnTaskPromise.Rent();
        ushort version = promise.CurrentVersion;
        promise.SetCanceled();
        return new ZnTask(promise, version);
    }
}

/// <summary>
/// 値を返す ZnTask(`async ZnTask&lt;T&gt;` メソッドの戻り値)。意味論・プール・寿命は void 版と同一で、
/// GetResult が T を返す点だけが違う。完了済み値はインライン(promise 非経由=確保なし)。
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
            ZnTaskScheduler.Report($"ZnTask<{typeof(T).Name}> faulted (Forget): {e}");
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

    // 現在のスコープが止まっていれば、待たずにその場で OperationCanceledException(GetResult)にする。
    public bool IsCompleted => _promise == null || _promise.IsCompleted(_version) || ZnTaskScheduler.CurrentScopeStopping;

    public void OnCompleted(Action continuation) => ZnTaskScheduler.AwaitPromise(_promise, _version, continuation);

    public void GetResult()
    {
        ZnTaskScheduler.ThrowIfResumeInterrupted();
        if (_promise == null)
        {
            return;
        }
        if (!_promise.IsCompleted(_version))
        {
            _promise.Abandon(_version); // 止まっているスコープからの await(待ち手はいなくなる)
            throw new OperationCanceledException();
        }
        _promise.GetResult(_version);
    }
}

public readonly struct ZnTaskAwaiter<T> : INotifyCompletion
{
    private readonly ZnTask<T> _task;

    internal ZnTaskAwaiter(ZnTask<T> task) => _task = task;

    public bool IsCompleted =>
        _task.Promise == null || _task.Promise.IsCompleted(_task.Version) || ZnTaskScheduler.CurrentScopeStopping;

    public void OnCompleted(Action continuation) => ZnTaskScheduler.AwaitPromise(_task.Promise, _task.Version, continuation);

    public T GetResult()
    {
        ZnTaskScheduler.ThrowIfResumeInterrupted();
        if (_task.Promise == null)
        {
            return _task.Result!;
        }
        if (!_task.Promise.IsCompleted(_task.Version))
        {
            _task.Promise.Abandon(_task.Version);
            throw new OperationCanceledException();
        }
        return _task.Promise.GetResult(_task.Version);
    }
}

/// <summary>ZnTask の再開位相(TickGroup と同じ意味論。スケジューラのポンプ点)。</summary>
public enum ZnTaskPhase : byte
{
    Update = 0,
    FixedStep = 1,
    PreRender = 2,
}

// ===== 完了状態(promise) =====

/// <summary>
/// ZnTask の完了状態(プール品)の共通部。バージョントークンで「返却後の再利用」を検証する:
/// ZnTask/awaiter は (promise, version) を持ち、GetResult で結果を消費した瞬間にプールへ返る
/// (version がインクリメントされ、古いトークンでのアクセスは例外=単一 await 契約の実行時検証)。
/// 待ち手は 2 種類: async メソッド(runner。待機登録としてスコープに所有される)と、生の継続(Forget・合成)。
/// 完了は常にシミュレーションのスレッド上で起きる。
/// </summary>
internal abstract class ZnTaskPromiseBase
{
    protected enum Status : byte { Pending, Succeeded, Faulted, Canceled }

    private ushort _version;
    private Status _status;
    private Exception? _exception;
    private Action? _continuation;   // 生の継続(Forget・合成・ZnTask 以外の async)
    private ZnTaskRunner? _waiter;   // 待っている async メソッド
    private bool _abandoned;         // 待ち手が去った(完了したら黙ってプールへ返す)

    public ushort CurrentVersion => _version;

    public bool HasObserver => _waiter != null || _continuation != null;

    protected abstract void ClearValue();

    protected abstract void PushToPool();

    protected void ResetForRent() => _status = Status.Pending;

    private void ReturnToPool()
    {
        _version++; // 出回っているトークンを無効化(以後のアクセスは Validate で例外)
        _exception = null;
        _continuation = null;
        _waiter = null;
        _abandoned = false;
        _status = Status.Pending;
        ClearValue();
        PushToPool();
    }

    protected void Validate(ushort version)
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

    public void RegisterWaiter(ushort version, ZnTaskRunner runner)
    {
        Validate(version);
        _waiter = runner;
        runner.AttachPromise(this);
        if (_status != Status.Pending)
        {
            // 待ちに入る前に完了していた(単一スレッドでは起きないはずだが、起きても取りこぼさない)。
            _waiter = null;
            runner.OnAwaitedCompleted();
        }
    }

    /// <summary>待ち手が去った(Cancel / Abort)。以後の完了は誰にも届けず、プールへ返す。</summary>
    public void Abandon(ushort version)
    {
        if (_version != version)
        {
            return;
        }
        _waiter = null;
        _continuation = null;
        if (_status != Status.Pending)
        {
            ReturnToPool();
            return;
        }
        _abandoned = true;
    }

    /// <summary>待機登録から外す(runner の待機登録の解除。完了は後で黙って消える)。</summary>
    internal void DetachWaiter(ZnTaskRunner runner)
    {
        if (ReferenceEquals(_waiter, runner))
        {
            Abandon(_version);
        }
    }

    /// <summary>
    /// 結果を消費してプールへ返す(失敗は throw)。await の GetResult / Forget の消費経路。
    /// 値版は <see cref="ZnTaskPromise{T}.GetResult"/> が値を読んでから呼ぶ。
    /// </summary>
    protected void ConsumeAndReturn()
    {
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

    public void SetCanceled() => Complete(Status.Canceled, null);

    public void SetException(Exception exception) => Complete(Status.Faulted, exception);

    /// <summary>打ち切られたタスクの待ち手へキャンセルを届ける(Abort の次のポンプ)。</summary>
    public void CancelIfPending()
    {
        if (_status == Status.Pending)
        {
            Complete(Status.Canceled, null);
        }
    }

    protected void CompleteSucceeded() => Complete(Status.Succeeded, null);

    private void Complete(Status status, Exception? exception)
    {
        if (_status != Status.Pending)
        {
            return;
        }
        _status = status;
        _exception = exception;
        if (_abandoned)
        {
            if (status == Status.Faulted)
            {
                ZnTaskScheduler.Report($"ZnTask faulted (待ち手はキャンセル済み): {exception}");
            }
            ReturnToPool();
            return;
        }
        if (_waiter is { } waiter)
        {
            _waiter = null;
            waiter.OnAwaitedCompleted(); // デバッグ Pause 中は次の進めるフレームへ(待機登録のまま)
            return;
        }
        if (_continuation is { } continuation)
        {
            _continuation = null;
            ZnTaskScheduler.InvokeOrDeferContinuation(continuation);
            return;
        }
        if (status == Status.Faulted)
        {
            // 誰も await/Forget していない失敗はここでしか観測できない(即ログ。後から await されれば通常伝播)。
            ZnTaskScheduler.Report($"ZnTask faulted (unobserved): {exception}");
        }
    }
}

internal sealed class ZnTaskPromise : ZnTaskPromiseBase
{
    private static readonly Stack<ZnTaskPromise> Pool = new();

    public static ZnTaskPromise Rent()
    {
        ZnTaskPromise promise = Pool.Count > 0 ? Pool.Pop() : new ZnTaskPromise();
        promise.ResetForRent();
        return promise;
    }

    protected override void ClearValue() { }

    protected override void PushToPool() => Pool.Push(this);

    public void GetResult(ushort version)
    {
        Validate(version);
        ConsumeAndReturn();
    }

    public void SetResult() => CompleteSucceeded();
}

/// <summary>値付き promise(型別プール+version トークン。void 版と同一の意味論)。</summary>
internal sealed class ZnTaskPromise<T> : ZnTaskPromiseBase
{
    private static readonly Stack<ZnTaskPromise<T>> Pool = new();

    private T? _result;

    public static ZnTaskPromise<T> Rent()
    {
        ZnTaskPromise<T> promise = Pool.Count > 0 ? Pool.Pop() : new ZnTaskPromise<T>();
        promise.ResetForRent();
        return promise;
    }

    protected override void ClearValue() => _result = default;

    protected override void PushToPool() => Pool.Push(this);

    public T GetResult(ushort version)
    {
        Validate(version);
        T? result = _result;
        ConsumeAndReturn();
        return result!;
    }

    public void SetResult(T value)
    {
        _result = value;
        CompleteSucceeded();
    }
}

// ===== async メソッドの実行体(pooled state machine box) =====

/// <summary>
/// async メソッド 1 回分の実行体(最初の中断で作られる)。所属スコープ・起動順・待機登録(今どこで待っているか)を持つ。
/// 作られてから終わるまでスコープの生存リストに入っている。待機登録は再開・Cancel・Abort のどれでも外れる(Docs/Design/ZnTask.md §4.1)。
/// </summary>
internal abstract class ZnTaskRunner
{
    public TaskScope Scope = TaskScope.Root;
    public long Seq;
    public ZnTaskPromiseBase? OwnPromise;
    public ulong StartFrame;
    public ulong LastResumeFrame;
    public bool Abandoned;
    public bool Running; // MoveNext の実行中(スタック上にある)

    // 待機登録(どちらか一方)。
    public ZnTaskScheduler.Node? WaitNode;
    public ZnTaskPromiseBase? WaitPromise;

    // スコープの生存リスト(TaskScope が管理)。
    internal TaskScope? ScopeList;
    internal ZnTaskRunner? PrevInScope;
    internal ZnTaskRunner? NextInScope;

    public abstract string MethodName { get; }

    /// <summary>ZnTask 以外の awaitable に渡す継続(待機登録を持たない再開経路)。</summary>
    public abstract Action ForeignContinuation { get; }

    public abstract void RequestReturn();

    internal abstract void MoveNextCore();

    public bool IsRegistered => WaitNode != null || WaitPromise != null;

    internal void AttachNode(ZnTaskScheduler.Node node) => WaitNode = node;

    internal void AttachPromise(ZnTaskPromiseBase promise) => WaitPromise = promise;

    private void ClearRegistration()
    {
        WaitNode = null;
        WaitPromise = null;
    }

    /// <summary>待ち元から外す(ノードは Done にしてポンプに回収させる。promise は待ち手を外す)。</summary>
    private void DetachFromSource()
    {
        if (WaitNode is { } node)
        {
            node.Done = true;
            node.Runner = null;
        }
        WaitPromise?.DetachWaiter(this);
        ClearRegistration();
    }

    /// <summary>スケジューラのノードからの再開(ノードは呼び出し側が Done にしている)。</summary>
    internal void ResumeFromNode(bool canceled, Exception? fault)
    {
        if (Abandoned)
        {
            return;
        }
        ClearRegistration();
        ZnTaskScheduler.Run(this, canceled, fault);
    }

    /// <summary>待っていた promise が完了した。デバッグ Pause 中は保留(待機登録のまま次の進めるフレームで再開)。</summary>
    internal void OnAwaitedCompleted()
    {
        if (Abandoned)
        {
            return;
        }
        ClearRegistration();
        if (ZnTaskScheduler.IsHalted)
        {
            ZnTaskScheduler.DeferResume(this);
            return;
        }
        ZnTaskScheduler.Run(this, canceled: false, fault: null);
    }

    /// <summary>Cancel: 待ち元から外し、OperationCanceledException で同期的に再開する。</summary>
    internal void WakeCanceled()
    {
        if (Abandoned)
        {
            return;
        }
        DetachFromSource();
        ZnTaskScheduler.Run(this, canceled: true, fault: null);
    }

    /// <summary>Abort / CancellationIgnored: 待ち元から外し、再開しない(実行体はプールへ戻らない)。</summary>
    internal void Abandon()
    {
        DetachFromSource();
        Abandoned = true;
        Scope.RemoveLive(this);
    }

    internal string DescribeWait()
    {
        if (WaitPromise != null)
        {
            return "ZnTask の完了";
        }
        if (WaitNode is not { } node)
        {
            return Running ? "(実行中)" : "(ZnTask 以外の awaitable)";
        }
        return node.Kind switch
        {
            ZnTaskScheduler.NodeKind.Delay => $"Delay(残り {Math.Max(0.0, node.Deadline - node.Clock!.Now):F2}s)",
            ZnTaskScheduler.NodeKind.WaitUntil => "WaitUntil",
            _ => node.Phase switch
            {
                ZnTaskPhase.FixedStep => "NextFixedStep",
                ZnTaskPhase.PreRender => "NextPreRender",
                _ => node.DeferredResume ? "Pause 明けの再開" : "NextFrame",
            },
        };
    }

    internal static string MethodNameOf(Type stateMachineType)
    {
        // コンパイラ生成の型名 "<AttackAsync>d__3" からメソッド名を取り出す。
        string name = stateMachineType.Name;
        int open = name.IndexOf('<');
        int close = name.IndexOf('>');
        return open >= 0 && close > open ? name.Substring(open + 1, close - open - 1) : name;
    }
}

/// <summary>
/// state machine の唯一の heap 置き場(型ごとにプール)。返却はメソッド完了時
/// (SetResult/SetException が要求し、**MoveNext の実行が返ってから**実施 — 実行中の state machine を
/// 自分でゼロ化しない)。打ち切られた実行体は再開されず、プールへも戻らない。
/// </summary>
internal sealed class ZnTaskRunner<TStateMachine> : ZnTaskRunner where TStateMachine : IAsyncStateMachine
{
    private static readonly Stack<ZnTaskRunner<TStateMachine>> Pool = new();
    private static readonly string Name = MethodNameOf(typeof(TStateMachine));

    public TStateMachine Machine = default!;
    private readonly Action _foreignContinuation;
    private bool _returnRequested;

    private ZnTaskRunner() => _foreignContinuation = ResumeForeign;

    public static ZnTaskRunner<TStateMachine> Rent()
    {
        ZnTaskRunner<TStateMachine> runner = Pool.Count > 0 ? Pool.Pop() : new ZnTaskRunner<TStateMachine>();
        runner.Abandoned = false;
        return runner;
    }

    public override string MethodName => Name;

    public override Action ForeignContinuation => _foreignContinuation;

    public override void RequestReturn() => _returnRequested = true;

    internal override void MoveNextCore()
    {
        Machine.MoveNext();
        if (_returnRequested)
        {
            _returnRequested = false;
            Scope.RemoveLive(this);
            Machine = default!;
            OwnPromise = null;
            Scope = TaskScope.Root;
            Pool.Push(this);
        }
    }

    private void ResumeForeign()
    {
        if (!Abandoned)
        {
            ZnTaskScheduler.Run(this, canceled: false, fault: null);
        }
    }
}

// ===== ビルダー =====

/// <summary>
/// `async ZnTask` メソッドのビルダー。中断時の box は型別プールの runner 1 個だけ:
/// **先に this._runner を設定してから** state machine を runner へコピーする(builder は state machine の
/// フィールドなので、コピーが runner 参照ごと運ばれ、以後の await はキャッシュ済み登録のみ=確保ゼロ)。
/// 所属スコープは Start で確定する(起動した時点の現在スコープ)。止まっているスコープでは本体を実行せず、
/// キャンセル済みのタスクを返す。
/// </summary>
public struct ZnTaskMethodBuilder
{
    private ZnTaskPromise? _promise;
    private ZnTaskRunner? _runner;
    private TaskScope? _scope;
    private long _seq;
    private ushort _version;

    public static ZnTaskMethodBuilder Create() => default;

    public ZnTask Task => new(_promise, _version);

    public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        _promise = ZnTaskPromise.Rent();
        _version = _promise.CurrentVersion;
        _scope = TaskScope.Current;
        _seq = ZnTaskScheduler.NextSeq();
        if (_scope.IsStopping)
        {
            _promise.SetCanceled(); // 止まっているスコープでは起動しない
            return;
        }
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
        ZnTaskRunner runner = EnsureRunner(ref stateMachine);
        ZnTaskScheduler.Suspend(runner, ref awaiter);
    }

    public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : ICriticalNotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        ZnTaskRunner runner = EnsureRunner(ref stateMachine);
        ZnTaskScheduler.Suspend(runner, ref awaiter);
    }

    private ZnTaskRunner EnsureRunner<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        if (_runner == null)
        {
            ZnTaskRunner<TStateMachine> runner = ZnTaskRunner<TStateMachine>.Rent();
            runner.Scope = _scope ?? TaskScope.Root;
            runner.Seq = _seq;
            runner.OwnPromise = _promise;
            runner.StartFrame = ZTime.FrameNumber;
            runner.LastResumeFrame = ZTime.FrameNumber;
            runner.Scope.AddLive(runner);
            _runner = runner;              // 先に this(=state machine 内の builder)へ書く
            runner.Machine = stateMachine; // コピーが _runner/_promise を運ぶ(以後は runner 内で実行)
        }
        return _runner;
    }
}

/// <summary>`async ZnTask&lt;T&gt;` メソッドのビルダー(void 版と同一構造。runner 共有)。</summary>
public struct ZnTaskMethodBuilder<T>
{
    private ZnTaskPromise<T>? _promise;
    private ZnTaskRunner? _runner;
    private TaskScope? _scope;
    private long _seq;
    private ushort _version;

    public static ZnTaskMethodBuilder<T> Create() => default;

    public ZnTask<T> Task => new(_promise!, _version);

    public void Start<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        _promise = ZnTaskPromise<T>.Rent();
        _version = _promise.CurrentVersion;
        _scope = TaskScope.Current;
        _seq = ZnTaskScheduler.NextSeq();
        if (_scope.IsStopping)
        {
            _promise.SetCanceled();
            return;
        }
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
        ZnTaskRunner runner = EnsureRunner(ref stateMachine);
        ZnTaskScheduler.Suspend(runner, ref awaiter);
    }

    public void AwaitUnsafeOnCompleted<TAwaiter, TStateMachine>(ref TAwaiter awaiter, ref TStateMachine stateMachine)
        where TAwaiter : ICriticalNotifyCompletion
        where TStateMachine : IAsyncStateMachine
    {
        ZnTaskRunner runner = EnsureRunner(ref stateMachine);
        ZnTaskScheduler.Suspend(runner, ref awaiter);
    }

    private ZnTaskRunner EnsureRunner<TStateMachine>(ref TStateMachine stateMachine) where TStateMachine : IAsyncStateMachine
    {
        if (_runner == null)
        {
            ZnTaskRunner<TStateMachine> runner = ZnTaskRunner<TStateMachine>.Rent();
            runner.Scope = _scope ?? TaskScope.Root;
            runner.Seq = _seq;
            runner.OwnPromise = _promise;
            runner.StartFrame = ZTime.FrameNumber;
            runner.LastResumeFrame = ZTime.FrameNumber;
            runner.Scope.AddLive(runner);
            _runner = runner;
            runner.Machine = stateMachine;
        }
        return _runner;
    }
}

// ===== プリミティブ awaitable(登録は ZnTaskScheduler へ) =====

public readonly struct PhaseSignalAwaitable
{
    private readonly ZnTaskPhase _phase;
    private readonly CancellationToken _token;

    internal PhaseSignalAwaitable(ZnTaskPhase phase, CancellationToken token)
    {
        _phase = phase;
        _token = token;
    }

    public Awaiter GetAwaiter() => new(_phase, _token);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly ZnTaskPhase _phase;
        private readonly CancellationToken _token;

        internal Awaiter(ZnTaskPhase phase, CancellationToken token)
        {
            _phase = phase;
            _token = token;
        }

        public bool IsCompleted => ZnTaskScheduler.ShouldCancelNow(_token);

        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterSignal(_phase, continuation, _token);

        public void GetResult() => ZnTaskScheduler.ThrowIfInterruptedOrStopping(_token);
    }
}

public readonly struct DelayAwaitable
{
    private readonly float _seconds;
    private readonly CancellationToken _token;

    public DelayAwaitable(float seconds) : this(seconds, default) { }

    public DelayAwaitable(float seconds, CancellationToken token)
    {
        _seconds = seconds;
        _token = token;
    }

    public Awaiter GetAwaiter() => new(_seconds, _token);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly float _seconds;
        private readonly CancellationToken _token;

        internal Awaiter(float seconds, CancellationToken token)
        {
            _seconds = seconds;
            _token = token;
        }

        public bool IsCompleted => ZnTaskScheduler.ShouldCancelNow(_token);

        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterDelay(_seconds, continuation, _token);

        public void GetResult() => ZnTaskScheduler.ThrowIfInterruptedOrStopping(_token);
    }
}

public readonly struct WaitUntilAwaitable
{
    private readonly Func<bool> _predicate;
    private readonly CancellationToken _token;

    public WaitUntilAwaitable(Func<bool> predicate) : this(predicate, default) { }

    public WaitUntilAwaitable(Func<bool> predicate, CancellationToken token)
    {
        _predicate = predicate;
        _token = token;
    }

    public Awaiter GetAwaiter() => new(_predicate, _token);

    public readonly struct Awaiter : INotifyCompletion
    {
        private readonly Func<bool> _predicate;
        private readonly CancellationToken _token;

        internal Awaiter(Func<bool> predicate, CancellationToken token)
        {
            _predicate = predicate;
            _token = token;
        }

        public bool IsCompleted => ZnTaskScheduler.ShouldCancelNow(_token);

        public void OnCompleted(Action continuation) => ZnTaskScheduler.RegisterWaitUntil(_predicate, continuation, _token);

        public void GetResult() => ZnTaskScheduler.ThrowIfInterruptedOrStopping(_token);
    }
}

// ===== スケジューラ =====

/// <summary>
/// ZnTask の継続スケジューラ(シミュレーションのスレッド専用)。位相ごとのポンプ点(ScriptHost が呼ぶ・play 中のみ):
/// Update=Update 冒頭(Delay/WaitUntil もここ)、FixedStep=各固定ステップ冒頭、PreRender=PreRender 冒頭。
/// </summary>
internal static class ZnTaskScheduler
{
    internal enum NodeKind : byte { Signal, Delay, WaitUntil, System }

    internal sealed class Node
    {
        public ZnTaskRunner? Runner;     // 待機登録として所有する async メソッド(null = 生の継続 / システム処理)
        public Action? Continuation;     // 生の継続・システム処理
        public TaskScope? RawScope;      // 生の継続を登録した時点の現在スコープ(再開時に戻す)
        public NodeKind Kind;
        public ZnTaskPhase Phase;
        public double Deadline;
        public ZnClock? Clock;
        public Func<bool>? Predicate;
        public CancellationToken Token;
        public bool Done;
        public bool DeferredResume;      // デバッグ Pause 中に完了した待ちの再開(次の進めるフレーム)
    }

    private const double DeadlineEpsilon = 1e-6;

    private static readonly Stack<Node> NodePool = new();
    private static readonly List<Node>[] PendingByPhase = { new(), new(), new() };
    private static readonly List<Node> Processing = new();

    // 中断しようとしている async メソッド(ビルダーが awaiter.OnCompleted の直前に設定し、Zn の awaiter が消費する)。
    private static ZnTaskRunner? _suspending;
    private static long _seqCounter;

    // 再開理由の受け渡し(単一スレッドなので static で足りる。awaiter.GetResult が消費する)。
    private static bool _resumeCanceled;
    private static Exception? _resumeException;

    // プロファイリング(ScriptHost が Boot で設定)。ResumeProfiler=(scope.Tag, elapsedTicks) の集計先、
    // ProfileZones=スコープ名の Tracy/PIX ゾーンを張るか(プロファイラ無効ビルドは false=コストゼロ)。
    internal static Action<object?, long>? ResumeProfiler;
    internal static bool ProfileZones;

    // ZnTask 以外の awaitable を await した型(警告は型ごとに 1 回)。
    private static readonly HashSet<string> _foreignAwaitWarned = new();

    /// <summary>シミュレーションのスレッド(0 = 未設定 = 検査しない)。</summary>
    internal static int SimulationThreadId;

    /// <summary>ログの出口(既定はネイティブのログ。テストは差し替える)。</summary>
    internal static Action<string> ReportSink = static message => Native.LogError(message);

    internal static bool IsHalted => ScriptHost.Halted;

    internal static bool CurrentScopeStopping => TaskScope.CurrentRaw is { IsStopping: true };

    internal static long NextSeq() => ++_seqCounter;

    internal static void Report(string message) => ReportSink(message);

    internal static void CheckThread()
    {
        int expected = SimulationThreadId;
        if (expected != 0 && Environment.CurrentManagedThreadId != expected)
        {
            throw new InvalidOperationException(
                "ZnTask / TaskScope はシミュレーションのスレッドからだけ操作できます(他のスレッドの結果は受け箱経由で渡す)");
        }
    }

    internal static bool ShouldCancelNow(CancellationToken token)
        => CurrentScopeStopping || token.IsCancellationRequested;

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

    internal static void ThrowIfInterruptedOrStopping(CancellationToken token)
    {
        ThrowIfResumeInterrupted();
        if (ShouldCancelNow(token))
        {
            throw new OperationCanceledException(token);
        }
    }

    // ===== 中断(ビルダーから) =====

    internal static void Suspend<TAwaiter>(ZnTaskRunner runner, ref TAwaiter awaiter) where TAwaiter : INotifyCompletion
    {
        _suspending = runner;
        try
        {
            awaiter.OnCompleted(runner.ForeignContinuation);
        }
        finally
        {
            _suspending = null;
        }
        if (!runner.IsRegistered && !runner.Abandoned && _foreignAwaitWarned.Add(runner.MethodName))
        {
            Report($"ZnTask {runner.MethodName} が ZnTask 以外の awaitable を await しています"
                + $"({typeof(TAwaiter).Name})。寿命(スコープ)で止められません(Docs/Design/ZnTask.md §5)");
        }
    }

    /// <summary>awaiter に渡された中断中の async メソッドを受け取る(Zn の awaiter だけが呼ぶ)。</summary>
    private static ZnTaskRunner? TakeSuspending()
    {
        ZnTaskRunner? runner = _suspending;
        _suspending = null;
        return runner;
    }

    internal static void AwaitPromise(ZnTaskPromiseBase? promise, ushort version, Action continuation)
    {
        if (promise == null)
        {
            continuation();
            return;
        }
        if (TakeSuspending() is { } runner)
        {
            promise.RegisterWaiter(version, runner);
        }
        else
        {
            promise.RegisterContinuation(version, continuation);
        }
    }

    private static Node RentNode(ZnTaskPhase phase, NodeKind kind, Action continuation, CancellationToken token)
    {
        Node node = NodePool.Count > 0 ? NodePool.Pop() : new Node();
        node.Kind = kind;
        node.Phase = phase;
        node.Token = token;
        node.Done = false;
        node.DeferredResume = false;
        if (TakeSuspending() is { } runner)
        {
            node.Runner = runner;
            node.Continuation = null;
            node.RawScope = null;
            runner.AttachNode(node);
        }
        else
        {
            node.Runner = null;
            node.Continuation = continuation;
            node.RawScope = TaskScope.CurrentRaw;
        }
        return node;
    }

    private static void RecycleNode(Node node)
    {
        node.Continuation = null;
        node.Predicate = null;
        node.Runner = null;
        node.RawScope = null;
        node.Clock = null;
        node.Token = default;
        NodePool.Push(node);
    }

    internal static void RegisterSignal(ZnTaskPhase phase, Action continuation, CancellationToken token)
    {
        Node node = RentNode(phase, NodeKind.Signal, continuation, token);
        PendingByPhase[(int)phase].Add(node);
    }

    internal static void RegisterDelay(float seconds, Action continuation, CancellationToken token)
    {
        Node node = RentNode(ZnTaskPhase.Update, NodeKind.Delay, continuation, token);
        ZnClock clock = (node.Runner?.Scope ?? TaskScope.Current).Clock;
        node.Clock = clock;
        node.Deadline = clock.Now + Math.Max(0.0, seconds);
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    internal static void RegisterWaitUntil(Func<bool> predicate, Action continuation, CancellationToken token)
    {
        Node node = RentNode(ZnTaskPhase.Update, NodeKind.WaitUntil, continuation, token);
        node.Predicate = predicate;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    /// <summary>ユーザーコードを走らせない後始末(Abort の遅延通知)を次の Update のポンプへ積む。</summary>
    internal static void EnqueueSystem(Action action)
    {
        Node node = NodePool.Count > 0 ? NodePool.Pop() : new Node();
        node.Kind = NodeKind.System;
        node.Phase = ZnTaskPhase.Update;
        node.Runner = null;
        node.Continuation = action;
        node.RawScope = null;
        node.Token = default;
        node.Done = false;
        node.DeferredResume = false;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    /// <summary>デバッグ Pause 中に完了した待ちを、次の進めるフレームの Update 先頭で再開する(待機登録のまま)。</summary>
    internal static void DeferResume(ZnTaskRunner runner)
    {
        Node node = NodePool.Count > 0 ? NodePool.Pop() : new Node();
        node.Kind = NodeKind.Signal;
        node.Phase = ZnTaskPhase.Update;
        node.Runner = runner;
        node.Continuation = null;
        node.RawScope = null;
        node.Token = default;
        node.Done = false;
        node.DeferredResume = true;
        runner.AttachNode(node);
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    /// <summary>
    /// 生の継続(Forget・合成・ZnTask 以外の async)の再開入口(ZnTaskPromise の完了)。デバッグ Pause でゲームを止めている間は、
    /// その場で呼ばずに Update 位相の保留へ積み、次の進めるフレームで再開する(PlayPause.md §3.1 最終行・§5)。
    /// </summary>
    internal static void InvokeOrDeferContinuation(Action continuation)
    {
        if (!IsHalted)
        {
            continuation();
            return;
        }
        Node node = NodePool.Count > 0 ? NodePool.Pop() : new Node();
        node.Kind = NodeKind.Signal;
        node.Phase = ZnTaskPhase.Update;
        node.Runner = null;
        node.Continuation = continuation;
        node.RawScope = TaskScope.CurrentRaw;
        node.Token = default;
        node.Done = false;
        node.DeferredResume = true;
        PendingByPhase[(int)ZnTaskPhase.Update].Add(node);
    }

    // ===== 再開 =====

    /// <summary>async メソッドを再開する(所属スコープを現在のスコープにし、再開理由を渡す)。</summary>
    internal static void Run(ZnTaskRunner runner, bool canceled, Exception? fault)
    {
        TaskScope? previousScope = TaskScope.CurrentRaw;
        bool previousCanceled = _resumeCanceled;
        Exception? previousException = _resumeException;
        TaskScope scope = runner.Scope;
        TaskScope.CurrentRaw = scope;
        _resumeCanceled = canceled;
        _resumeException = fault;
        runner.LastResumeFrame = ZTime.FrameNumber;
        bool zone = ProfileZones;
        if (zone)
        {
            Native.ProfileScriptBegin(scope.Label);
        }
        long startTicks = System.Diagnostics.Stopwatch.GetTimestamp();
        runner.Running = true;
        try
        {
            runner.MoveNextCore();
        }
        finally
        {
            runner.Running = false;
            ResumeProfiler?.Invoke(scope.Tag, System.Diagnostics.Stopwatch.GetTimestamp() - startTicks);
            if (zone)
            {
                Native.ProfileScriptEnd();
            }
            TaskScope.CurrentRaw = previousScope;
            _resumeCanceled = previousCanceled;
            _resumeException = previousException;
        }
    }

    private static void Resume(Node node, bool canceled, Exception? fault)
    {
        if (node.Done)
        {
            return;
        }
        node.Done = true;
        if (node.Runner is { } runner)
        {
            node.Runner = null;
            runner.ResumeFromNode(canceled, fault);
            return;
        }
        if (node.Continuation is not { } continuation)
        {
            return;
        }
        if (node.Kind == NodeKind.System)
        {
            continuation();
            return;
        }
        TaskScope? previousScope = TaskScope.CurrentRaw;
        TaskScope.CurrentRaw = node.RawScope;
        _resumeCanceled = canceled;
        _resumeException = fault;
        try
        {
            continuation();
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
            _resumeCanceled = false;
            _resumeException = null;
        }
    }

    /// <summary>位相のポンプ(ScriptHost が呼ぶ・play 中のみ・同位相ディスパッチ前)。</summary>
    internal static void Pump(ZnTaskPhase phase)
    {
        CheckThread();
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
            if (IsHalted)
            {
                // デバッグ Pause: 直前に再開した継続が準備完了の瞬間を作った(PlayPause.md §5)。まだ処理していない
                // 継続は実行せず、順序を保ったまま保留の先頭へ戻す(次の進めるフレームで同じ順に再開する)。
                List<Node> remaining = Processing.GetRange(index, Processing.Count - index);
                foreach (Node done in remaining)
                {
                    if (done.Done)
                    {
                        RecycleNode(done);
                    }
                }
                remaining.RemoveAll(static n => n.Done);
                pending.InsertRange(0, remaining);
                break;
            }
            Node node = Processing[index];
            if (node.Done)
            {
                RecycleNode(node); // Cancel / Abort で外れた待ち
                continue;
            }
            if (node.Token.IsCancellationRequested)
            {
                Resume(node, canceled: true, fault: null); // 利用者のトークン(ポンプで読む。Register では再開しない)
                RecycleNode(node);
                continue;
            }
            switch (node.Kind)
            {
            case NodeKind.Signal:
            case NodeKind.System:
                Resume(node, canceled: false, fault: null);
                RecycleNode(node);
                break;
            case NodeKind.Delay:
                if (node.Clock!.Now >= node.Deadline - DeadlineEpsilon)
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
                TaskScope? previousScope = TaskScope.CurrentRaw;
                TaskScope.CurrentRaw = node.Runner?.Scope ?? node.RawScope;
                try
                {
                    satisfied = node.Predicate!();
                }
                catch (Exception e)
                {
                    TaskScope.CurrentRaw = previousScope;
                    Resume(node, canceled: false, fault: e); // 述語の例外は await 地点へ
                    RecycleNode(node);
                    break;
                }
                TaskScope.CurrentRaw = previousScope;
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

    /// <summary>
    /// 全継続をキャンセルする(play→edit 遷移・shutdown)。根の中身(子スコープと根のタスク)を Cancel し、
    /// 生の継続もキャンセルで再開する。遅延中のシステム処理(Abort の遅延通知)は捨てる。
    /// </summary>
    internal static void CancelAll()
    {
        TaskScope.Root.CancelContents();
        // 生の継続(ZnTask 以外の async から Zn のプリミティブを待っていたもの)。スコープで追えないのでここで畳む。
        var raw = new List<Node>();
        foreach (List<Node> pending in PendingByPhase)
        {
            foreach (Node node in pending)
            {
                if (!node.Done && node.Runner == null && node.Kind != NodeKind.System)
                {
                    raw.Add(node);
                }
            }
        }
        foreach (Node node in raw)
        {
            Resume(node, canceled: true, fault: null);
        }
        foreach (List<Node> pending in PendingByPhase)
        {
            for (int i = pending.Count - 1; i >= 0; --i)
            {
                Node node = pending[i];
                if (node.Done || node.Kind == NodeKind.System)
                {
                    RecycleNode(node);
                    pending.RemoveAt(i);
                }
            }
        }
    }

    /// <summary>未完了タスクの一覧をログする(コンソール `script.tasks`)。スコープの木で表示する。</summary>
    internal static void DumpTasks() => Native.LogInfo(DescribeTasks());

    internal static string DescribeTasks()
    {
        var output = new StringBuilder();
        int count = 0;
        TaskScope.Root.Dump(output, 0, ref count);
        int raw = 0;
        foreach (List<Node> pending in PendingByPhase)
        {
            foreach (Node node in pending)
            {
                if (!node.Done && node.Runner == null)
                {
                    raw++;
                }
            }
        }
        output.Append($"ZnTask: 生きているタスク {count} 件・生の継続 {raw} 件");
        return output.ToString();
    }

    /// <summary>テスト用: スケジューラを空にする(登録・保留・数え上げ)。</summary>
    internal static void ResetForTests()
    {
        CancelAll();
        foreach (List<Node> pending in PendingByPhase)
        {
            foreach (Node node in pending)
            {
                RecycleNode(node);
            }
            pending.Clear();
        }
        Processing.Clear();
        _suspending = null;
        _resumeCanceled = false;
        _resumeException = null;
        TaskScope.CurrentRaw = null;
        _foreignAwaitWarned.Clear();
    }
}

/// <summary>WhenAll / Race(明示的な合成操作=少量の確保を許容。ホットループ用ではない)。</summary>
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

    public static ZnTask<int> Race(Func<ZnTask>[] factories)
    {
        if (factories.Length == 0)
        {
            throw new ArgumentException("Race には 1 つ以上のタスクが必要です", nameof(factories));
        }
        ZnTaskPromise<int> promise = ZnTaskPromise<int>.Rent();
        ushort version = promise.CurrentVersion;
        TaskScope raceScope = TaskScope.Current.CreateChild("Race");
        bool resolved = false;
        for (int i = 0; i < factories.Length && !resolved; i++)
        {
            int index = i;
            ZnTask task;
            using (raceScope.Activate())
            {
                try
                {
                    task = factories[i]();
                }
                catch (Exception e)
                {
                    task = Faulted(e);
                }
            }
            Observe(task, exception =>
            {
                if (resolved)
                {
                    return; // 負けたタスクは消費だけ(キャンセルの巻き戻しで来る)
                }
                resolved = true;
                // 負けたタスクの後始末がすべて済んでから完了する。外側の Cancel で子が止められている最中なら、
                // その Cancel が全員を止め終えた時点で完了する(先に完了すると、後始末の途中で待ち手が再開してしまう)。
                raceScope.Cancel();
                raceScope.WhenStopped(() =>
                {
                    if (exception == null)
                    {
                        promise.SetResult(index);
                    }
                    else if (exception is OperationCanceledException)
                    {
                        promise.SetCanceled();
                    }
                    else
                    {
                        promise.SetException(exception);
                    }
                });
            });
        }
        return new ZnTask<int>(promise, version);
    }

    public static ZnTask<(int Index, T Value)> Race<T>(Func<ZnTask<T>>[] factories)
    {
        if (factories.Length == 0)
        {
            throw new ArgumentException("Race には 1 つ以上のタスクが必要です", nameof(factories));
        }
        ZnTaskPromise<(int, T)> promise = ZnTaskPromise<(int, T)>.Rent();
        ushort version = promise.CurrentVersion;
        TaskScope raceScope = TaskScope.Current.CreateChild("Race");
        bool resolved = false;
        for (int i = 0; i < factories.Length && !resolved; i++)
        {
            int index = i;
            ZnTask<T> task;
            using (raceScope.Activate())
            {
                try
                {
                    task = factories[i]();
                }
                catch (Exception e)
                {
                    task = Faulted<T>(e);
                }
            }
            Observe(task, (value, exception) =>
            {
                if (resolved)
                {
                    return;
                }
                resolved = true;
                raceScope.Cancel();
                raceScope.WhenStopped(() =>
                {
                    if (exception == null)
                    {
                        promise.SetResult((index, value!));
                    }
                    else if (exception is OperationCanceledException)
                    {
                        promise.SetCanceled();
                    }
                    else
                    {
                        promise.SetException(exception);
                    }
                });
            });
        }
        return new ZnTask<(int Index, T Value)>(promise, version);
    }

    private static ZnTask Faulted(Exception exception)
    {
        ZnTaskPromise promise = ZnTaskPromise.Rent();
        ushort version = promise.CurrentVersion;
        promise.SetException(exception);
        return new ZnTask(promise, version);
    }

    private static ZnTask<T> Faulted<T>(Exception exception)
    {
        ZnTaskPromise<T> promise = ZnTaskPromise<T>.Rent();
        ushort version = promise.CurrentVersion;
        promise.SetException(exception);
        return new ZnTask<T>(promise, version);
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

    private static void Observe<T>(ZnTask<T> task, Action<T?, Exception?> report)
    {
        ZnTaskPromise<T>? promise = task.Promise;
        if (promise == null)
        {
            report(task.Result, null);
            return;
        }
        ushort version = task.Version;
        void Consume()
        {
            T value;
            try
            {
                value = promise.GetResult(version);
            }
            catch (Exception e)
            {
                report(default, e);
                return;
            }
            report(value, null);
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
