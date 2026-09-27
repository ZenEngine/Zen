using System.Collections.Generic;
using System.Text.Json.Nodes;

namespace ZenEditor.Operations.Contracts
{
    // 検証ループの実行の境界(Docs/Design/GameVerificationLoop.md §2)。すべて実行中のランタイム(操作対象)へ委譲する。
    // 応答の tick は「完了した simulation tick」。要求はランタイムのフレーム先頭でだけ反映される(§2.1)。

    /// <summary><c>zen game reset [--seed N] [--experience id|none]</c> — Play を(やり直して)始め、準備完了で tick 0 に止めて返す。</summary>
    [Operation("game.reset", Description = "Start (or restart) play from the level open in the editor with a seed, wait until the game is ready and return paused at tick 0",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 180)]
    public sealed record GameResetRequest : IOperationRequest<GameResetResponse>
    {
        [Option("seed", Description = "Gameplay random seed (0 or omitted = derived from the clock; the response tells which seed was used)")]
        public long Seed { get; init; }
    }

    public sealed record GameResetResponse(ulong SessionId, ulong Tick, ulong Seed, string Hash, bool Paused) : IHasSummary
    {
        public string Summary => $"session {SessionId}: ready at tick {Tick} (seed {Seed}, hash {Hash}, {(Paused ? "paused" : "running")})";
    }

    /// <summary><c>zen game step [ticks]</c> — 正確に N simulation tick 進めて返す(Pause していなければ Pause してから)。</summary>
    [Operation("game.step", Description = "Advance the game by exactly N simulation ticks (fixed step) and return when tick T+N has completed",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 600)]
    public sealed record GameStepRequest : IOperationRequest<GameStepResponse>
    {
        [Argument(Description = "Number of simulation ticks (default 1)", Optional = true)]
        public int Ticks { get; init; } = 1;
    }

    public sealed record GameStepResponse(ulong SessionId, ulong Tick, string Hash, bool Paused) : IHasSummary
    {
        public string Summary => $"tick {Tick} (hash {Hash})";
    }

