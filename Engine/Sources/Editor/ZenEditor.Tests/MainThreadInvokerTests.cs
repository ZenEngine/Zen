using System;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Operations;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Tests
{
    /// <summary>
    /// zen.exe のメインスレッド(<see cref="MainThreadInvoker"/>。Operations.md §6f.3)。アセットを書く op(Affinity=Main)は
    /// <see cref="OperationInvoker"/> を通るとこの 1 本で走り、await の継続も同じスレッドへ戻ること。
    /// </summary>
    public sealed class MainThreadInvokerTests : IDisposable
    {
        [Operation("editthread.write", Description = "writes an asset (test)", Target = OperationTarget.Headless)]
        public sealed record WriteRequest : IOperationRequest<ThreadResponse>;

        [Operation("editthread.read", Description = "reads (test)", Target = OperationTarget.Headless, ReadOnly = true)]
        public sealed record ReadRequest : IOperationRequest<ThreadResponse>;

        public sealed record ThreadResponse(int Before, int After);

        /// <summary>await の前後のスレッド id を返す(別スレッドの Task を待っても継続が戻ることを見る)。</summary>
        private sealed class ThreadHandler<TRequest> : IOperationHandler<TRequest, ThreadResponse> where TRequest : IOperationRequest<ThreadResponse>
        {
            public async Task<ThreadResponse> HandleAsync(TRequest request, OperationContext context)
            {
                int before = Environment.CurrentManagedThreadId;
                await Task.Run(() => Thread.Sleep(10));
                return new ThreadResponse(before, Environment.CurrentManagedThreadId);
            }
        }

        /// <summary>作ったスレッドに縛られる singleton の代役(Undo の履歴・AssetManager と同じ性質)。</summary>
        private sealed class ThreadBoundService
        {
            public int CreatedOn { get; } = Environment.CurrentManagedThreadId;
        }

        [Operation("editthread.bound", Description = "writes with a thread-bound dependency (test)", Target = OperationTarget.Headless)]
        public sealed record BoundRequest : IOperationRequest<ThreadResponse>;

        private sealed class BoundHandler(ThreadBoundService bound) : IOperationHandler<BoundRequest, ThreadResponse>
        {
            public Task<ThreadResponse> HandleAsync(BoundRequest request, OperationContext context) =>
                Task.FromResult(new ThreadResponse(bound.CreatedOn, Environment.CurrentManagedThreadId));
        }

        private readonly MainThreadInvoker _edit = new("MainThreadTest");

        public void Dispose() => _edit.Dispose();

        private OperationInvoker BuildInvoker()
        {
            var services = new ServiceCollection();
            services.AddSingleton<IMainThreadInvoker>(_edit); // CliComposition と同じ登録
            services.AddSingleton<ThreadBoundService>();
            services.AddOperationHandler<WriteRequest, ThreadResponse, ThreadHandler<WriteRequest>>();
            services.AddOperationHandler<ReadRequest, ThreadResponse, ThreadHandler<ReadRequest>>();
            services.AddOperationHandler<BoundRequest, ThreadResponse, BoundHandler>();
            return new OperationInvoker(services.BuildServiceProvider());
        }

        // ハンドラ(と、その依存の singleton)の解決はメインスレッドで行う。呼び出しスレッドで解決すると、Undo の履歴のように
        // 作ったスレッドに縛られる singleton が呼び出しスレッドの持ち物になり、メインスレッドで触った途端に落ちる(zen.exe の assets set で実際に踏んだ)。
        [Fact]
        public async Task WriteOperation_ResolvesItsHandlerAndDependencies_OnTheMainThread()
        {
            OperationInvoker invoker = BuildInvoker();
            OperationOutcome outcome = await invoker.InvokeAsync(Descriptor<BoundRequest>(), new BoundRequest());
            Assert.True(outcome.Ok, outcome.Error?.Message);
            var response = (ThreadResponse)outcome.Result!;
            Assert.Equal(_edit.ThreadId, response.Before); // 依存の singleton がメインスレッドで作られた
            Assert.Equal(_edit.ThreadId, response.After);
        }

        [Operation("editthread.undo", Description = "pushes an undo entry (test)", Target = OperationTarget.Headless)]
        public sealed record UndoRequest : IOperationRequest<ThreadResponse>;

        private sealed class UndoHandler(ZenEditor.UndoRedo.IUndoRedo undo) : IOperationHandler<UndoRequest, ThreadResponse>
        {
            public Task<ThreadResponse> HandleAsync(UndoRequest request, OperationContext context)
            {
                undo.Push("test", undo: () => { }, redo: () => { }); // 履歴は作ったスレッド以外からの変更を拒否する
                return Task.FromResult(new ThreadResponse(Environment.CurrentManagedThreadId, Environment.CurrentManagedThreadId));
            }
        }

        // 実物の Undo の履歴(DataModules と同じ singleton 登録)で、zen.exe の assets set が踏んだ失敗の回帰テスト。
        [Fact]
        public async Task WriteOperation_CanPushToTheSharedUndoHistory()
        {
            var services = new ServiceCollection();
            services.AddSingleton<IMainThreadInvoker>(_edit);
            services.AddSingleton<ZenEditor.UndoRedo.IUndoRedo>(_ => new ZenEditor.UndoRedo.UndoRedoHistory());
            services.AddOperationHandler<UndoRequest, ThreadResponse, UndoHandler>();
            OperationInvoker invoker = new(services.BuildServiceProvider());
            OperationOutcome outcome = await invoker.InvokeAsync(Descriptor<UndoRequest>(), new UndoRequest());
            Assert.True(outcome.Ok, outcome.Error?.Message);
            outcome = await invoker.InvokeAsync(Descriptor<UndoRequest>(), new UndoRequest()); // 2 回目も同じ履歴へ
            Assert.True(outcome.Ok, outcome.Error?.Message);
        }

        [Fact]
        public async Task MissingHandler_IsReportedAsNoHandler()
        {
            var services = new ServiceCollection();
            services.AddSingleton<IMainThreadInvoker>(_edit);
            OperationInvoker invoker = new(services.BuildServiceProvider());
            OperationOutcome outcome = await invoker.InvokeAsync(Descriptor<WriteRequest>(), new WriteRequest());
            Assert.False(outcome.Ok);
            Assert.Equal(OperationErrorKind.NoHandler, outcome.Error!.Kind);
        }

        private static OperationDescriptor Descriptor<T>() => OperationDescriptor.FromRequestType(typeof(T))!;

        [Fact]
        public async Task WriteOperation_RunsOnTheEditThread_AndContinuationsReturnToIt()
        {
            OperationInvoker invoker = BuildInvoker();
            OperationOutcome outcome = await invoker.InvokeAsync(Descriptor<WriteRequest>(), new WriteRequest());
            Assert.True(outcome.Ok, outcome.Error?.Message);
            var response = (ThreadResponse)outcome.Result!;
            Assert.Equal(_edit.ThreadId, response.Before);
            Assert.Equal(_edit.ThreadId, response.After); // Task.Run を待った後もメインスレッドへ戻る
            Assert.NotEqual(Environment.CurrentManagedThreadId, response.Before);
        }

        [Fact]
        public async Task ReadOperation_StaysOnTheCallerThread()
        {
            OperationInvoker invoker = BuildInvoker();
            OperationOutcome outcome = await invoker.InvokeAsync(Descriptor<ReadRequest>(), new ReadRequest());
            Assert.True(outcome.Ok, outcome.Error?.Message);
            var response = (ThreadResponse)outcome.Result!;
            Assert.NotEqual(_edit.ThreadId, response.Before); // 読み取りは並行のまま(§3.1)
        }

        [Fact]
        public async Task Exception_PropagatesToTheCaller_AndTheThreadKeepsRunning()
        {
            InvalidOperationException thrown = await Assert.ThrowsAsync<InvalidOperationException>(
                () => _edit.InvokeAsync<int>(() => throw new InvalidOperationException("boom"), CancellationToken.None));
            Assert.Equal("boom", thrown.Message);
            Assert.Null(_edit.Fault); // Run の例外は呼び出し側へ返り、スレッドの Fault にはならない
            int next = await _edit.RunAsync(() => Environment.CurrentManagedThreadId);
            Assert.Equal(_edit.ThreadId, next);
        }

        [Fact]
        public async Task CanceledBeforeStart_DoesNotRun()
        {
            using var cts = new CancellationTokenSource();
            cts.Cancel();
            bool ran = false;
            await Assert.ThrowsAnyAsync<OperationCanceledException>(
                () => _edit.InvokeAsync(() => { ran = true; return Task.FromResult(0); }, cts.Token));
            Assert.False(ran);
        }

        [Fact]
        public async Task CanceledWhileQueued_DoesNotRun()
        {
            // メインスレッドを塞いでおき、その間に投入した処理のトークンを取り消してから塞ぎを解く = キューで待った処理は開始直前の検査で止まる。
            using var cts = new CancellationTokenSource();
            using var release = new ManualResetEventSlim(false);
            Task<int> blocker = _edit.RunAsync(() => { release.Wait(); return 1; });
            bool ran = false;
            Task<int> queued = _edit.InvokeAsync(() => { ran = true; return Task.FromResult(2); }, cts.Token);
            cts.Cancel();
            release.Set();
            Assert.Equal(1, await blocker);
            await Assert.ThrowsAnyAsync<OperationCanceledException>(() => queued);
            Assert.False(ran);
        }
    }
}
