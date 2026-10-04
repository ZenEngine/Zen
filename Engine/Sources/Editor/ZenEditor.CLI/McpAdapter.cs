using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using ModelContextProtocol.Protocol;
using ModelContextProtocol.Server;
using ZenEditor.Operations;
using ZenEditor.Operations.JsonRpc;

namespace ZenEditor.CLI
{
    /// <summary>
    /// operation 表 → MCP ツール(<c>zen mcp</c>)。ツール名は <see cref="OperationDescriptor.McpToolName"/>(<c>group_name</c>)、
    /// inputSchema/outputSchema は契約から、実行は CLI と同じ dispatcher(headless は in-process、Editor は JSON-RPC)。
    /// MCP 固有の知識はこのクラスに閉じる。stdio は Program が退避した生 stdout に束縛する(stdout 規律)。
    ///
    /// <para>
    /// **動的ツール表**: 手元の契約カタログに加えて、実行中エディタの <c>$/listOperations</c> にしか無い operation
    /// (プラグイン由来)もツールにする。エディタの起動/終了や op 表の変化を定期的に検出し、変わったら
    /// <c>notifications/tools/list_changed</c> を送る(表そのものは次の tools/list で更新)。
    /// </para>
    /// </summary>
    internal sealed class McpAdapter
    {
        private readonly OperationCatalog _catalog;
        private readonly CliAdapter.Dispatcher _dispatch;
        private readonly EditorEndpoint? _editor;
        private readonly TimeSpan _refreshInterval;
        private readonly Func<string, bool, IReadOnlyList<string>, OperationError?>? _remotePolicy;
        private readonly object _lock = new();
        private ToolTable _table;

        /// <param name="editor">null なら headless 契約だけ(テスト用)。</param>
        /// <param name="remotePolicy">契約が手元に無い op(エディタだけが公開する)を送る前の、呼び出し側の方針の判定(null = 判定なし = テスト用)。</param>
        public McpAdapter(OperationCatalog catalog, CliAdapter.Dispatcher dispatch, EditorEndpoint? editor, TimeSpan? refreshInterval = null,
            Func<string, bool, IReadOnlyList<string>, OperationError?>? remotePolicy = null)
        {
            _remotePolicy = remotePolicy;
            _catalog = catalog;
            _dispatch = dispatch;
            _editor = editor;
            _refreshInterval = refreshInterval ?? TimeSpan.FromSeconds(5);
            _table = BuildTable(editorReachable: false, extras: Array.Empty<JsonObject>());
        }

        public static Task<int> RunAsync(
            OperationCatalog catalog, CliAdapter.Dispatcher dispatch, Stream stdin, Stream stdout, CancellationToken ct)
            => new McpAdapter(catalog, dispatch, editor: null).RunAsync(stdin, stdout, ct);

        public async Task<int> RunAsync(Stream stdin, Stream stdout, CancellationToken ct)
        {
            await RefreshAsync(ct).ConfigureAwait(false); // 初回は同期(tools/list の前に表を確定)

            var options = new McpServerOptions
            {
                ServerInfo = new Implementation { Name = "zen", Version = typeof(McpAdapter).Assembly.GetName().Version?.ToString() ?? "0" },
                ServerInstructions =
                    "Zen editor operations. Read-only tools observe the running editor (status, log, assets, scene, selection, viewport). "
                    + "Tools that require capabilities (e.g. editor_eval) are unavailable unless the editor was started with the matching flag. "
                    + "The tool list changes when an editor starts/stops or plugins add operations (tools/list_changed).",
                Capabilities = new ServerCapabilities { Tools = new ToolsCapability { ListChanged = true } },
                Handlers = new McpServerHandlers
                {
                    ListToolsHandler = (_, _) => ValueTask.FromResult(new ListToolsResult { Tools = Snapshot().Tools }),
                    CallToolHandler = async (request, cancellation) =>
                    {
                        string name = request.Params?.Name ?? string.Empty;
                        ToolTable table = Snapshot();
                        if (table.Local.TryGetValue(name, out OperationDescriptor? descriptor))
                        {
                            return await CallLocalAsync(descriptor, request.Params?.Arguments).ConfigureAwait(false);
                        }
                        if (table.Remote.Contains(name))
                        {
                            return await CallRemoteAsync(table, name, request.Params?.Arguments, cancellation).ConfigureAwait(false);
                        }
                        return ErrorResult($"Unknown tool: {name}");
                    },
                },
            };

            await using var transport = new StreamServerTransport(stdin, stdout, "zen");
            await using McpServer server = McpServer.Create(transport, options);
            using var refreshCts = CancellationTokenSource.CreateLinkedTokenSource(ct);
            Task refresh = RefreshLoopAsync(server, refreshCts.Token);
            try
            {
                await server.RunAsync(ct).ConfigureAwait(false);
            }
            finally
            {
                refreshCts.Cancel();
                try
                {
                    await refresh.ConfigureAwait(false);
                }
                catch (OperationCanceledException)
                {
                }
            }
            return OperationExitCode.Success;
        }

