using System.Diagnostics;

namespace ZenManaged;

/// <summary>
/// ZnTask の時計(Docs/Design/ZnTask.md §3)。double の秒で単調に進む。<see cref="ZnTask.Delay(float)"/> の期限と、
/// 状態機械の滞在時間はこれで数える。止まれば進まない(デバッグ Pause 中は進めない)。
/// </summary>
public sealed class ZnClock
{
    /// <summary>ゲーム時間(プレイ中の進めるフレームごとに delta を積算する。Play の開始で 0 に戻る)。</summary>
    public static ZnClock Game { get; } = new("Game");

    public ZnClock(string name) => Name = name;

    public string Name { get; }

    /// <summary>現在の時刻(秒)。同じフレームの中では一定。</summary>
    public double Now { get; private set; }

    /// <summary>時刻を進める。delta は 0 以上(後退しない)。</summary>
    public void Advance(double deltaSeconds)
    {
        if (deltaSeconds > 0.0)
        {
            Now += deltaSeconds;
        }
    }

    internal void Reset() => Now = 0.0;
}

/// <summary>スコープの状態(Docs/Design/ZnTask.md §2)。Canceled と Aborted は終端。</summary>
public enum TaskScopeState : byte
{
    Active,
    Canceling,
    Canceled,
    Aborted,
}

/// <summary>Cancel の結果。キャンセルを握りつぶして終わらなかったタスクの数(0 なら正常)。</summary>
public readonly struct CancelResult
{
    internal CancelResult(int ignoredTasks) => IgnoredTasks = ignoredTasks;

    /// <summary>キャンセル後も終わらず、打ち切ったタスクの数(CancellationIgnored)。</summary>
    public int IgnoredTasks { get; }

    public bool IsClean => IgnoredTasks == 0;
}

/// <summary><see cref="TaskScope.Activate"/> の戻り値。Dispose で直前の現在スコープへ戻す。</summary>
public readonly struct TaskScopeActivation : IDisposable
{
    private readonly TaskScope? _previous;

    internal TaskScopeActivation(TaskScope? previous) => _previous = previous;

    public void Dispose() => TaskScope.CurrentRaw = _previous;
}

/// <summary>
/// ZnTask の寿命の単位(Docs/Design/ZnTask.md §2)。すべてのタスクは起動した時点の現在スコープにちょうど 1 つ属し、
/// スコープより長生きしない。スコープは木を成し、止めるときは深い子から、同じスコープの中は起動と逆の順で止める。
/// <para>寿命を所有する側(ScriptHost・状態機械・Race)だけが <see cref="Cancel"/> / <see cref="Abort"/> を呼ぶ。
/// ゲームコードが普段見るのは <see cref="Token"/>(System.Threading.CancellationToken)だけ。</para>
/// <para>シミュレーションのスレッド専用。スレッド安全ではない。</para>
/// </summary>
public sealed class TaskScope
{
    // 現在のスコープ(シミュレーションのスレッド専用なので static で足りる)。null = Root。
    internal static TaskScope? CurrentRaw;

    /// <summary>木の根。終わらない(プレイ停止では中身だけをキャンセルする)。</summary>
    public static TaskScope Root { get; } = new("Root", null, null, ZnClock.Game);

    /// <summary>現在のスコープ(タスクの起動はここに属する)。</summary>
    public static TaskScope Current => CurrentRaw ?? Root;

    private readonly List<TaskScope> _children = new();
    private readonly ZnClock? _clock;
    private List<Action>? _whenStopped; // 止め終わったら(全タスクの後始末の後に)呼ぶ
    private CancellationTokenSource? _tokenSource;
    // 生きているタスク(実行体を作ってから終わるまで)。侵入型の双方向リスト(追加・削除 O(1))。
    // 待機登録(今どこで待っているか)は各タスクが持つ。
    private ZnTaskRunner? _liveHead;
    private ZnTaskRunner? _liveTail;
    private int _liveCount;

    private TaskScope(string label, object? tag, TaskScope? parent, ZnClock? clock)
    {
        Label = label;
        Tag = tag;
        Parent = parent;
        _clock = clock;
    }

    /// <summary>診断用の名前(script.tasks・Trace)。</summary>
    public string Label { get; }

