using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen bench level-open &lt;level&gt; --cold|--warm</c> — エディタがレベルを開くのと同じ部品(読み込み → Hydrate →
    /// document → SceneSync スナップショット → 参照アセットの cook-on-resolve)をヘッドレスで回し、計測点(ActivitySource /
    /// Meter)の内訳を JSON に出す。設計 = Docs/Design/EditorPerfMeasurement.md §3。
    /// </summary>
    [Operation("bench.level-open", Description = "Measure opening a level the way the editor does (read, hydrate, scene sync snapshot, cook-on-resolve of every referenced asset) and write a JSON breakdown. --cold cooks into an empty temporary cache (existing caches untouched); --warm uses the existing cache",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, WritesAssets = false)]
    public sealed record BenchLevelOpenRequest : IOperationRequest<BenchLevelOpenResponse>
    {
        [Argument(Description = "Virtual path of the level asset (e.g. /Game/Bistro/PL_Bistro)")]
        public string LevelPath { get; init; } = string.Empty;

        [Option("cold", Description = "Cook into an empty temporary cache (measures opening a never-cooked level). Existing Intermediate caches are not touched")]
        public bool Cold { get; init; }

        [Option("warm", Description = "Use the existing cook cache (measures opening an already-cooked level)")]
        public bool Warm { get; init; }

        [Option("repeat", Description = "Run N times, each in a fresh process, and report the median of the successful runs")]
        public int Repeat { get; init; } = 1;

        [Option("out", Description = "JSON output path (default: <Project>/Saved/Bench/level-open/<timestamp>-<cold|warm>.json)")]
        public string? Out { get; init; }

        [Option("keep", Description = "Keep the temporary cook cache of --cold (default: delete it)")]
        public bool Keep { get; init; }

        [Option("no-telemetry", Description = "Do not attach listeners (measures the overhead of the measurement itself; only the total time is reported)")]
        public bool NoTelemetry { get; init; }

        [Option("timeline", Description = "Also write every span of a run as a Chrome trace (open in Perfetto / chrome://tracing). Each run overwrites the file, so use it with --repeat 1. Ignored with --no-telemetry")]
        public string? Timeline { get; init; }

        [Option("timeout-seconds", Description = "Fail a run that does not finish within this many seconds (its process tree is killed; every run is measured in its own child process)")]
        public int TimeoutSeconds { get; init; } = 1800;
    }

    public sealed record BenchLevelOpenResponse(
        string LevelPath, string Mode, string OutputFile, int Runs, int FailedRuns,
        double MedianTotalMs, double MedianUiOccupiedMs, IReadOnlyList<string> Lines) : IHasSummary
    {
        public string Summary => string.Join("\n", Lines);
    }
}
