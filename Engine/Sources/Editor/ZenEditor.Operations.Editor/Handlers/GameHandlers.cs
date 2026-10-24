using System;
using System.Globalization;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Editor.Handlers
{
    /// <summary>
    /// 検証ループの operation(Docs/Design/GameVerificationLoop.md §2)。ランタイムの RuntimeOperationSubsystem へ
    /// 名前と params JSON を委譲し(<see cref="RuntimeRequestBridge.ExecuteRuntimeOperationAsync"/>)、応答 JSON を契約の response へ写す。
    /// </summary>
    internal static class GameRuntime
    {
        public static void RequireTarget(RuntimeRequestBridge bridge)
        {
            if (bridge.OperationTarget is not { IsConnected: true })
            {
                throw new OperationException(bridge.OperationTarget == null
                    ? "No runtime is connected (start Play in the editor or connect a runtime first)."
                    : $"The selected runtime target '{bridge.OperationTarget.DisplayName}' is disconnected.",
                    OperationExitCode.EditorNotConnected) { Hint = "Open a level in the editor, then call game.reset." };
            }
        }

        /// <summary>委譲して JSON を得る。ok=false は OperationException(ランタイムの理由 + hint)。</summary>
        public static async Task<JsonObject> CallAsync(RuntimeRequestBridge bridge, string name, JsonObject? parameters, CancellationToken ct)
        {
            RequireTarget(bridge);
            RuntimeOperationResult result = await bridge.ExecuteRuntimeOperationAsync(name, parameters?.ToJsonString() ?? "{}", ct).ConfigureAwait(false);
            if (!result.Ok)
            {
                throw new OperationException($"{name}: {result.Error}") { Hint = HintFor(name, result.Error) };
            }
            JsonNode? node = null;
            try
            {
                node = JsonNode.Parse(string.IsNullOrWhiteSpace(result.ResultJson) ? "{}" : result.ResultJson);
            }
            catch (System.Text.Json.JsonException e)
            {
                throw new OperationException($"{name}: the runtime returned invalid JSON ({e.Message})");
            }
            return node as JsonObject ?? new JsonObject();
        }

        private static string? HintFor(string name, string error)
        {
            if (error.Contains("not playing", StringComparison.OrdinalIgnoreCase))
            {
                return "Call game.reset first (it starts play and pauses at tick 0).";
            }
            if (error.Contains("unknown runtime operation", StringComparison.OrdinalIgnoreCase))
            {
                return "The connected runtime is older than the editor: rebuild Zen-Entry.";
            }
            if (error.Contains("tickPassed", StringComparison.OrdinalIgnoreCase))
            {
                return "Use game.state to read the current tick and pass a later --at-tick, or omit it (next tick).";
            }
            if (error.Contains("not found", StringComparison.OrdinalIgnoreCase) && name.StartsWith("playtest", StringComparison.Ordinal))
            {
                return "Run playtest.list to see the available scenarios.";
            }
            return null;
        }

        public static ulong U64(JsonObject o, string key) => o[key] is { } n && n.GetValueKind() == System.Text.Json.JsonValueKind.Number ? n.GetValue<ulong>() : 0ul;
        public static string Str(JsonObject o, string key) => o[key]?.GetValue<string>() ?? string.Empty;
        public static bool Bool(JsonObject o, string key) => o[key] is { } n && n.GetValueKind() == System.Text.Json.JsonValueKind.True;
    }

    internal sealed class GameResetHandler(RuntimeRequestBridge bridge) : IOperationHandler<GameResetRequest, GameResetResponse>
    {
        public async Task<GameResetResponse> HandleAsync(GameResetRequest request, OperationContext context)
        {
            var parameters = new JsonObject { ["seed"] = request.Seed };
            JsonObject reset = await GameRuntime.CallAsync(bridge, "game.reset", parameters, context.Cancellation).ConfigureAwait(false);
            // sessionId はランタイムが転送時に注入する(エディタから渡さない = 出どころを 1 つにする)。
            JsonObject state = await GameRuntime.CallAsync(bridge, "game.hash", null, context.Cancellation).ConfigureAwait(false);
            JsonObject snapshot = await GameRuntime.CallAsync(bridge, "game.state", new JsonObject { ["maxEntities"] = 0, ["select"] = "none:" }, context.Cancellation).ConfigureAwait(false);
            return new GameResetResponse(GameRuntime.U64(reset, "sessionId"), GameRuntime.U64(reset, "tick"),
                GameRuntime.U64(snapshot, "seed"), GameRuntime.Str(state, "hash"), GameRuntime.Bool(reset, "paused"));
        }
    }

    internal sealed class GameStepHandler(RuntimeRequestBridge bridge) : IOperationHandler<GameStepRequest, GameStepResponse>
    {
        public async Task<GameStepResponse> HandleAsync(GameStepRequest request, OperationContext context)
        {
            if (request.Ticks < 1)
            {
                throw new OperationException("ticks must be >= 1", OperationExitCode.InvalidArguments);
            }
            JsonObject step = await GameRuntime.CallAsync(bridge, "game.step", new JsonObject { ["ticks"] = request.Ticks }, context.Cancellation).ConfigureAwait(false);
            JsonObject hash = await GameRuntime.CallAsync(bridge, "game.hash", null, context.Cancellation).ConfigureAwait(false);
            return new GameStepResponse(GameRuntime.U64(step, "sessionId"), GameRuntime.U64(step, "tick"), GameRuntime.Str(hash, "hash"), GameRuntime.Bool(step, "paused"));
        }
    }

    internal sealed class GamePauseHandler(RuntimeRequestBridge bridge) : IOperationHandler<GamePauseRequest, GamePlayStateResponse>
    {
        public async Task<GamePlayStateResponse> HandleAsync(GamePauseRequest request, OperationContext context)
        {
            JsonObject r = await GameRuntime.CallAsync(bridge, "game.pause", null, context.Cancellation).ConfigureAwait(false);
            return new GamePlayStateResponse(GameRuntime.U64(r, "sessionId"), GameRuntime.U64(r, "tick"), GameRuntime.Bool(r, "pauseRequested"));
        }
    }

    internal sealed class GameResumeHandler(RuntimeRequestBridge bridge) : IOperationHandler<GameResumeRequest, GamePlayStateResponse>
    {
        public async Task<GamePlayStateResponse> HandleAsync(GameResumeRequest request, OperationContext context)
        {
            JsonObject r = await GameRuntime.CallAsync(bridge, "game.resume", null, context.Cancellation).ConfigureAwait(false);
            return new GamePlayStateResponse(GameRuntime.U64(r, "sessionId"), GameRuntime.U64(r, "tick"), GameRuntime.Bool(r, "pauseRequested"));
        }
    }

    internal sealed class GameStateHandler(RuntimeRequestBridge bridge) : IOperationHandler<GameStateRequest, GameStateResponse>
    {
        public async Task<GameStateResponse> HandleAsync(GameStateRequest request, OperationContext context)
        {
            var parameters = new JsonObject
            {
                ["includeDesign"] = request.IncludeDesign,
                ["maxEntities"] = request.MaxEntities <= 0 ? 5000 : request.MaxEntities,
            };
            if (!string.IsNullOrEmpty(request.Select))
            {
                parameters["select"] = request.Select;
            }
            JsonObject state = await GameRuntime.CallAsync(bridge, "game.state", parameters, context.Cancellation).ConfigureAwait(false);
            return new GameStateResponse(state);
        }
    }

    internal sealed class GameHashHandler(RuntimeRequestBridge bridge) : IOperationHandler<GameHashRequest, GameHashResponse>
    {
        public async Task<GameHashResponse> HandleAsync(GameHashRequest request, OperationContext context)
        {
            JsonObject r = await GameRuntime.CallAsync(bridge, "game.hash", null, context.Cancellation).ConfigureAwait(false);
            return new GameHashResponse(GameRuntime.U64(r, "sessionId"), GameRuntime.U64(r, "tick"), GameRuntime.Str(r, "hash"));
        }
    }

    internal sealed class InputInjectHandler(RuntimeRequestBridge bridge) : IOperationHandler<InputInjectRequest, InputInjectResponse>
    {
        public async Task<InputInjectResponse> HandleAsync(InputInjectRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Action))
            {
                throw new OperationException("action is required", OperationExitCode.InvalidArguments);
            }
            JsonNode value = ParseValue(request.Value);
            var parameters = new JsonObject
            {
                ["action"] = request.Action,
                ["value"] = value,
                ["player"] = request.Player,
                ["holdTicks"] = Math.Max(1, request.Hold),
                ["pressed"] = request.Pressed,
            };
            if (request.AtTick is { } at)
            {
                parameters["atTick"] = at;
            }
            JsonObject r = await GameRuntime.CallAsync(bridge, "input.inject", parameters, context.Cancellation).ConfigureAwait(false);
            return new InputInjectResponse(GameRuntime.Bool(r, "accepted"), GameRuntime.U64(r, "appliedFrom"), GameRuntime.U64(r, "appliedTo"));
        }

        private static JsonNode ParseValue(string text)
        {
            string t = text.Trim();
            if (bool.TryParse(t, out bool b))
            {
                return JsonValue.Create(b);
            }
            if (t.Contains(','))
            {
                var array = new JsonArray();
                foreach (string part in t.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
                {
                    if (!double.TryParse(part, NumberStyles.Float, CultureInfo.InvariantCulture, out double d))
                    {
                        throw new OperationException($"value component is not a number: {part}", OperationExitCode.InvalidArguments) { Hint = "Use true/false, a number, or \"x,y[,z]\"." };
                    }
                    array.Add(d);
                }
                return array;
            }
            if (double.TryParse(t, NumberStyles.Float, CultureInfo.InvariantCulture, out double single))
            {
                return JsonValue.Create(single);
            }
            throw new OperationException($"value is not a number: {text}", OperationExitCode.InvalidArguments) { Hint = "Use true/false, a number, or \"x,y[,z]\"." };
        }
    }

    internal sealed class PlaytestListHandler(RuntimeRequestBridge bridge) : IOperationHandler<PlaytestListRequest, PlaytestListResponse>
    {
        public async Task<PlaytestListResponse> HandleAsync(PlaytestListRequest request, OperationContext context)
        {
            JsonObject r = await GameRuntime.CallAsync(bridge, "playtest.list", null, context.Cancellation).ConfigureAwait(false);
            var tests = (r["tests"] as JsonArray ?? new JsonArray())
                .OfType<JsonObject>()
                .Select(t => new PlaytestInfo(GameRuntime.Str(t, "name"), GameRuntime.Str(t, "description"), GameRuntime.Str(t, "method")))
                .ToList();
            return new PlaytestListResponse(tests);
        }
    }

    internal sealed class PlaytestRunHandler(RuntimeRequestBridge bridge) : IOperationHandler<PlaytestRunRequest, PlaytestRunResponse>
    {
        public async Task<PlaytestRunResponse> HandleAsync(PlaytestRunRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Name))
            {
                throw new OperationException("name is required", OperationExitCode.InvalidArguments) { Hint = "Run playtest.list to see the available scenarios." };
            }
            // 開始(Resume)・終了(Pause)・排他・同期点のハッシュはランタイムが持つ(GameVerificationLoop.md §9.1)。
            // エディタが別の要求で Resume してから送ると、通信時間ぶん tick が進んで開始状態が毎回変わる。
            GameRuntime.RequireTarget(bridge);
            RuntimeOperationResult run;
            try
            {
                run = await bridge.ExecuteRuntimeOperationAsync("playtest.run", new JsonObject { ["name"] = request.Name }.ToJsonString(), context.Cancellation).ConfigureAwait(false);
            }
            catch (OperationCanceledException)
            {
                // timeout / $/cancelRequest: ランタイムのシナリオは走り続けるので取り消しを送る。待つのは上限つき(応答が来ないランタイムで
                // 無期限に待たない。取り消しが届かなくても次の playtest.run が「実行中」で失敗し、hint で playtest.cancel へ誘導される)。
                using var bounded = new CancellationTokenSource(TimeSpan.FromSeconds(5));
                try
                {
                    await bridge.ExecuteRuntimeOperationAsync("playtest.cancel", "{}", bounded.Token).ConfigureAwait(false);
                }
                catch (Exception e) when (e is OperationCanceledException or OperationException or System.IO.IOException)
                {
                    context.Warning($"playtest.cancel could not be delivered: {e.Message}");
                }
                throw;
            }
            JsonNode? result = null;
            if (!string.IsNullOrWhiteSpace(run.ResultJson))
            {
                try
                {
                    result = JsonNode.Parse(run.ResultJson);
                }
                catch (System.Text.Json.JsonException)
                {
                    result = null;
                }
            }
            if (!run.Ok && result == null)
            {
                throw new OperationException($"playtest.run: {run.Error}")
                {
                    Hint = run.Error.Contains("already in progress", StringComparison.OrdinalIgnoreCase)
                        ? "Wait for the running scenario or call playtest.cancel."
                        : "Run playtest.list to see the available scenarios, and game.reset before running.",
                };
            }
            if (!run.Ok)
            {
                context.Warning(run.Error);
            }
            return new PlaytestRunResponse(run.Ok, result);
        }
    }

    internal sealed class PlaytestCancelHandler(RuntimeRequestBridge bridge) : IOperationHandler<PlaytestCancelRequest, PlaytestCancelResponse>
    {
        public async Task<PlaytestCancelResponse> HandleAsync(PlaytestCancelRequest request, OperationContext context)
        {
            JsonObject r = await GameRuntime.CallAsync(bridge, "playtest.cancel", null, context.Cancellation).ConfigureAwait(false);
            return new PlaytestCancelResponse(GameRuntime.Bool(r, "cancelled"), GameRuntime.Str(r, "name"));
        }
    }
}