    /// <summary>作った側が付ける任意の印(ScriptHost はスクリプトの記録を入れて負荷の集計に使う)。</summary>
    public object? Tag { get; }

    public TaskScope? Parent { get; }

    public TaskScopeState State { get; private set; }

    /// <summary>止めている最中か、止め終わった(新しい await・起動はその場でキャンセルになる)。</summary>
    public bool IsStopping => State != TaskScopeState.Active;

    /// <summary>時計(指定が無ければ親から継ぐ)。</summary>
    public ZnClock Clock => _clock ?? Parent?.Clock ?? ZnClock.Game;

    /// <summary>このスコープで生きている(中断中または実行中の)タスクの数(診断・テスト用)。</summary>
    public int LiveTaskCount => _liveCount;

    /// <summary>このスコープで待機登録を持つ(待ち元に付いている)タスクの数(診断・テスト用。止め終わったら 0)。</summary>
    public int RegisteredTaskCount
    {
        get
        {
            int count = 0;
            for (ZnTaskRunner? runner = _liveHead; runner != null; runner = runner.NextInScope)
            {
                if (runner.IsRegistered)
                {
                    count++;
                }
            }
            return count;
        }
    }

    /// <summary>生きている子スコープの数(診断・テスト用)。</summary>
    public int ChildCount => _children.Count;

    /// <summary>
    /// このスコープの寿命のトークン。求められたときに初めて作る。Cancel では同期でキャンセルし、
    /// Abort では次のポンプまで遅らせる(Abort はユーザーコードを同期で走らせないため)。
    /// </summary>
    public CancellationToken Token
    {
        get
        {
            if (_tokenSource == null)
            {
                if (State is TaskScopeState.Canceled or TaskScopeState.Aborted)
                {
                    return new CancellationToken(canceled: true);
                }
                _tokenSource = new CancellationTokenSource();
            }
            return _tokenSource.Token;
        }
    }

    /// <summary>子スコープを作る。親が止まっていれば、子は Canceled で生まれる(そこでの起動は即キャンセル)。</summary>
    public TaskScope CreateChild(string label, object? tag = null, ZnClock? clock = null)
    {
        ZnTaskScheduler.CheckThread();
        var child = new TaskScope(label, tag, this, clock);
        if (IsStopping)
        {
            child.State = TaskScopeState.Canceled;
            return child;
        }
        _children.Add(child);
        return child;
    }

    /// <summary>このスコープを現在のスコープにする(using で戻す)。この間に起動した ZnTask はこのスコープに属する。</summary>
    public TaskScopeActivation Activate()
    {
        ZnTaskScheduler.CheckThread();
        TaskScope? previous = CurrentRaw;
        CurrentRaw = this;
        return new TaskScopeActivation(previous);
    }

    /// <summary>このスコープの子として ZnTask を起動する(ラムダの実行中だけ現在のスコープにする)。</summary>
    public ZnTask Run(Func<ZnTask> factory)
    {
        using (Activate())
        {
            return factory();
        }
    }

    /// <inheritdoc cref="Run(Func{ZnTask})"/>
    public ZnTask<T> Run<T>(Func<ZnTask<T>> factory)
    {
        using (Activate())
        {
            return factory();
        }
    }

    /// <summary>
    /// 正常な終わり方(Docs/Design/ZnTask.md §4.2)。深い子から、同じスコープの中は起動と逆の順に、中断中の各タスクを
    /// 待ち元から外して OperationCanceledException で**同期的に**再開する(finally / using の後始末がこの呼び出しの中で走る)。
    /// 呼び出し元は、この中でユーザーコードが走り再入が起き得ることを前提にする。キャンセルを握りつぶして終わらなかった
    /// タスクは打ち切り、数を返す(CancellationIgnored)。
    /// </summary>
    public CancelResult Cancel()
    {
        ZnTaskScheduler.CheckThread();
        if (State != TaskScopeState.Active || ReferenceEquals(this, Root))
        {
            return default;
        }
        MarkStopping(this, TaskScopeState.Canceling);
        int ignored = CancelSubtree(this, terminal: true);
        return new CancelResult(ignored);
    }

