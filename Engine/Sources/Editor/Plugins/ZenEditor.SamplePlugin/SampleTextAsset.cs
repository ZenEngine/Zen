using System;
using ZenEditor.Core.Assets;

namespace ZenEditor.SamplePlugin
{
    /// <summary>プラグインが追加する独自アセット型(.txt 用のデモ)。</summary>
    public sealed class SampleTextAsset : IAsset
    {
        public AssetTypeId Type => new("SampleText");
        public string Text { get; set; } = string.Empty;
    }

    /// <summary>.txt をインポートするプラグイン製インポータ。登録すると D&D も自動で .txt に効く。</summary>
    public sealed class SampleTextImporter : AbstractAssetImporter
    {
        public override string Name => "Sample Text";
        protected override IReadOnlyList<string> SupportedExtensions => [".txt"];

        public override AssetImportResult Import(AssetImportContext context)
        {
            using var reader = new System.IO.StreamReader(context.OpenRead());
            return AssetImportResult.Ok(new SampleTextAsset { Text = reader.ReadToEnd() });
        }
    }

    /// <summary>"New > Sample Text" 相当の作成器。</summary>
    public sealed class SampleTextCreator : IAssetCreator
    {
        public AssetTypeId Type => new("SampleText");
        public string DisplayName => "Sample Text";
        public object? CreateDefaultOptions() => null;
        public IAsset Create(object? options, IServiceProvider? services) => new SampleTextAsset();
    }
}
