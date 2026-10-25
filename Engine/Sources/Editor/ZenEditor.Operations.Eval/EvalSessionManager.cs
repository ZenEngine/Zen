using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Linq;
using System.Reflection;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.CodeAnalysis.CSharp.Scripting;
using Microsoft.CodeAnalysis.Scripting;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Operations.Eval
{
    /// <summary>
    /// eval セッション(変数を保持する REPL 的継続)。**セッションごとに 1 スレッド**。
    /// timeout はスレッドを止められない(協調キャンセル不能な同期ループは残る)ので、セッションを dead にして放棄し、
    /// 放棄が <see cref="MaxAbandonedThreads"/> を超えたら eval 全体を拒否する(エディタ再起動を要求)。
    /// UI を触るスクリプトは <see cref="IMainThreadInvoker"/> 経由で UI スレッドに乗せる(<c>Api</c> のサービスの多くは UI 親和)。
    /// </summary>
    public sealed class EvalSessionManager : IDisposable
    {
        public const int MaxAbandonedThreads = 4;

        private readonly Func<EditorApi> _apiFactory;
        private readonly IMainThreadInvoker? _ui;
        private readonly ConcurrentDictionary<string, Session> _sessions = new(StringComparer.Ordinal);
        private int _abandoned;

        public EvalSessionManager(Func<EditorApi> apiFactory, IMainThreadInvoker? ui)
        {
            _apiFactory = apiFactory;
            _ui = ui;
        }

        public int AbandonedThreads => _abandoned;

        public sealed record EvalResult(object? Value, string Output);

        public async Task<EvalResult> EvaluateAsync(string sessionName, string code, TimeSpan timeout, CancellationToken ct)
        {
            if (_abandoned > MaxAbandonedThreads)
            {
                throw new OperationException(
                    $"eval is disabled: {_abandoned} sessions timed out and their threads are still running. Restart the editor.",
                    OperationExitCode.EvalException);
            }
            Session session = _sessions.GetOrAdd(sessionName, name => new Session(name, _apiFactory(), _ui));
            if (session.Dead)
            {
                throw new OperationException($"eval session '{sessionName}' is dead (a previous call timed out). Use another --session.",
                    OperationExitCode.EvalException);
            }

            using var timeoutCts = new CancellationTokenSource(timeout);
            using CancellationTokenSource linked = CancellationTokenSource.CreateLinkedTokenSource(ct, timeoutCts.Token);
            Task<EvalResult> run = session.EnqueueAsync(code, linked.Token);
            Task finished = await Task.WhenAny(run, Task.Delay(Timeout.InfiniteTimeSpan, linked.Token).ContinueWith(_ => { }, TaskScheduler.Default)).ConfigureAwait(false);
            if (!run.IsCompleted)
            {
                // 打ち切り: セッションは dead のまま辞書に残す(同名での再生成を許さない=以後は -32002 相当)。
                // スレッドは止められない(停止保証なし)。
                session.MarkDead();
                Interlocked.Increment(ref _abandoned);
                throw new OperationException(
                    $"eval timed out after {timeout.TotalSeconds:0.#}s; session '{sessionName}' is now dead and its thread may still be running.",
                    OperationExitCode.Timeout);
            }
            try
            {
                return await run.ConfigureAwait(false);
            }
            catch (OperationCanceledException) when (timeoutCts.IsCancellationRequested)
            {
                // コンパイル/await 境界で協調キャンセルが効いた(スレッドは解放済み=セッションは生きている)。
                throw new OperationException($"eval timed out after {timeout.TotalSeconds:0.#}s (cancelled cooperatively).",
                    OperationExitCode.Timeout);
            }
            catch (CompilationErrorException ex)
            {
                throw new OperationException("compile error: " + string.Join("; ", ex.Diagnostics.Select(d => d.ToString())),
                    OperationExitCode.EvalException, ex);
            }
            catch (Exception ex) when (ex is not OperationException and not OperationCanceledException)
            {
                throw new OperationException($"{ex.GetType().Name}: {ex.Message}", OperationExitCode.EvalException, ex);
            }
        }

        public void Dispose()
        {
            foreach (Session s in _sessions.Values)
            {
                s.MarkDead();
            }
            _sessions.Clear();
        }

        private sealed class Session
        {
            private readonly EditorApi _api;
            private readonly IMainThreadInvoker? _ui;
            private readonly BlockingCollection<(string Code, CancellationToken Ct, TaskCompletionSource<EvalResult> Tcs)> _queue = new();
            private readonly Thread _thread;
            private ScriptState<object>? _state;
            private volatile bool _dead;

            public Session(string name, EditorApi api, IMainThreadInvoker? ui)
            {
                _api = api;
                _ui = ui;
                _thread = new Thread(Loop) { IsBackground = true, Name = "zen-eval:" + name };
                _thread.Start();
            }

            public bool Dead => _dead;

            public Task<EvalResult> EnqueueAsync(string code, CancellationToken ct)
            {
                var tcs = new TaskCompletionSource<EvalResult>(TaskCreationOptions.RunContinuationsAsynchronously);
                _queue.Add((code, ct, tcs));
                return tcs.Task;
            }

            public void MarkDead()
            {
                _dead = true;
                _queue.CompleteAdding();
            }

            private void Loop()
            {
                foreach ((string code, CancellationToken ct, TaskCompletionSource<EvalResult> tcs) in _queue.GetConsumingEnumerable())
                {
                    if (_dead)
                    {
                        tcs.TrySetCanceled();
                        continue;
                    }
                    try
                    {
                        tcs.TrySetResult(Run(code, ct).GetAwaiter().GetResult());
                    }
                    catch (Exception ex)
                    {
                        tcs.TrySetException(ex);
                    }
                }
            }

            private async Task<EvalResult> Run(string code, CancellationToken ct)
            {
                _api.ClearOutput();
                // 既定は UI スレッドで実行(Api のサービスは UI 親和)。UI が無いホスト(テスト)は現在のスレッド。
                Func<Task<object?>> body = async () =>
                {
                    _state = _state == null
                        ? await CSharpScript.RunAsync<object>(code, Options(), _api, typeof(EditorApi), ct).ConfigureAwait(false)
                        : await _state.ContinueWithAsync<object>(code, Options(), ct).ConfigureAwait(false);
                    return _state.ReturnValue;
                };
                object? value = _ui != null ? await _ui.InvokeAsync(body, ct).ConfigureAwait(false) : await body().ConfigureAwait(false);
                return new EvalResult(value, _api.Output);
            }

            private static ScriptOptions? _options;

            private static ScriptOptions Options()
            {
                if (_options != null)
                {
                    return _options;
                }
                // ロード済みの ZenEditor.* + 主要 BCL を参照。既定 using は observation に必要な名前空間。
                Assembly[] references = AppDomain.CurrentDomain.GetAssemblies()
                    .Where(a => !a.IsDynamic && !string.IsNullOrEmpty(a.Location))
                    .Where(a => a.GetName().Name is { } n && (n.StartsWith("ZenEditor.", StringComparison.Ordinal)
                        || n is "System.Runtime" or "System.Collections" or "System.Linq" or "System.Text.Json" or "netstandard"))
                    .ToArray();
                _options = ScriptOptions.Default
                    .AddReferences(references)
                    .AddImports("System", "System.Linq", "System.Collections.Generic",
                        "ZenEditor.Core", "ZenEditor.Core.Assets", "ZenEditor.Core.Services", "ZenEditor.UI", "ZenEditor.Operations.Eval");
                return _options;
            }
        }
    }
}
