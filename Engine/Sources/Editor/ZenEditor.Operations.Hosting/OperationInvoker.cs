using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Operations.Hosting
{
    /// <summary>
    /// 契約アセンブリ(ZenEditor.Operations)以外で operation の契約([Operation] の request 型)を持つアセンブリ(= プラグイン)。
    /// 実行ホストの組み立て側が DI に登録し、ホストがカタログへ足す(登録しないとそのホストの一覧にも実行にも載らない)。
    /// </summary>
    public sealed record OperationContractAssembly(System.Reflection.Assembly Assembly);

    /// <summary>Affinity=Main のハンドラをメインスレッドで走らせる口(エディタ = Avalonia Dispatcher、zen.exe = <see cref="MainThreadInvoker"/> の専用スレッド)。</summary>
    public interface IMainThreadInvoker
    {
        Task<T> InvokeAsync<T>(Func<Task<T>> func, CancellationToken cancellation);
    }

    /// <summary>
    /// operation を実行する唯一の経路。ハンドラは <see cref="OperationDescriptor.HandlerType"/> で DI から解決する。
    /// capability 検査 → affinity → timeout/cancel → 例外を <see cref="OperationOutcome"/> へ。
    /// ハンドラが投げる例外はここで必ず outcome に変換され、呼び出し側へは伝播しない。
    /// </summary>
    public sealed class OperationInvoker
    {
        private readonly IServiceProvider _services;
        private readonly IReadOnlySet<string> _capabilities;
        private readonly IMainThreadInvoker? _ui;
        private readonly IOperationPolicy _policy;
        private readonly SemaphoreSlim _assetWrites = new(1, 1);

        public OperationInvoker(IServiceProvider services, IReadOnlySet<string>? capabilities = null, IMainThreadInvoker? ui = null,
            IOperationPolicy? policy = null)
        {
            _services = services;
            _capabilities = capabilities ?? new HashSet<string>();
            _ui = ui ?? services.GetService<IMainThreadInvoker>();
            // 実行方針(AgentOperations.md §8)。全入口がこの 1 点を通る = CLI / JSON-RPC / MCP / eval / script で同じ判定。
            _policy = policy ?? services.GetService<IOperationPolicy>() ?? OperationPolicy.AllowAll;
        }

        public IOperationPolicy Policy => _policy;

        public IReadOnlySet<string> Capabilities => _capabilities;

        public async Task<OperationOutcome> InvokeAsync(OperationDescriptor descriptor, object request, CancellationToken external = default)
        {
            if (_policy.Check(descriptor) is { } denied)
            {
                return OperationOutcome.Failure(descriptor, denied);
            }
            foreach (string capability in descriptor.Capabilities)
            {
                if (!_capabilities.Contains(capability))
                {
                    return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.CapabilityMissing,
                        $"Operation '{descriptor.Name}' requires capability '{capability}', which is not enabled on this host."));
                }
            }

            // ハンドラの有無はここで確かめるが、**実体の解決はハンドラを走らせるスレッドで行う**(下の run)。ハンドラが引く singleton
            // (Undo の履歴 = 作ったスレッドに縛られる、AssetManager)が、初回の解決で呼び出しスレッドの持ち物になってしまうのを防ぐ。
            bool registered = _services.GetService<IServiceProviderIsService>() is { } check
                ? check.IsService(descriptor.HandlerType)
                : _services.GetService(descriptor.HandlerType) != null; // 有無を問えないコンテナだけ、ここで解決して確かめる
            if (!registered)
            {
                return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.NoHandler,
                    $"No handler is registered for operation '{descriptor.Name}' on this host."));
            }

            using var timeout = new CancellationTokenSource();
            using CancellationTokenSource linked = CancellationTokenSource.CreateLinkedTokenSource(external, timeout.Token);
            if (descriptor.Timeout != Timeout.InfiniteTimeSpan)
            {
                timeout.CancelAfter(descriptor.Timeout);
            }
            var context = new OperationContext(linked.Token, _capabilities);

            // アセットを書く op はホストの中で 1 つずつ(Operations.md §3.1)。ハンドラは「読む → 変える → 確定」の途中で await しうる
            // (ロード待ち・保存)ので、UI スレッドで走るだけでは要求どうしが交互に進み、同じアセットへの部分更新が後勝ちで消える。
            bool serialized = descriptor.EditorOwnsWrites;
            if (serialized)
            {
                try
                {
                    await _assetWrites.WaitAsync(linked.Token).ConfigureAwait(false);
                }
                catch (OperationCanceledException) when (timeout.IsCancellationRequested && !external.IsCancellationRequested)
                {
                    return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.Timeout,
                        $"Operation '{descriptor.Name}' timed out after {descriptor.Timeout.TotalSeconds:0.#}s waiting for another asset write to finish.",
                        nameof(TimeoutException), OperationExitCode.Timeout), context.Diagnostics);
                }
                catch (OperationCanceledException exception)
                {
                    return OperationOutcome.FromException(descriptor, exception, context.Diagnostics);
                }
            }

            try
            {
                Func<Task<object?>> run = () =>
                {
                    if (_services.GetService(descriptor.HandlerType) is not IOperationHandler handler)
                    {
                        throw new InvalidOperationException($"No handler is registered for operation '{descriptor.Name}' on this host.");
                    }
                    return handler.HandleObjectAsync(request, context);
                };
                object? result = descriptor.Affinity switch
                {
                    ThreadAffinity.Main when _ui != null => await _ui.InvokeAsync(run, linked.Token).ConfigureAwait(false),
                    ThreadAffinity.Worker => await Task.Run(run, linked.Token).ConfigureAwait(false),
                    _ => await run().ConfigureAwait(false),
                };
                return OperationOutcome.Success(descriptor, result, context.Diagnostics);
            }
            catch (OperationCanceledException) when (timeout.IsCancellationRequested && !external.IsCancellationRequested)
            {
                return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.Timeout,
                    $"Operation '{descriptor.Name}' timed out after {descriptor.Timeout.TotalSeconds:0.#}s.",
                    nameof(TimeoutException), OperationExitCode.Timeout), context.Diagnostics);
            }
            catch (Exception exception)
            {
                return OperationOutcome.FromException(descriptor, exception, context.Diagnostics);
            }
            finally
            {
                if (serialized)
                {
                    _assetWrites.Release();
                }
            }
        }
    }

    public static class OperationServiceCollectionExtensions
    {
        /// <summary>ハンドラを契約型で登録する(実行できる側の composition root が呼ぶ)。</summary>
        public static IServiceCollection AddOperationHandler<TRequest, TResponse, THandler>(this IServiceCollection services)
            where TRequest : IOperationRequest<TResponse>
            where THandler : class, IOperationHandler<TRequest, TResponse>
            => services.AddTransient<IOperationHandler<TRequest, TResponse>, THandler>();
    }
}
