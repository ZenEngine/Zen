using System.Runtime.CompilerServices;
using ZenManaged;
using ZenManaged.Testing;
using Xunit;

[assembly: Xunit.CollectionBehavior(DisableTestParallelization = true)]

namespace ZenManaged.Tests;

/// <summary>ZnTask のスコープ・Cancel / Abort・待機登録・組み合わせ(Docs/Design/ZnTask.md §9)。</summary>
public sealed class ZnTaskScopeTests : IDisposable
{
    private readonly List<string> _log = new();

    public ZnTaskScopeTests() => ZnTaskTestHost.Reset();

    public void Dispose() => ZnTaskTestHost.Reset();

    private TaskScope NewScope(string label = "Test") => TaskScope.Root.CreateChild(label);

    // ===== 1. 各プリミティブで待っている最中の Cancel =====

    [Fact]
    public void Cancel_DuringNextFrame_RunsFinallyOnce()
    {
        TaskScope scope = NewScope();
        ZnTask task = scope.Run(() => WaitFrames("a", 100));
        ZnTaskTestHost.Frame();
        CancelResult result = scope.Cancel();
        Assert.True(result.IsClean);
        Assert.Equal(["a:finally"], _log);
        Assert.Throws<OperationCanceledException>(() => task.GetAwaiter().GetResult());
        Assert.Equal(0, scope.LiveTaskCount);
    }

