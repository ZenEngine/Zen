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

        private readonly MainThreadInvoker _edit = new("MainThreadTest");

        public void Dispose() => _edit.Dispose();

        private OperationInvoker BuildInvoker()
        {
            var services = new ServiceCollection();
            services.AddSingleton<IMainThreadInvoker>(_edit); // CliComposition と同じ登録
            services.AddOperationHandler<WriteRequest, ThreadResponse, ThreadHandler<WriteRequest>>();
            services.AddOperationHandler<ReadRequest, ThreadResponse, ThreadHandler<ReadRequest>>();
            return new OperationInvoker(services.BuildServiceProvider());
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
