using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.CLI.Bench;
using ZenEditor.Core;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>mcp.config</c>: この zen(apphost なら exe、<c>dotnet zen.dll</c> なら dotnet + dll)をサーバーにした設定を返す。
    /// このプロセス自身の場所を答えるので、ハンドラは zen.exe 側に置く。
    /// </summary>
    internal sealed class McpConfigHandler : IOperationHandler<McpConfigRequest, McpConfigResponse>
    {
        public Task<McpConfigResponse> HandleAsync(McpConfigRequest request, OperationContext context)
        {
            string name = string.IsNullOrWhiteSpace(request.Name) ? "zen" : request.Name.Trim();
            (string exe, List<string> prefix) = BenchChildProcess.SelfCommand();
            if (!EditorPaths.HasProject)
            {
                context.Warning("No project was given (--project <path.znproj>): the entry will only expose project-independent tools.");
            }
            IReadOnlyList<string> args = McpClientConfig.Arguments(prefix, EditorPaths.HasProject ? EditorPaths.ProjectFile : null);
            return Task.FromResult(new McpConfigResponse(name, exe, args, McpClientConfig.Build(name, exe, args)));
        }
    }
}
