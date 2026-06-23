using ZenEditor.Core.Assets;

namespace ZenEditor.SamplePlugin
{
    /// <summary>プラグインが追加する独自アセット型(.txt 用のデモ)。</summary>
    public sealed class SampleTextAsset : IAsset
    {
        public string Text { get; set; } = string.Empty;
    }

    /// <summary>.txt をインポートするプラグイン製インポータ。登録すると D&D も自動で .txt に効く。</summary>
    public sealed class SampleTextImporter : AbstractAssetImporter
    {
        protected override IReadOnlyList<string> SupportedExtensions => [".txt"];

        protected override AssetImportResult Import(AssetImportContext context)
        {
            using var reader = new System.IO.StreamReader(context.SourcePath);
            return AssetImportResult.Ok(new SampleTextAsset { Text = reader.ReadToEnd() });
        }
    }

    /// <summary>"New > Sample Text" 相当のファクトリ。</summary>
    public sealed class SampleTextFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;
        public IAsset Create(object? options) => new SampleTextAsset();
    }
}
