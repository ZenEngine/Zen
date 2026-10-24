using System;
using System.Collections.Generic;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core;
using ZenEditor.Operations;
using ZenEditor.Operations.JsonRpc;

namespace ZenEditor.CLI
{
    /// <summary>
    /// 実行中エディタへの入口(発見ファイル → JSON-RPC)。CLI の dispatcher と MCP の動的ツール表が共用する。
    /// 接続は呼び出しごと(zen.exe は短命。MCP は常駐だが、エディタの起動/終了に追従するため毎回発見し直す)。
    /// </summary>
    internal sealed class EditorEndpoint : IEditorGateway
    {
        private readonly int? _editorPid;

        public EditorEndpoint(int? editorPid) => _editorPid = editorPid;

        public bool IsAlive() => Find() != null;

        Task<OperationOutcome> IEditorGateway.InvokeAsync(OperationDescriptor descriptor, object request) => InvokeAsync(descriptor, request);

        /// <summary>接続先(生存確認済み)。無ければ null。</summary>
        public OperationEndpoint? Find() => EditorPaths.HasProject ? OperationDiscovery.Find(EditorPaths.SavedDir, _editorPid) : null;

        public OperationOutcome NotConnected(OperationDescriptor descriptor) => OperationOutcome.Failure(descriptor,
            new OperationError(OperationErrorKind.NotConnected,
                !EditorPaths.HasProject
                    ? "A project is required to find the running editor: pass --project <path.znproj>."
                    : _editorPid is { } p
                        ? $"No running editor with pid {p} for this project."
                        : "No running editor found for this project (start one with `zen editor start`).",
                ExitCode: OperationExitCode.EditorNotConnected));

        /// <summary>契約が手元にある operation をエディタで実行する。</summary>
        public async Task<OperationOutcome> InvokeAsync(OperationDescriptor descriptor, object request, CancellationToken ct = default)
        {
            OperationEndpoint? endpoint = Find();
            if (endpoint == null)
            {
                return NotConnected(descriptor);
            }
            try
            {
                await using OperationClient client = await OperationClient.ConnectAsync(endpoint.Port, endpoint.Token, ct);
                return await client.InvokeAsync(descriptor, request, ct);
            }
            catch (Exception ex) when (ex is System.Net.Sockets.SocketException or InvalidOperationException or JsonRpcException)
            {
                return OperationOutcome.Failure(descriptor, new OperationError(OperationErrorKind.NotConnected,
                    $"Could not talk to the editor (pid {endpoint.Pid}, port {endpoint.Port}): {ex.Message}",
                    ExitCode: OperationExitCode.EditorNotConnected));
            }
        }

        /// <summary>エディタが公開する operation 表(<c>$/listOperations</c>)。未接続なら null。プラグイン由来の op はここでしか分からない。</summary>
        public async Task<IReadOnlyList<JsonObject>?> ListOperationsAsync(CancellationToken ct = default)
        {
            OperationEndpoint? endpoint = Find();
            if (endpoint == null)
            {
                return null;
            }
            try
            {
                await using OperationClient client = await OperationClient.ConnectAsync(endpoint.Port, endpoint.Token, ct);
                return await client.ListOperationsAsync(ct);
            }
            catch (Exception ex) when (ex is System.Net.Sockets.SocketException or InvalidOperationException or JsonRpcException)
            {
                return null;
            }
        }

        /// <summary>契約が手元に無い operation(プラグイン由来)を生の JSON-RPC で実行する。</summary>
        public async Task<JsonNode?> CallRawAsync(string method, JsonNode? @params, CancellationToken ct = default)
        {
            OperationEndpoint? endpoint = Find() ?? throw new InvalidOperationException("No running editor found for this project.");
            await using OperationClient client = await OperationClient.ConnectAsync(endpoint.Port, endpoint.Token, ct);
            return await client.CallAsync(method, @params, ct);
        }
    }
}
