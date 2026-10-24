using System.Text.Json;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary>ユーザー設定の operation(Docs/Design/UserSettings.md §3.4 の 5)。ランタイムの C# 側へ委譲する。</summary>
    internal sealed class SettingsDescribeHandler(RuntimeRequestBridge bridge) : IOperationHandler<SettingsDescribeRequest, SettingsJsonResponse>
    {
        public async Task<SettingsJsonResponse> HandleAsync(SettingsDescribeRequest request, OperationContext context)
            => new(await GameRuntime.CallAsync(bridge, "settings.describe", null, context.Cancellation).ConfigureAwait(false));
    }

    internal sealed class SettingsGetHandler(RuntimeRequestBridge bridge) : IOperationHandler<SettingsGetRequest, SettingsJsonResponse>
    {
        public async Task<SettingsJsonResponse> HandleAsync(SettingsGetRequest request, OperationContext context)
        {
            var parameters = new JsonObject();
            if (!string.IsNullOrEmpty(request.Section))
            {
                parameters["section"] = request.Section;
            }
            return new(await GameRuntime.CallAsync(bridge, "settings.get", parameters, context.Cancellation).ConfigureAwait(false));
        }
    }

    internal sealed class SettingsSetHandler(RuntimeRequestBridge bridge) : IOperationHandler<SettingsSetRequest, SettingsJsonResponse>
    {
        public async Task<SettingsJsonResponse> HandleAsync(SettingsSetRequest request, OperationContext context)
        {
            JsonNode? value;
            try
            {
                value = JsonNode.Parse(request.Value);
            }
            catch (JsonException)
            {
                // 引用符の無い文字列(Borderless など)は文字列として扱う。
                value = JsonValue.Create(request.Value);
            }
            var parameters = new JsonObject { ["key"] = request.Key, ["value"] = value };
            return new(await GameRuntime.CallAsync(bridge, "settings.set", parameters, context.Cancellation).ConfigureAwait(false));
        }
    }

    internal sealed class SettingsResetHandler(RuntimeRequestBridge bridge) : IOperationHandler<SettingsResetRequest, SettingsJsonResponse>
    {
        public async Task<SettingsJsonResponse> HandleAsync(SettingsResetRequest request, OperationContext context)
        {
            var parameters = new JsonObject();
            if (!string.IsNullOrEmpty(request.Section))
            {
                parameters["section"] = request.Section;
            }
            return new(await GameRuntime.CallAsync(bridge, "settings.reset", parameters, context.Cancellation).ConfigureAwait(false));
        }
    }
}
