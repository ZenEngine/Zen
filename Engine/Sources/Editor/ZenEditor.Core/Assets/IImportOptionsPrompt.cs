using System.Collections.Generic;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>インポートダイアログで編集する 1 件分の依頼。<see cref="Options"/> はダイアログが<b>その場で書き換える</b>。</summary>
    public sealed class ImportPromptRequest
    {
        public required string SourcePath { get; init; }

        /// <summary>取り込み先(仮想フォルダ)。表示用。</summary>
        public required string TargetFolderVirtual { get; init; }

        /// <summary>編集対象(インポータ既定 or 前回の記録)。設定なし(null)のインポータでは呼び出し側がダイアログを出さない。</summary>
        public required object Options { get; init; }

        /// <summary>同じバッチに残っている件数(&gt;0 なら「Import All」を出す)。</summary>
        public int RemainingCount { get; init; }

        /// <summary>再インポート(既存アセットの焼き直し)か。ボタン表記に使う。</summary>
        public bool IsReimport { get; init; }
    }

    public enum ImportPromptChoice
    {
        Cancel,

        /// <summary>この 1 件を <see cref="ImportPromptRequest.Options"/> でインポートする。</summary>
        Import,

        /// <summary>この 1 件に加え、バッチの残りにも(同じ型の options に)同じ設定を適用する。</summary>
        ImportAll,
    }

    public enum ReimportPromptChoice
    {
        /// <summary>今は何もしない(次の契機で再度尋ねる)。</summary>
        Later,

        /// <summary>選択分を記録済みの設定で再インポートする。</summary>
        Reimport,

        /// <summary>今回の変更は無視する(記録のスタンプを更新し、次に変わるまで尋ねない)。</summary>
        Ignore,
    }

    public sealed record ReimportPromptResult(ReimportPromptChoice Choice, IReadOnlyList<ImportLedgerEntry> Selected)
    {
        public static readonly ReimportPromptResult LaterResult =
            new(ReimportPromptChoice.Later, System.Array.Empty<ImportLedgerEntry>());
    }

    /// <summary>
    /// インポート時の対話(設定ダイアログ)の<b>契約だけ</b>。Core は UI を持たない。
    /// 実装はエディタ本体が登録し、ヘッドレス構成(CLI/テスト)では未登録 → 呼び出し側は
    /// <see cref="HeadlessImportOptionsPrompt"/> へフォールバックして既定/記録済み設定で黙って進む。
    /// <see cref="IAssetImportService"/> 自体はこれを呼ばない(サービスはどの経路でも無対話)。
    /// </summary>
    public interface IImportOptionsPrompt
    {
        /// <summary>1 件分の設定を編集させる。Options はその場で書き換えられる。</summary>
        Task<ImportPromptChoice> PromptAsync(ImportPromptRequest request);

        /// <summary>ソースが外部で更新された(SVN 等)ときの「再インポートしますか」。</summary>
        Task<ReimportPromptResult> PromptReimportAsync(IReadOnlyList<ImportLedgerEntry> outOfDate);
    }

    /// <summary>無対話の実装: 渡された設定のまま進み、再インポートは提案しない(勝手に焼き直さない)。</summary>
    public sealed class HeadlessImportOptionsPrompt : IImportOptionsPrompt
    {
        public static readonly HeadlessImportOptionsPrompt Instance = new();

        public Task<ImportPromptChoice> PromptAsync(ImportPromptRequest request) =>
            Task.FromResult(ImportPromptChoice.Import);

        public Task<ReimportPromptResult> PromptReimportAsync(IReadOnlyList<ImportLedgerEntry> outOfDate) =>
            Task.FromResult(ReimportPromptResult.LaterResult);
    }
}