    /// <summary>
    /// 異常時の終わり方(Docs/Design/ZnTask.md §4.3)。中断中のタスクを待ち元から外し、**再開しない**(ユーザーコードを
    /// 一切同期で走らせない)。このスコープのタスクを外から待っていた待ち手には、次の Update のポンプでキャンセルを届ける。
    /// </summary>
    public void Abort()
    {
        ZnTaskScheduler.CheckThread();
        if (State is TaskScopeState.Canceled or TaskScopeState.Aborted || ReferenceEquals(this, Root))
        {
            return;
        }
        MarkStopping(this, TaskScopeState.Aborted);
        var orphaned = new List<ZnTaskRunner>();
        AbortSubtree(this, orphaned);
        foreach (ZnTaskRunner runner in orphaned)
        {
            if (runner.OwnPromise is { } promise && promise.HasObserver)
            {
                ZnTaskScheduler.EnqueueSystem(promise.CancelIfPending);
            }
        }
    }

    /// <summary>根の中身(子スコープと根のタスク)をキャンセルする。根自体は終わらない(プレイ停止・終了処理)。</summary>
    internal void CancelContents()
    {
        State = TaskScopeState.Canceling;
        try
        {
            foreach (TaskScope child in _children.ToArray())
            {
                child.Cancel();
            }
            CancelSubtree(this, terminal: false);
        }
        finally
        {
            State = TaskScopeState.Active;
        }
    }

    /// <summary>
    /// 止め終わったとき(このスコープと子孫のタスクの後始末がすべて済んだ後)に呼ぶ。既に止まっていればその場で呼ぶ。
    /// Cancel では同期で、Abort では次のポンプで呼ぶ(Abort はユーザーコードを同期で走らせない)。
    /// </summary>
    internal void WhenStopped(Action action)
    {
        if (State is TaskScopeState.Canceled or TaskScopeState.Aborted)
        {
            action();
            return;
        }
        (_whenStopped ??= new List<Action>()).Add(action);
    }

    // ===== 生きているタスク(ZnTaskRunner から) =====

    internal void AddLive(ZnTaskRunner runner)
    {
        Debug.Assert(runner.ScopeList == null);
        runner.ScopeList = this;
        runner.PrevInScope = _liveTail;
        runner.NextInScope = null;
        if (_liveTail != null)
        {
            _liveTail.NextInScope = runner;
        }
        else
        {
            _liveHead = runner;
        }
        _liveTail = runner;
        _liveCount++;
    }

    internal void RemoveLive(ZnTaskRunner runner)
    {
        if (!ReferenceEquals(runner.ScopeList, this))
        {
            return;
        }
        if (runner.PrevInScope != null)
        {
            runner.PrevInScope.NextInScope = runner.NextInScope;
        }
        else
        {
            _liveHead = runner.NextInScope;
        }
        if (runner.NextInScope != null)
        {
            runner.NextInScope.PrevInScope = runner.PrevInScope;
        }
        else
        {
            _liveTail = runner.PrevInScope;
        }
        runner.PrevInScope = null;
        runner.NextInScope = null;
        runner.ScopeList = null;
        _liveCount--;
    }

    // ===== 止める =====

    private static void MarkStopping(TaskScope scope, TaskScopeState state)
    {
        scope.State = state;
        foreach (TaskScope child in scope._children)
        {
            MarkStopping(child, state);
        }
    }

    /// <summary>起動と逆の順(Seq の降順)に並べた、生きているタスクのスナップショット。</summary>
    private ZnTaskRunner[] SnapshotLiveNewestFirst()
    {
        if (_liveCount == 0)
        {
            return [];
        }
        var runners = new ZnTaskRunner[_liveCount];
        int index = 0;
        for (ZnTaskRunner? runner = _liveHead; runner != null; runner = runner.NextInScope)
        {
            runners[index++] = runner;
        }
        Array.Sort(runners, static (a, b) => b.Seq.CompareTo(a.Seq));
        return runners;
    }