        //--- ツール表 ---

        private sealed class ToolTable
        {
            public Tool[] Tools = Array.Empty<Tool>();
            public Dictionary<string, OperationDescriptor> Local = new(StringComparer.Ordinal);
            public HashSet<string> Remote = new(StringComparer.Ordinal);
            public Dictionary<string, string> RemoteMethod = new(StringComparer.Ordinal); // tool → operation 名
            public Dictionary<string, (bool ReadOnly, string[] Capabilities)> RemoteInfo = new(StringComparer.Ordinal); // tool → 方針の判定に使う属性
            public string Signature = string.Empty; // 変化検出用(list_changed の判定)
        }

        private ToolTable Snapshot()
        {
            lock (_lock)
            {
                return _table;
            }
        }

        /// <summary>手元の契約 + エディタ側の追加 op(手元に無いもの)。可用性は説明文に反映(=変化すれば list_changed)。</summary>
        private ToolTable BuildTable(bool editorReachable, IReadOnlyList<JsonObject> extras)
        {
            var table = new ToolTable();
            var tools = new List<Tool>();
            foreach (OperationDescriptor d in _catalog.All)
            {
                table.Local[d.McpToolName] = d;
                tools.Add(ToTool(d, editorReachable));
            }
            foreach (JsonObject op in extras)
            {
                string opName = op["name"]?.GetValue<string>() ?? string.Empty;
                if (opName.Length == 0 || _catalog.TryGet(opName, out _))
                {
                    continue; // 手元に契約がある op は Local(型付き)で扱う
                }
                string toolName = opName.Replace('.', '_');
                table.Remote.Add(toolName);
                table.RemoteMethod[toolName] = opName;
                table.RemoteInfo[toolName] = (op["readOnly"]?.GetValue<bool>() ?? false,
                    op["capabilities"] is JsonArray caps ? caps.Select(c => c?.GetValue<string>() ?? string.Empty).ToArray() : Array.Empty<string>());
                tools.Add(new Tool
                {
                    Name = toolName,
                    Title = opName,
                    Description = (op["description"]?.GetValue<string>() ?? string.Empty) + " [provided by the running editor]",
                    InputSchema = ToElement(op["inputSchema"] ?? new JsonObject { ["type"] = "object" }),
                    OutputSchema = op["outputSchema"] is { } outSchema ? ToElement(outSchema) : null,
                    Annotations = new ToolAnnotations
                    {
                        Title = opName,
                        ReadOnlyHint = op["readOnly"]?.GetValue<bool>() ?? false,
                        DestructiveHint = !(op["readOnly"]?.GetValue<bool>() ?? false),
                        OpenWorldHint = false,
                    },
                });
            }
            table.Tools = tools.ToArray();
            // 署名には方針の判定に使う属性(readOnly / capabilities)も入れる: 同じ名前のまま属性だけ変わったとき(エディタの入れ替わり・
            // プラグインの更新)に古い表を持ち続けると、古い readOnly で判定して書き込みを通してしまう。
            table.Signature = SignatureOf(editorReachable, table.RemoteInfo);
            return table;
        }

        /// <summary>表の同一性(変わったら表を差し替えて list_changed を送る)。エディタの到達可否 + リモート op の名前と属性。</summary>
        internal static string SignatureOf(bool editorReachable, IReadOnlyDictionary<string, (bool ReadOnly, string[] Capabilities)> remote) =>
            (editorReachable ? "editor;" : "noeditor;") + string.Join(",", remote.Keys.OrderBy(n => n, StringComparer.Ordinal)
                .Select(n => $"{n}:{(remote[n].ReadOnly ? "ro" : "rw")}:{string.Join("+", remote[n].Capabilities.OrderBy(c => c, StringComparer.Ordinal))}"));

