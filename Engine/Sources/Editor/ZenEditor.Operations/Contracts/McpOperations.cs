using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen mcp config</c> — AI クライアント(Claude Code / Cursor / VS Code など)に書く MCP サーバーの設定を出す。
    /// サーバーは <c>zen --project &lt;.znproj&gt; mcp</c>(stdio)。エディタの起動 / 終了をまたいで同じ設定のまま使える
    /// (エディタの接続先は発見ファイルから引くのでポートを書かない。Docs/Design/Operations.md §5)。
    /// </summary>
    [Operation("mcp.config", Description = "Print the MCP server entry to put in an AI client's configuration (stdio server: this zen executable with --project <project> mcp). "
        + "The same entry keeps working across editor restarts; no port is written",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 10)]
    public sealed record McpConfigRequest : IOperationRequest<McpConfigResponse>
    {
        [Option("name", Description = "Server name in the client configuration (default: zen)")]
        public string Name { get; init; } = "zen";
    }

    public sealed record McpConfigResponse(string Name, string Command, IReadOnlyList<string> Args, string Json) : IHasSummary
    {
        public string Summary => Json;
    }
}
