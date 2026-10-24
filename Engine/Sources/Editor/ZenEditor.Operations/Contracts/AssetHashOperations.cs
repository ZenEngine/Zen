using System.Collections.Generic;

namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen assets verify-hashes [--folder &lt;virtualFolder&gt;] [--fix]</c> — 各 .znasset の封筒に記録されたソース内容ハッシュ
    /// (SourceContentHash)を計算し直して比べる(Docs/Design/AssetSystemV2.md §6)。cook の鍵は記録を信じるので、書き出し API を
    /// 通らずに中身が変わったファイル(記録が嘘)をここで見つける。<c>--fix</c> は未記録・食い違いのファイルの**ハッシュ欄と印だけ**を
    /// 書き直す(中身のバイト列は変えない = 鍵も変わらない。native opaque も対象。移行にも使う)。
    /// </summary>
    [Operation("assets.verify-hashes", Description = "Recompute the source content hash recorded in each .znasset envelope and report mismatched or unrecorded files (--fix rewrites only the hash field and its marker; the content bytes and the cook keys stay the same)",
        Target = OperationTarget.Headless, TimeoutSeconds = 0, WritesAssets = false)]
    public sealed record VerifyAssetHashesRequest : IOperationRequest<VerifyAssetHashesResponse>
    {
        [Option("folder", Description = "Virtual folder to check (default: /)")]
        public string? Folder { get; init; }

        [Option("fix", Description = "Record the hash in unrecorded files and correct mismatched ones (rewrites only the hash field and its marker)")]
        public bool Fix { get; init; }
    }

    public sealed record VerifyAssetHashesResponse(
        string Folder, int Checked, int Recorded, int Unrecorded, int Mismatched, int Fixed, int Failed,
        IReadOnlyList<string> MismatchedPaths, IReadOnlyList<string> Failures) : IHasSummary
    {
        public string Summary => $"Checked {Checked} asset(s) under {Folder}: {Recorded} recorded and correct, "
            + $"{Unrecorded} unrecorded, {Mismatched} mismatched"
            + (Fixed > 0 ? $", {Fixed} fixed" : string.Empty)
            + (Failed > 0 ? $", {Failed} failed" : string.Empty);
    }
}
