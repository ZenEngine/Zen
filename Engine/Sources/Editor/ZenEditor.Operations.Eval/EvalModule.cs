using System;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Hosting;
using ZenEditor.UI;

namespace ZenEditor.Operations.Eval
{
    /// <summary>editor.eval の自己登録。capability "eval" が無ければ invoker が拒否する(ハンドラは登録されていても呼ばれない)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class EvalModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton(sp => new EvalSessionManager(
                () => new EditorApi(
                    sp.GetRequiredService<ILogService>(), sp.GetRequiredService<IAssetRegistry>(),
                    sp.GetRequiredService<ISceneService>(), sp.GetRequiredService<ISelectionService>(),
                    sp.GetRequiredService<ICommandRegistry>(), sp),
                sp.GetService<IMainThreadInvoker>()));
            services.AddOperationHandler<EditorEvalRequest, EditorEvalResponse, EditorEvalHandler>();
        }
    }

    internal sealed class EditorEvalHandler(EvalSessionManager sessions) : IOperationHandler<EditorEvalRequest, EditorEvalResponse>
    {
        public async Task<EditorEvalResponse> HandleAsync(EditorEvalRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Code))
            {
                throw new OperationException("Code is empty.", OperationExitCode.InvalidArguments);
            }
            string session = string.IsNullOrWhiteSpace(request.Session) ? "default" : request.Session;
            TimeSpan timeout = TimeSpan.FromSeconds(Math.Clamp(request.TimeoutSeconds, 0.1, 600));
            EvalSessionManager.EvalResult result = await sessions.EvaluateAsync(session, request.Code, timeout, context.Cancellation);

            JsonNode? value = null;
            string? type = result.Value?.GetType().FullName;
            if (result.Value != null)
            {
                try
                {
                    value = JsonSerializer.SerializeToNode(result.Value, result.Value.GetType(), OperationSchema.Json);
                }
                catch (Exception ex) when (ex is JsonException or NotSupportedException or InvalidOperationException)
                {
                    value = JsonValue.Create(result.Value.ToString()); // best-effort
                }
            }
            return new EditorEvalResponse(session, value, type, result.Output);
        }
    }
}
