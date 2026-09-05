using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.UI;

namespace ZenEditor.App.Import
{
    /// <summary>
    /// <see cref="IImportOptionsPrompt"/> のエディタ実装(モーダル)。メイン窓が無い(起動前/ヘッドレス)ときは
    /// 無対話にフォールバックする。CLI 構成ではこのクラス自体が登録されない(Core の契約だけが見える)。
    /// </summary>
    internal sealed class ImportOptionsPrompt : IImportOptionsPrompt
    {
        private readonly IAssetImporterRegistry _importers;
        private readonly IPropertyEditorRegistry _editors;
        private readonly IClipboardService? _clipboard;

        public ImportOptionsPrompt(
            IAssetImporterRegistry importers, IPropertyEditorRegistry editors, IClipboardService? clipboard = null)
        {
            _importers = importers;
            _editors = editors;
            _clipboard = clipboard;
        }

        private static Window? Owner =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        public Task<ImportPromptChoice> PromptAsync(ImportPromptRequest request)
        {
            // 「Reset to Defaults」用: インポータの既定 options(同じ型)を都度新しく作る。
            object? CreateDefaults() => _importers.FindImporter(request.SourcePath)?.CreateDefaultOptions();
            return ImportOptionsDialog.ShowAsync(Owner, request, CreateDefaults, _editors, _clipboard);
        }

        public Task<ReimportPromptResult> PromptReimportAsync(IReadOnlyList<ImportLedgerEntry> outOfDate) =>
            ReimportSourcesDialog.ShowAsync(Owner, outOfDate);
    }
}
