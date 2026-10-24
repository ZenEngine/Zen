using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.JsonRpc
{
    /// <summary>JSON-RPC 2.0 のエラーコード(Docs/Design/Operations.md §4)。</summary>
    public static class JsonRpcError
    {
        public const int ParseError = -32700;
        public const int InvalidRequest = -32600;
        public const int MethodNotFound = -32601;
        public const int InvalidParams = -32602;
        public const int OperationFailed = -32000;
        public const int CapabilityMissing = -32001;
        public const int SessionDead = -32002;
        public const int Timeout = -32003;
        public const int Cancelled = -32004;
        public const int TooManyRequests = -32005;
        public const int PolicyDenied = -32006;

        public static int FromKind(OperationErrorKind kind) => kind switch
        {
            OperationErrorKind.InvalidArguments => InvalidParams,
            OperationErrorKind.CapabilityMissing => CapabilityMissing,
            OperationErrorKind.Timeout => Timeout,
            OperationErrorKind.Cancelled => Cancelled,
            OperationErrorKind.NoHandler => MethodNotFound,
            OperationErrorKind.PolicyDenied => PolicyDenied,
            _ => OperationFailed,
        };

        public static OperationErrorKind ToKind(int code) => code switch
        {
            InvalidParams => OperationErrorKind.InvalidArguments,
            CapabilityMissing => OperationErrorKind.CapabilityMissing,
            Timeout => OperationErrorKind.Timeout,
            Cancelled => OperationErrorKind.Cancelled,
            MethodNotFound => OperationErrorKind.NoHandler,
            PolicyDenied => OperationErrorKind.PolicyDenied,
            _ => OperationErrorKind.Failed,
        };
    }

    /// <summary>予約 method(operation ではない)。</summary>
    public static class JsonRpcMethods
    {
        public const string Auth = "$/auth";
        public const string CancelRequest = "$/cancelRequest";
        public const string ListOperations = "$/listOperations";
    }

    /// <summary>プロトコル定数。</summary>
    public static class JsonRpcLimits
    {
        /// <summary>1 メッセージ(1 行)の上限。超過は切断。</summary>
        public const int MaxMessageBytes = 16 * 1024 * 1024;

        /// <summary>1 接続あたりの同時 in-flight 要求数。</summary>
        public const int MaxInFlightPerConnection = 32;

        /// <summary>同時接続数。</summary>
        public const int MaxConnections = 8;
    }

    /// <summary>クライアント側で受け取ったエラー応答。</summary>
    public sealed class JsonRpcException : Exception
    {
        public JsonRpcException(int code, string message, JsonNode? data = null) : base(message)
        {
            Code = code;
            Data = data;
        }

        public int Code { get; }

        public new JsonNode? Data { get; }
    }

    /// <summary>
    /// メッセージの組み立て/分解。1 行 = 1 JSON オブジェクト。id は number|string を透過(比較は JSON 文字列)。
    /// </summary>
    public static class JsonRpcCodec
    {
        public static JsonObject Request(JsonNode? id, string method, JsonNode? @params)
        {
            var obj = new JsonObject { ["jsonrpc"] = "2.0" };
            if (id != null)
            {
                obj["id"] = id.DeepClone();
            }
            obj["method"] = method;
            if (@params != null)
            {
                obj["params"] = @params;
            }
            return obj;
        }

        public static JsonObject Result(JsonNode? id, JsonNode? result) =>
            new() { ["jsonrpc"] = "2.0", ["id"] = id?.DeepClone(), ["result"] = result };

        public static JsonObject Error(JsonNode? id, int code, string message, JsonNode? data = null)
        {
            var error = new JsonObject { ["code"] = code, ["message"] = message };
            if (data != null)
            {
                error["data"] = data;
            }
            return new JsonObject { ["jsonrpc"] = "2.0", ["id"] = id?.DeepClone(), ["error"] = error };
        }

        /// <summary>id の同一性キー(number/string を区別したまま文字列化)。</summary>
        public static string IdKey(JsonNode? id) => id?.ToJsonString() ?? "null";

        /// <summary>outcome → JSON-RPC 応答。成功は <c>{value, diagnostics}</c>、失敗は error(data に kind/exitCode/type/diagnostics)。</summary>
        public static JsonObject FromOutcome(JsonNode? id, OperationOutcome outcome)
        {
            JsonArray diagnostics = new(outcome.Diagnostics
                .Select(d => (JsonNode?)new JsonObject { ["level"] = d.Level.ToString().ToLowerInvariant(), ["message"] = d.Message })
                .ToArray());
            if (outcome.Ok)
            {
                JsonNode? value = outcome.Result == null
                    ? null
                    : JsonSerializer.SerializeToNode(outcome.Result, outcome.Descriptor.ResponseType, OperationSchema.Json);
                return Result(id, new JsonObject { ["value"] = value, ["diagnostics"] = diagnostics });
            }
            OperationError error = outcome.Error!;
            var data = new JsonObject
            {
                ["kind"] = error.Kind.ToString(),
                ["exitCode"] = error.ExitCode,
                ["diagnostics"] = diagnostics,
            };
            if (error.Type != null)
            {
                data["type"] = error.Type;
            }
            if (error.Hint != null)
            {
                data["hint"] = error.Hint;
            }
            return Error(id, JsonRpcError.FromKind(error.Kind), error.Message, data);
        }

        /// <summary>JSON-RPC 応答 → outcome(クライアント側)。</summary>
        public static OperationOutcome ToOutcome(OperationDescriptor descriptor, JsonObject response)
        {
            if (response["error"] is JsonObject error)
            {
                int code = error["code"]?.GetValue<int>() ?? JsonRpcError.OperationFailed;
                JsonNode? data = error["data"];
                OperationErrorKind kind = JsonRpcError.ToKind(code);
                int exitCode = data?["exitCode"]?.GetValue<int>() ?? (kind == OperationErrorKind.Timeout ? OperationExitCode.Timeout : OperationExitCode.Failure);
                return OperationOutcome.Failure(descriptor,
                    new OperationError(kind, error["message"]?.GetValue<string>() ?? "error", data?["type"]?.GetValue<string>(), exitCode,
                        data?["hint"]?.GetValue<string>()),
                    ReadDiagnostics(data?["diagnostics"]));
            }
            JsonNode? result = response["result"];
            object? value = result?["value"] is { } v
                ? JsonSerializer.Deserialize(v, descriptor.ResponseType, OperationSchema.Json)
                : null;
            return OperationOutcome.Success(descriptor, value, ReadDiagnostics(result?["diagnostics"]));
        }

        public static IReadOnlyList<OperationDiagnostic> ReadDiagnostics(JsonNode? node)
        {
            if (node is not JsonArray array)
            {
                return Array.Empty<OperationDiagnostic>();
            }
            var list = new List<OperationDiagnostic>(array.Count);
            foreach (JsonNode? item in array)
            {
                string level = item?["level"]?.GetValue<string>() ?? "info";
                DiagnosticLevel parsed = Enum.TryParse(level, ignoreCase: true, out DiagnosticLevel l) ? l : DiagnosticLevel.Info;
                list.Add(new OperationDiagnostic(parsed, item?["message"]?.GetValue<string>() ?? string.Empty));
            }
            return list;
        }

        /// <summary><c>$/listOperations</c> の 1 要素。</summary>
        public static JsonObject DescribeOperation(OperationDescriptor d) => new()
        {
            ["name"] = d.Name,
            ["description"] = d.Description,
            ["group"] = d.Group,
            ["groupDescription"] = OperationCatalog.DescribeGroup(d.Group),
            ["target"] = d.Target.ToString().ToLowerInvariant(),
            ["readOnly"] = d.ReadOnly,
            ["capabilities"] = new JsonArray(d.Capabilities.Select(c => (JsonNode?)c).ToArray()),
            ["inputSchema"] = OperationSchema.InputSchema(d),
            ["outputSchema"] = OperationSchema.OutputSchema(d),
        };
    }
}