        /// <summary>エディタの op 表を取り直し、表が変わったら true。</summary>
        public async Task<bool> RefreshAsync(CancellationToken ct)
        {
            IReadOnlyList<JsonObject>? remote = _editor != null ? await _editor.ListOperationsAsync(ct).ConfigureAwait(false) : null;
            ToolTable next = BuildTable(editorReachable: remote != null, extras: remote ?? Array.Empty<JsonObject>());
            lock (_lock)
            {
                if (next.Signature == _table.Signature)
                {
                    return false;
                }
                _table = next;
                return true;
            }
        }

        private async Task RefreshLoopAsync(McpServer server, CancellationToken ct)
        {
            using var timer = new PeriodicTimer(_refreshInterval);
            while (await timer.WaitForNextTickAsync(ct).ConfigureAwait(false))
            {
                bool changed;
                try
                {
                    changed = await RefreshAsync(ct).ConfigureAwait(false);
                }
                catch (Exception ex) when (ex is not OperationCanceledException)
                {
                    continue; // 発見ファイル読み失敗等は次回に持ち越す
                }
                if (changed)
                {
                    try
                    {
                        await server.SendNotificationAsync(NotificationMethods.ToolListChangedNotification, ct).ConfigureAwait(false);
                    }
                    catch (Exception ex) when (ex is not OperationCanceledException)
                    {
                        // クライアント切断中など。次の変化で再送。
                    }
                }
            }
        }

        //--- 実行 ---

        private async Task<CallToolResult> CallLocalAsync(OperationDescriptor descriptor, IDictionary<string, JsonElement>? args)
        {
            object requestObject;
            try
            {
                JsonNode? node = args != null ? JsonSerializer.SerializeToNode(args, OperationSchema.Json) : new JsonObject();
                requestObject = JsonSerializer.Deserialize(node ?? new JsonObject(), descriptor.RequestType, OperationSchema.Json)
                    ?? throw new JsonException("null arguments");
            }
            catch (JsonException ex)
            {
                return ErrorResult($"Invalid arguments for {descriptor.McpToolName}: {ex.Message}");
            }
            OperationOutcome outcome = await _dispatch(descriptor, requestObject).ConfigureAwait(false);
            return ToResult(outcome);
        }

        private async Task<CallToolResult> CallRemoteAsync(ToolTable table, string toolName, IDictionary<string, JsonElement>? args, CancellationToken ct)
        {
            if (_editor == null)
            {
                return ErrorResult("No editor endpoint.");
            }
            string method = table.RemoteMethod[toolName];
            // 生の JSON-RPC は振り分け(OperationRouter)を通らない。呼び出し側の方針(--read-only / --deny / プロジェクト設定)をここで見る。
            (bool remoteReadOnly, string[] remoteCapabilities) = table.RemoteInfo[toolName];
            if (_remotePolicy?.Invoke(method, remoteReadOnly, remoteCapabilities) is { } denied)
            {
                return ErrorResult($"error ({denied.Kind}): {denied.Message}" + (denied.Hint is { } hint ? $"\nhint: {hint}" : string.Empty));
            }
            try
            {
                JsonNode? @params = args != null ? JsonSerializer.SerializeToNode(args, OperationSchema.Json) : new JsonObject();
                JsonNode? result = await _editor.CallRawAsync(method, @params, ct).ConfigureAwait(false);
                var content = new List<ContentBlock>();
                foreach (OperationDiagnostic d in JsonRpcCodec.ReadDiagnostics(result?["diagnostics"]))
                {
                    content.Add(new TextContentBlock { Text = $"[{d.Level.ToString().ToLowerInvariant()}] {d.Message}" });
                }
                JsonNode? value = result?["value"];
                content.Add(new TextContentBlock { Text = value?.ToJsonString(OperationSchema.JsonIndented) ?? "(no result)" });
                return new CallToolResult
                {
                    Content = content,
                    StructuredContent = value == null ? null : JsonSerializer.SerializeToElement(value, OperationSchema.Json),
                };
            }
            catch (JsonRpcException ex)
            {
                return ErrorResult($"error ({ZenEditor.Operations.JsonRpc.JsonRpcError.ToKind(ex.Code)}): {ex.Message}");
            }
            catch (Exception ex) when (ex is System.Net.Sockets.SocketException or InvalidOperationException)
            {
                return ErrorResult("error (NotConnected): " + ex.Message);
            }
        }

