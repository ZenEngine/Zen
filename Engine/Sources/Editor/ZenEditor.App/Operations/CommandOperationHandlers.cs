using System;
using System.Linq;
using System.Threading.Tasks;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.UI;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// <c>command.list</c> / <c>command.invoke</c>。<see cref="ICommandRegistry"/> は ZenEditor.UI にあるためハンドラは App に置く
    /// (ZenEditor.Operations.Editor は Avalonia 非依存のまま)。公開対象は <see cref="CommandDescriptor.ExternallyInvocable"/> のみ。
    /// </summary>
    internal sealed class CommandListHandler(ICommandRegistry commands, ISelectionService selection)
        : IOperationHandler<CommandListRequest, CommandListResponse>
    {
        public Task<CommandListResponse> HandleAsync(CommandListRequest request, OperationContext context)
        {
            var ctx = new CommandContext { Source = "external", Selection = selection.Selection };
            CommandDto[] list = commands.All
                .Where(c => request.All || c.ExternallyInvocable)
                .OrderBy(c => c.Id, StringComparer.Ordinal)
                .Select(c => new CommandDto(c.Id, c.Title, c.Category, c.ExternallyInvocable,
                    c.ExternallyInvocable && (c.CanExecute?.Invoke(ctx) ?? true)))
                .ToArray();
            return Task.FromResult(new CommandListResponse(list));
        }
    }

    internal sealed class CommandInvokeHandler(ICommandRegistry commands, ISelectionService selection)
        : IOperationHandler<CommandInvokeRequest, CommandInvokeResponse>
    {
        public Task<CommandInvokeResponse> HandleAsync(CommandInvokeRequest request, OperationContext context)
        {
            if (!commands.TryGet(request.Id, out CommandDescriptor command))
            {
                throw new OperationException($"Unknown command: {request.Id}", OperationExitCode.InvalidArguments);
            }
            if (!command.ExternallyInvocable)
            {
                throw new OperationException(
                    $"Command '{request.Id}' is not externally invocable (it needs UI context, or has not been marked ExternallyInvocable).",
                    OperationExitCode.InvalidArguments);
            }
            var ctx = new CommandContext { Source = "external", Selection = selection.Selection };
            if (!(command.CanExecute?.Invoke(ctx) ?? true))
            {
                throw new OperationException($"Command '{request.Id}' cannot execute right now (CanExecute=false).");
            }
            command.Execute(ctx);
            return Task.FromResult(new CommandInvokeResponse(request.Id, true));
        }
    }
}
