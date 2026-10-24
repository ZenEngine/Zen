using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen bench cook-determinism &lt;asset&gt; [--closure]</c> — 同じアセットを Debug と Profile のネイティブ構成で別々の空キャッシュへ
    /// cook し、出力(product と CAS の実体)がバイト単位で一致するかを確かめる。cook キャッシュを構成やマシンの間で共有してよいかの
    /// 判断材料(Docs/Design/EditorPerfMeasurement.md §9。2026-10-03 時点ではメッシュが一致しないので、鍵に構成名を入れている)。
    /// </summary>
    [Operation("bench.cook-determinism", Description = "Cook an asset (optionally its Hard-import closure) with both the Debug and the Profile cook tools into empty caches and report whether the outputs are byte-identical (cook determinism across build configurations; a prerequisite for sharing cook caches across configurations or machines)",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, WritesAssets = false)]
    public sealed record BenchCookDeterminismRequest : IOperationRequest<BenchCookDeterminismResponse>
    {
        [Argument(Description = "Virtual path of the asset to cook (e.g. /Game/Bistro/PL_Bistro.znasset)")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("closure", Description = "Also cook the Hard-import closure (e.g. everything a level references)")]
        public bool Closure { get; init; }

        [Option("keep", Description = "Keep the temporary caches even when the outputs match (they are always kept on a mismatch)")]
        public bool Keep { get; init; }

        [Option("timeout-seconds", Description = "Kill a configuration's cook (its process tree) that does not finish within this many seconds")]
        public int TimeoutSeconds { get; init; } = 3600;
    }

    public sealed record BenchCookDeterminismResponse(
        string AssetPath, int Compared, int Mismatched, int MissingInDebug, int MissingInProfile, string ReportFile,
        IReadOnlyList<string> Lines) : IHasSummary
    {
        public string Summary => string.Join("\n", Lines);
    }
}