        private static Tool ToTool(OperationDescriptor d, bool editorReachable)
        {
            string description = d.Description;
            if (OperationCatalog.DescribeGroup(d.Group) is { Length: > 0 } groupDescription)
            {
                description = $"[{d.Group}: {groupDescription}] {description}";
            }
            if (d.Capabilities.Count > 0)
            {
                description += $" [requires capability: {string.Join(", ", d.Capabilities)}]";
            }
            if (d.Capabilities.Contains("eval"))
            {
                description += " WARNING: executes arbitrary C# inside the editor process.";
            }
            if (d.Target != OperationTarget.Headless && !editorReachable)
            {
                description += " [editor not running: start it with editor_start]";
            }
            return new Tool
            {
                Name = d.McpToolName,
                Title = d.Name,
                Description = description,
                InputSchema = ToElement(OperationSchema.InputSchema(d)),
                OutputSchema = ToElement(OperationSchema.OutputSchema(d)),
                Annotations = new ToolAnnotations
                {
                    Title = d.Name,
                    ReadOnlyHint = d.ReadOnly,
                    DestructiveHint = !d.ReadOnly,
                    OpenWorldHint = false,
                },
            };
        }

        private static JsonElement ToElement(JsonNode node) => JsonSerializer.SerializeToElement(node, OperationSchema.Json);

        private static CallToolResult ErrorResult(string message) => new()
        {
            IsError = true,
            Content = new List<ContentBlock> { new TextContentBlock { Text = message } },
        };

        private static CallToolResult ToResult(OperationOutcome outcome)
        {
            var content = new List<ContentBlock>();
            foreach (OperationDiagnostic d in outcome.Diagnostics)
            {
                content.Add(new TextContentBlock { Text = $"[{d.Level.ToString().ToLowerInvariant()}] {d.Message}" });
            }
            if (!outcome.Ok)
            {
                content.Add(new TextContentBlock { Text = $"error ({outcome.Error!.Kind}): {outcome.Error.Message}" });
                if (outcome.Error.Hint is { } hint)
                {
                    content.Add(new TextContentBlock { Text = $"hint: {hint}" });
                }
                return new CallToolResult { IsError = true, Content = content };
            }

            string text = outcome.Result switch
            {
                null => "(no result)",
                IHasSummary s => s.Summary,
                _ => JsonSerializer.Serialize(outcome.Result, outcome.Descriptor.ResponseType, OperationSchema.JsonIndented),
            };
            content.Add(new TextContentBlock { Text = text });
            if (outcome.Host is { } host && !outcome.Descriptor.ReadOnly)
            {
                // 書き込みは「どこで実行したか」で意味が変わる(エディタ = 開いている実体・Undo あり / headless = ファイル)。
                content.Add(new TextContentBlock { Text = $"host: {host}" });
            }
            if (outcome.Result is IHasImage image)
            {
                // JSON-RPC 越しではバイト列は来ない(JsonIgnore)ので、同一マシンのファイルから読む。
                byte[]? bytes = image.ImageBytes;
                if (bytes == null && image.ImagePath is { } path && File.Exists(path))
                {
                    try
                    {
                        bytes = File.ReadAllBytes(path);
                    }
                    catch (IOException)
                    {
                        bytes = null;
                    }
                }
                if (bytes != null)
                {
                    content.Add(ImageContentBlock.FromBytes(bytes, image.ImageMimeType)); // Data は base64 テキストのバイト列(FromBytes が符号化する)
                }
            }
            return new CallToolResult
            {
                Content = content,
                StructuredContent = outcome.Result == null
                    ? null
                    : JsonSerializer.SerializeToElement(outcome.Result, outcome.Descriptor.ResponseType, OperationSchema.Json),
            };
        }
    }
}