    [Fact]
    public void Cancel_DuringDelay_RunsFinallyOnce()
    {
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await ZnTask.Delay(10.0f); _log.Add("resumed"); }
            finally { _log.Add("finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();
        scope.Cancel();
        Assert.Equal(["finally"], _log);
        for (int i = 0; i < 5; i++) { ZnTaskTestHost.Frame(1.0); }
        Assert.Equal(["finally"], _log);
    }

    [Fact]
    public void Cancel_DuringWaitUntil_RunsFinallyOnce()
    {
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await ZnTask.WaitUntil(static () => false); }
            finally { _log.Add("finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();
        scope.Cancel();
        Assert.Equal(["finally"], _log);
        Assert.Equal(0, scope.RegisteredTaskCount);
    }

    // ===== 2・3. 別の ZnTask を待っている最中の Cancel / Abort(待ち元が終わらなくても止まる) =====

    [Fact]
    public void Cancel_WhileAwaitingForeignScopeTask_StopsEvenIfSourceNeverCompletes()
    {
        TaskScope other = NewScope("Other");
        ZnTask never = other.Run(() => WaitFrames("inner", int.MaxValue));
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await never; _log.Add("outer:resumed"); }
            finally { _log.Add("outer:finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();

        scope.Cancel();

        Assert.Equal(["outer:finally"], _log);
        Assert.Equal(0, scope.LiveTaskCount);
        Assert.Equal(1, other.LiveTaskCount); // 借りた側(await された側)は止めない
        other.Cancel();
        Assert.Equal(["outer:finally", "inner:finally"], _log);
    }

    [Fact]
    public void Abort_WhileAwaitingOtherTask_DetachesWithoutRunningUserCode()
    {
        TaskScope other = NewScope("Other");
        var gate = new Gate();
        ZnTask source = other.Run(() => WaitGate(gate, "inner"));
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await source; _log.Add("outer:resumed"); }
            finally { _log.Add("outer:finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();

        scope.Abort();

        Assert.Empty(_log);
        Assert.Equal(0, scope.LiveTaskCount);
        Assert.Equal(TaskScopeState.Aborted, scope.State);
        // 待ち元が後で終わっても、打ち切った側は再開しない。
        gate.Open = true;
        ZnTaskTestHost.Frame();
        ZnTaskTestHost.Frame();
        Assert.Equal(["inner:done"], _log);
    }

    // ===== 4. 入れ子(A→B→C)で Cancel が C まで届く =====

    [Fact]
    public void Cancel_NestedChain_UnwindsInnermostFirst()
    {
        TaskScope scope = NewScope();
        scope.Run(() => Chain("A", 3)).Forget();
        ZnTaskTestHost.Frame();

        scope.Cancel();

        Assert.Equal(["C:finally", "B:finally", "A:finally"], _log);
        Assert.Equal(0, scope.LiveTaskCount);
    }

    private async ZnTask Chain(string name, int depth)
    {
        try
        {
            if (depth > 1)
            {
                await Chain(((char)(name[0] + 1)).ToString(), depth - 1);
            }
            else
            {
                await ZnTask.WaitUntil(static () => false);
            }
        }
        finally
        {
            _log.Add(name + ":finally");
        }
    }

    // ===== 5. Cancel で finally が 1 回 / Abort では 0 回 =====

    [Fact]
    public void Abort_NeverRunsFinally()
    {
        TaskScope scope = NewScope();
        scope.Run(() => WaitFrames("a", 100)).Forget();
        ZnTaskTestHost.Frame();
        scope.Abort();
        for (int i = 0; i < 3; i++) { ZnTaskTestHost.Frame(); }
        Assert.Empty(_log);
        Assert.Equal(0, scope.LiveTaskCount);
    }

    // ===== 6. キャンセルを握りつぶすと CancellationIgnored =====

    [Fact]
    public void Cancel_SwallowedCancellation_IsReportedAndAborted()
    {
        TaskScope scope = NewScope();
        var foreign = new ForeignAwaitable();
        scope.Run(async () =>
        {
            try { await ZnTask.NextFrame(); await ZnTask.NextFrame(); }
            catch (OperationCanceledException) { _log.Add("swallowed"); }
            await foreign; // ZnTask 以外の待ちで生き延びる(アナライザが禁じる形)
            _log.Add("survived");
        }).Forget();
        ZnTaskTestHost.Frame();

        CancelResult result = scope.Cancel();

        Assert.Equal(1, result.IgnoredTasks);
        Assert.Contains(ZnTaskTestHost.Reports, r => r.Contains("CancellationIgnored"));
        Assert.Equal(0, scope.LiveTaskCount);
        foreign.Continue(); // 打ち切った後に外の awaitable が再開しようとしても走らない
        Assert.Equal(["swallowed"], _log);
    }

    [Fact]
    public void AwaitAfterCancel_ThrowsImmediately()
    {
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await ZnTask.NextFrame(); await ZnTask.NextFrame(); }
            catch (OperationCanceledException) { _log.Add("first"); }
            try { await ZnTask.Delay(1.0f); }
            catch (OperationCanceledException) { _log.Add("second-immediate"); }
        }).Forget();
        ZnTaskTestHost.Frame();
        CancelResult result = scope.Cancel();
        Assert.True(result.IsClean);
        Assert.Equal(["first", "second-immediate"], _log);
    }

    // ===== 7. 取り外された寿命のタスクは蘇らない =====

    [Fact]
    public void CanceledScope_TasksNeverResumeAfterReplacement()
    {
        TaskScope first = NewScope("Component#1");
        first.Run(() => WaitFrames("old", 1000)).Forget();
        ZnTaskTestHost.Frame();
        first.Cancel();
        TaskScope second = NewScope("Component#1"); // 同じ個体の付け直し
        second.Run(() => WaitFrames("new", 2)).Forget();
        for (int i = 0; i < 4; i++) { ZnTaskTestHost.Frame(); }
        Assert.Equal(["old:finally", "new:done", "new:finally"], _log);
    }

    // ===== 8. 停止順: 深い子スコープが先・同じスコープは起動と逆順 =====

    [Fact]
    public void Cancel_StopsDeepestChildFirst_ThenReverseStartOrder()
    {
        TaskScope parent = NewScope("Parent");
        TaskScope child = parent.CreateChild("Child");
        TaskScope grandChild = child.CreateChild("GrandChild");
        parent.Run(() => WaitFrames("p1", 100)).Forget();
        parent.Run(() => WaitFrames("p2", 100)).Forget();
        child.Run(() => WaitFrames("c1", 100)).Forget();
        grandChild.Run(() => WaitFrames("g1", 100)).Forget();
        ZnTaskTestHost.Frame();

        parent.Cancel();

        Assert.Equal(["g1:finally", "c1:finally", "p2:finally", "p1:finally"], _log);
        Assert.Equal(TaskScopeState.Canceled, child.State);
        Assert.Equal(0, parent.ChildCount);
    }

    // ===== 9. Race =====

    [Fact]
    public void Race_CancelsLosersAndReturnsWinnerIndex()
    {
        TaskScope scope = NewScope();
        int winner = -1;
        scope.Run(async () =>
        {
            winner = await ZnTask.Race(() => WaitFrames("slow", 10), () => WaitFrames("fast", 1));
            _log.Add("race:done");
        }).Forget();
        for (int i = 0; i < 3; i++) { ZnTaskTestHost.Frame(); }
        Assert.Equal(1, winner);
        Assert.Equal(["fast:done", "fast:finally", "slow:finally", "race:done"], _log);
        Assert.Equal(0, scope.ChildCount);
    }

    [Fact]
    public void Race_WinnerFailurePropagates()
    {
        TaskScope scope = NewScope();
        Exception? caught = null;
        scope.Run(async () =>
        {
            try { await ZnTask.Race(() => WaitFrames("slow", 10), () => FailAfter(1)); }
            catch (InvalidOperationException e) { caught = e; }
        }).Forget();
        for (int i = 0; i < 3; i++) { ZnTaskTestHost.Frame(); }
        Assert.NotNull(caught);
        Assert.Equal(["slow:finally"], _log);
    }

    [Fact]
    public void Race_OuterCancelStopsAllRacers()
    {
        TaskScope scope = NewScope();
        scope.Run(async () =>
        {
            try { await ZnTask.Race(() => WaitFrames("a", 10), () => WaitFrames("b", 10)); }
            finally { _log.Add("outer:finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();
        scope.Cancel();
        Assert.Contains("a:finally", _log);
        Assert.Contains("b:finally", _log);
        Assert.Equal("outer:finally", _log[^1]);
        Assert.Equal(0, scope.LiveTaskCount);
    }

    [Fact]
    public void Race_ValueVersionReturnsIndexAndValue()
    {
        TaskScope scope = NewScope();
        (int Index, int Value) result = default;
        scope.Run(async () => { result = await ZnTask.Race(() => ValueAfter(3, 30), () => ValueAfter(1, 10)); }).Forget();
        for (int i = 0; i < 4; i++) { ZnTaskTestHost.Frame(); }
        Assert.Equal((1, 10), result);
    }

    // ===== 10. WhenAll は借りたタスクを止めない =====

    [Fact]
    public void WhenAll_OuterCancelDoesNotStopBorrowedTasks()
    {
        TaskScope owner = NewScope("Owner");
        ZnTask a = owner.Run(() => WaitFrames("a", 3));
        ZnTask b = owner.Run(() => WaitFrames("b", 3));
        TaskScope waiter = NewScope("Waiter");
        waiter.Run(async () =>
        {
            try { await ZnTask.WhenAll(a, b); _log.Add("all"); }
            finally { _log.Add("waiter:finally"); }
        }).Forget();
        ZnTaskTestHost.Frame();

        waiter.Cancel();
        Assert.Equal(["waiter:finally"], _log);
        for (int i = 0; i < 4; i++) { ZnTaskTestHost.Frame(); }
        Assert.Equal(["waiter:finally", "a:done", "a:finally", "b:done", "b:finally"], _log);
        Assert.DoesNotContain(ZnTaskTestHost.Reports, r => r.Contains("faulted"));
    }

    // ===== 11. Abort したスコープのタスクを外から待つ側は次のポンプでキャンセルを受ける =====

    [Fact]
    public void Abort_OutsideAwaiterGetsCancellationOnNextPump()
    {
        TaskScope aborted = NewScope("Aborted");
        ZnTask victim = aborted.Run(() => WaitFrames("victim", 100));
        TaskScope outside = NewScope("Outside");
        outside.Run(async () =>
        {
            try { await victim; _log.Add("outside:resumed"); }
            catch (OperationCanceledException) { _log.Add("outside:canceled"); }
        }).Forget();
        ZnTaskTestHost.Frame();

        aborted.Abort();
        Assert.Empty(_log); // その場では走らない

        ZnTaskTestHost.Frame();
        Assert.Equal(["outside:canceled"], _log);
    }

    // ===== 12. 止まったスコープでの起動・await =====

    [Fact]
    public void StartInCanceledScope_ReturnsCanceledTaskWithoutRunningBody()
    {
        TaskScope scope = NewScope();
        scope.Cancel();
        ZnTask task = scope.Run(async () => { _log.Add("body"); await ZnTask.NextFrame(); });
        Assert.Empty(_log);
        Assert.Throws<OperationCanceledException>(() => task.GetAwaiter().GetResult());
        TaskScope child = scope.CreateChild("LateChild");
        Assert.Equal(TaskScopeState.Canceled, child.State);
    }

    // ===== 13. Delay は double の期限(長時間でもずれない) =====

    [Fact]
    public void Delay_UsesDoubleDeadline_AfterTenHours()
    {
        ZnClock.Game.Advance(36000.0); // 10 時間
        TaskScope scope = NewScope();
        int resumedFrame = -1;
        int frame = 0;
        scope.Run(async () => { await ZnTask.Delay(0.4f); resumedFrame = frame; }).Forget();
        for (frame = 1; frame <= 30 && resumedFrame < 0; frame++)
        {
            ZnTaskTestHost.Frame(1.0 / 60.0);
            if (resumedFrame >= 0) { break; }
        }
        Assert.Equal(24, resumedFrame);
    }

    // ===== 15. シミュレーションのスレッド以外からの操作 =====

    [Fact]
    public void OperationsFromOtherThread_Throw()
    {
        TaskScope scope = NewScope();
        Exception? caught = null;
        var thread = new Thread(() =>
        {
            try { scope.Cancel(); }
            catch (Exception e) { caught = e; }
        });
        thread.Start();
        thread.Join();
        Assert.IsType<InvalidOperationException>(caught);
        Assert.Equal(TaskScopeState.Active, scope.State);
    }

    // ===== 16. トークン =====

    [Fact]
    public void Token_ForgottenStillStopsByScope()
    {
        TaskScope scope = NewScope();
        scope.Run(() => WaitFrames("no-token", 100)).Forget(); // トークンを渡さない
        ZnTaskTestHost.Frame();
        scope.Cancel();
        Assert.Equal(["no-token:finally"], _log);
    }

    [Fact]
    public void Token_UserSourceCanceledOnOtherThread_ResumesOnNextPumpOnSimulationThread()
    {
        TaskScope scope = NewScope();
        using var source = new CancellationTokenSource();
        int resumedThread = 0;
        scope.Run(async () =>
        {
            try { await ZnTask.Delay(100.0f, source.Token); }
            catch (OperationCanceledException) { resumedThread = Environment.CurrentManagedThreadId; }
        }).Forget();
        ZnTaskTestHost.Frame();
        var thread = new Thread(source.Cancel);
        thread.Start();
        thread.Join();
        Assert.Equal(0, resumedThread); // Register では再開しない
        ZnTaskTestHost.Frame();
        Assert.Equal(Environment.CurrentManagedThreadId, resumedThread);
        Assert.Equal(TaskScopeState.Active, scope.State); // 利用者のトークンではスコープは終わらない
    }

    [Fact]
    public void Token_CancelRunsRegisterCallbackSynchronously_AbortDefersIt()
    {
        TaskScope canceled = NewScope("Canceled");
        canceled.Token.Register(() => _log.Add("cancel-callback"));
        canceled.Cancel();
        Assert.Equal(["cancel-callback"], _log);

        _log.Clear();
        TaskScope aborted = NewScope("Aborted");
        aborted.Token.Register(() => _log.Add("abort-callback"));
        aborted.Abort();
        Assert.Empty(_log);
        ZnTaskTestHost.Frame();
        Assert.Equal(["abort-callback"], _log);
    }

    [Fact]
    public void Token_OfCanceledScopeIsCanceled()
    {
        TaskScope scope = NewScope();
        scope.Cancel();
        Assert.True(scope.Token.IsCancellationRequested);
    }

    // ===== 17. 待機登録はどの終わり方でも 0 =====

    [Fact]
    public void Registrations_AreZeroAfterEveryKindOfEnding()
    {
        TaskScope scope = NewScope();
        scope.Run(() => WaitFrames("done", 1)).Forget();
        scope.Run(() => FailAfter(1)).Forget();
        scope.Run(() => WaitFrames("canceled", 100)).Forget();
        ZnTaskTestHost.Frame();
        ZnTaskTestHost.Frame();
        Assert.Equal(1, scope.LiveTaskCount);
        scope.Cancel();
        Assert.Equal(0, scope.LiveTaskCount);
        Assert.Equal(0, scope.RegisteredTaskCount);

        TaskScope aborted = NewScope("Aborted");
        aborted.Run(() => WaitFrames("x", 100)).Forget();
        ZnTaskTestHost.Frame();
        aborted.Abort();
        Assert.Equal(0, aborted.LiveTaskCount);
        Assert.Equal(0, aborted.RegisteredTaskCount);
    }

    // ===== 18. Tracker =====

    [Fact]
    public void Tracker_ShowsScopeTreeAndWaitSource()
    {
        TaskScope scope = NewScope("Player#42");
        TaskScope state = scope.CreateChild("Attack#7");
        state.Run(() => DelayAsync(0.2f)).Forget();
        string dump = ZnTaskTestHost.DescribeTasks();
        Assert.Contains("Player#42", dump);
        Assert.Contains("Attack#7", dump);
        Assert.Contains("DelayAsync", dump);
        Assert.Contains("Delay(", dump);
    }

    // ===== 既存の意味論(移行後も保つ) =====

    [Fact]
    public void RootCancelContents_CancelsEverythingAndRootStaysActive()
    {
        TaskScope scope = NewScope();
        scope.Run(() => WaitFrames("child", 100)).Forget();
        WaitFrames("root", 100).Forget(); // 根に属する
        ZnTaskTestHost.Frame();
        ZnTaskTestHost.CancelAll();
        Assert.Contains("child:finally", _log);
        Assert.Contains("root:finally", _log);
        Assert.Equal(TaskScopeState.Active, TaskScope.Root.State);
        Assert.Equal(TaskScopeState.Canceled, scope.State);
    }

    [Fact]
    public void NextFrame_ResumesOnNextPumpOnly()
    {
        int count = 0;
        NewScope().Run(async () => { await ZnTask.NextFrame(); count++; await ZnTask.NextFrame(); count++; }).Forget();
        Assert.Equal(0, count);
        ZnTaskTestHost.Frame();
        Assert.Equal(1, count);
        ZnTaskTestHost.Frame();
        Assert.Equal(2, count);
    }

    [Fact]
    public void ValueTask_ReturnsValue()
    {
        int value = 0;
        NewScope().Run(async () => { value = await ValueAfter(2, 42); }).Forget();
        for (int i = 0; i < 3; i++) { ZnTaskTestHost.Frame(); }
        Assert.Equal(42, value);
    }

    // ===== 補助 =====

    private async ZnTask WaitFrames(string name, int frames)
    {
        try
        {
            for (int i = 0; i < frames; i++)
            {
                await ZnTask.NextFrame();
            }
            _log.Add(name + ":done");
        }
        finally
        {
            _log.Add(name + ":finally");
        }
    }

    private static async ZnTask DelayAsync(float seconds) => await ZnTask.Delay(seconds);

    private async ZnTask WaitGate(Gate gate, string name)
    {
        await ZnTask.WaitUntil(() => gate.Open);
        _log.Add(name + ":done");
    }

    private static async ZnTask FailAfter(int frames)
    {
        for (int i = 0; i < frames; i++)
        {
            await ZnTask.NextFrame();
        }
        throw new InvalidOperationException("boom");
    }

    private static async ZnTask<int> ValueAfter(int frames, int value)
    {
        for (int i = 0; i < frames; i++)
        {
            await ZnTask.NextFrame();
        }
        return value;
    }

    private sealed class Gate
    {
        public bool Open;
    }

    /// <summary>ZnTask 以外の awaitable(継続を手で呼ぶ)。</summary>
    private sealed class ForeignAwaitable : INotifyCompletion
    {
        private Action? _continuation;

        public ForeignAwaitable GetAwaiter() => this;

        public bool IsCompleted => false;

        public void OnCompleted(Action continuation) => _continuation = continuation;

        public void GetResult() { }

        public void Continue() => _continuation?.Invoke();
    }
}