    private static int CancelSubtree(TaskScope scope, bool terminal)
    {
        int ignored = 0;
        // 深い子から(子の中は作った順の逆)。巻き戻し中に子が増減しても安全なようにスナップショット。
        TaskScope[] children = scope._children.ToArray();
        for (int i = children.Length - 1; i >= 0; i--)
        {
            TaskScope child = children[i];
            if (child.State is TaskScopeState.Canceled or TaskScopeState.Aborted)
            {
                continue;
            }
            child.State = TaskScopeState.Canceling;
            ignored += CancelSubtree(child, terminal: true);
        }
        // トークンの観測者(token.Register の利用者コールバックを含む)へ同期で知らせる(Cancel はユーザーコードを走らせてよい)。
        if (scope._tokenSource is { } source)
        {
            try
            {
                source.Cancel();
            }
            catch (Exception e)
            {
                ZnTaskScheduler.Report($"TaskScope '{scope.Label}': トークンのコールバックが例外を投げました: {e}");
            }
            if (!terminal)
            {
                source.Dispose();
                scope._tokenSource = null; // 根は使い続けるので作り直す
            }
        }
        foreach (ZnTaskRunner runner in scope.SnapshotLiveNewestFirst())
        {
            if (ReferenceEquals(runner.ScopeList, scope) && runner.IsRegistered)
            {
                runner.WakeCanceled();
            }
        }
        // 巻き戻しの後も生きているもの(いま実行中のものを除く)= キャンセルを握りつぶして別の待ちに入った
        // (ZnTask 以外の awaitable で待っているものを含む)。打ち切る。
        foreach (ZnTaskRunner remaining in scope.SnapshotLiveNewestFirst())
        {
            if (!ReferenceEquals(remaining.ScopeList, scope))
            {
                continue; // 巻き戻しの中で終わった(実行体はプールへ戻り、別のタスクに再利用されていることもある)
            }
            if (remaining.Running)
            {
                continue; // 自分のスコープを止めたタスク自身など。次の await で OperationCanceledException を受ける
            }
            ZnTaskScheduler.Report(
                $"CancellationIgnored: スコープ '{scope.Label}' のタスク {remaining.MethodName} がキャンセル後も終わりませんでした(打ち切ります)");
            remaining.Abandon();
            ignored++;
        }
        if (terminal)
        {
            scope.State = TaskScopeState.Canceled;
            scope.Parent?._children.Remove(scope);
            if (scope._whenStopped is { } callbacks)
            {
                scope._whenStopped = null;
                foreach (Action callback in callbacks)
                {
                    callback();
                }
            }
        }
        return ignored;
    }

    private static void AbortSubtree(TaskScope scope, List<ZnTaskRunner> orphaned)
    {
        TaskScope[] children = scope._children.ToArray();
        for (int i = children.Length - 1; i >= 0; i--)
        {
            AbortSubtree(children[i], orphaned);
        }
        foreach (ZnTaskRunner runner in scope.SnapshotLiveNewestFirst())
        {
            if (runner.Running)
            {
                continue; // 実行中のもの(自分のスコープを止めたタスク)は次の await で止まる
            }
            runner.Abandon();
            orphaned.Add(runner);
        }
        if (scope._tokenSource is { } source)
        {
            ZnTaskScheduler.EnqueueSystem(() =>
            {
                try
                {
                    source.Cancel();
                }
                catch (Exception e)
                {
                    ZnTaskScheduler.Report($"TaskScope '{scope.Label}': トークンのコールバックが例外を投げました: {e}");
                }
            });
        }
        scope.State = TaskScopeState.Aborted;
        scope.Parent?._children.Remove(scope);
        if (scope._whenStopped is { } callbacks)
        {
            scope._whenStopped = null;
            foreach (Action callback in callbacks)
            {
                ZnTaskScheduler.EnqueueSystem(callback);
            }
        }
    }

    // ===== 診断 =====

    internal void Dump(System.Text.StringBuilder output, int depth, ref int taskCount)
    {
        string indent = new(' ', depth * 2);
        output.Append(indent).Append(Label);
        if (State != TaskScopeState.Active)
        {
            output.Append(" [").Append(State).Append(']');
        }
        output.Append('\n');
        for (ZnTaskRunner? runner = _liveHead; runner != null; runner = runner.NextInScope)
        {
            taskCount++;
            output.Append(indent).Append("  - ").Append(runner.MethodName)
                .Append("  待ち: ").Append(runner.DescribeWait())
                .Append("  起動 ").Append(runner.StartFrame)
                .Append(" / 最終再開 ").Append(runner.LastResumeFrame)
                .Append('\n');
        }
        foreach (TaskScope child in _children)
        {
            child.Dump(output, depth + 1, ref taskCount);
        }
    }
}