    /// <summary><c>zen game pause</c> — デバッグ用 Pause を要求する(準備中なら準備完了で止まる)。</summary>
    [Operation("game.pause", Description = "Request the debug pause of the running game (takes effect at the next frame start)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record GamePauseRequest : IOperationRequest<GamePlayStateResponse>;

    /// <summary><c>zen game resume</c> — Pause を解除する。</summary>
    [Operation("game.resume", Description = "Release the debug pause of the running game",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record GameResumeRequest : IOperationRequest<GamePlayStateResponse>;

    public sealed record GamePlayStateResponse(ulong SessionId, ulong Tick, bool PauseRequested) : IHasSummary
    {
        public string Summary => $"tick {Tick}: pause {(PauseRequested ? "requested" : "released")}";
    }

    /// <summary><c>zen game state [--select L:] [--include-design] [--max-entities N]</c> — tick の終わりの一貫したスナップショット。</summary>
    [Operation("game.state", Description = "Return a consistent snapshot of the game state at the end of the last completed tick (entities by stable key, [Inspectable]/[SimState] values, hash)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 60)]
    public sealed record GameStateRequest : IOperationRequest<GameStateResponse>
    {
        [Option("select", Description = "Only entities whose stable key starts with this prefix (e.g. \"L:\" or \"S:\")")]
        public string? Select { get; init; }

        [Option("include-design", Description = "Also include [ZnProperty] design values of script components")]
        public bool IncludeDesign { get; init; }

        [Option("max-entities", Description = "Stop after this many entities and set truncated (default 5000)")]
        public int MaxEntities { get; init; } = 5000;
    }

    public sealed record GameStateResponse(JsonNode? State) : IHasSummary
    {
        public string Summary => State?.ToJsonString(OperationSchema.JsonIndented) ?? "(no state)";
    }

    /// <summary><c>zen game hash</c> — スナップショットのハッシュ対象だけを計算して返す(軽い)。</summary>
    [Operation("game.hash", Description = "Return the hash of the simulation state (tick, transforms, [SimState] values, RNG) at the end of the last completed tick",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record GameHashRequest : IOperationRequest<GameHashResponse>;

    public sealed record GameHashResponse(ulong SessionId, ulong Tick, string Hash) : IHasSummary
    {
        public string Summary => $"tick {Tick}: {Hash}";
    }

    /// <summary><c>zen input inject &lt;Action&gt; [value] [--player N] [--at-tick T] [--hold N] [--pressed]</c> — アクション状態を指定 tick から注入する。</summary>
    [Operation("input.inject", Description = "Inject an input action state for a player from a tick (default: the next tick) for N ticks; device input for that action is overridden while injected",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record InputInjectRequest : IOperationRequest<InputInjectResponse>
    {
        [Argument(Description = "Input action name (InputAction asset name, e.g. Move, Jump)")]
        public string Action { get; init; } = string.Empty;

        [Argument(Description = "Value: true/false, a number, or \"x,y[,z]\" (default 1)", Optional = true)]
        public string Value { get; init; } = "1";

        [Option("player", Description = "Local player index (default 0)")]
        public int Player { get; init; }

        [Option("at-tick", Description = "First tick the value applies to (default: the next tick; must be > current tick)")]
        public long? AtTick { get; init; }

        [Option("hold", Description = "Number of ticks to hold the value (default 1)")]
        public int Hold { get; init; } = 1;

        [Option("pressed", Description = "Emit Triggered (Pressed-style) on the first tick instead of Started (Down-style)")]
        public bool Pressed { get; init; }
    }

    public sealed record InputInjectResponse(bool Accepted, ulong AppliedFrom, ulong AppliedTo) : IHasSummary
    {
        public string Summary => Accepted ? $"injected for ticks [{AppliedFrom}, {AppliedTo}]" : "rejected";
    }

    /// <summary><c>zen playtest list</c> — [PlayTest] シナリオの一覧。</summary>
    [Operation("playtest.list", Description = "List the [PlayTest] scenarios available in the running game (built-in and game assembly)",
        Target = OperationTarget.Editor, ReadOnly = true, Affinity = ThreadAffinity.Any, TimeoutSeconds = 30)]
    public sealed record PlaytestListRequest : IOperationRequest<PlaytestListResponse>;

    public sealed record PlaytestInfo(string Name, string Description, string Method);

    public sealed record PlaytestListResponse(IReadOnlyList<PlaytestInfo> Tests) : IHasSummary
    {
        public string Summary => Tests.Count == 0 ? "(no play tests)" : string.Join("\n", Tests.ConvertToLines());
    }

    internal static class PlaytestListFormatting
    {
        public static IEnumerable<string> ConvertToLines(this IReadOnlyList<PlaytestInfo> tests)
        {
            foreach (PlaytestInfo t in tests)
            {
                yield return string.IsNullOrEmpty(t.Description) ? $"{t.Name}  ({t.Method})" : $"{t.Name}  - {t.Description}  ({t.Method})";
            }
        }
    }

    /// <summary>
    /// <c>zen playtest run &lt;name&gt;</c> — シナリオを走らせ、計測値を返す。開始(Resume)・終了(Pause)・排他・同期点のハッシュは
    /// **ランタイム**が持つ(GameVerificationLoop.md §9.1)。エディタは要求を 1 回送って待つだけ。timeout / キャンセル時は
    /// <c>playtest.cancel</c> を送って(上限つきで)片付ける。
    /// </summary>
    [Operation("playtest.run", Description = "Run a [PlayTest] scenario in the running game (the runtime resumes at the current tick, runs the scenario tick by tick, pauses again and hashes at the pause) and return its measures, hash and failures. One scenario at a time",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 900)]
    public sealed record PlaytestRunRequest : IOperationRequest<PlaytestRunResponse>
    {
        [Argument(Description = "Scenario name (see playtest.list)")]
        public string Name { get; init; } = string.Empty;
    }

    public sealed record PlaytestRunResponse(bool Ok, JsonNode? Result) : IHasSummary
    {
        public string Summary => (Ok ? "PASS " : "FAIL ") + (Result?.ToJsonString(OperationSchema.JsonIndented) ?? "");
    }

    /// <summary><c>zen playtest cancel</c> — 実行中のシナリオを取り消す(playtest.run 側は ok:false・cancelled:true で返る)。</summary>
    [Operation("playtest.cancel", Description = "Cancel the [PlayTest] scenario currently running in the game (its playtest.run returns ok=false with cancelled=true)",
        Target = OperationTarget.Editor, ReadOnly = false, Affinity = ThreadAffinity.Any, TimeoutSeconds = 10)]
    public sealed record PlaytestCancelRequest : IOperationRequest<PlaytestCancelResponse>;

    public sealed record PlaytestCancelResponse(bool Cancelled, string Name) : IHasSummary
    {
        public string Summary => Cancelled ? $"cancelled {Name}" : "no play test was running";
    }
}
