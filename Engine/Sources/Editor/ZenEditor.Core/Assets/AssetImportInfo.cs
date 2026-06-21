namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// .znasset の <see cref="AssetFileHeader.EditorMetadata"/> に JSON で埋める最小のインポート情報。
    /// 再インポート(ソース再読込)に使う。インポータは拡張子で再解決するので、ソースだけ持つ。
    /// </summary>
    public sealed record AssetImportInfo
    {
        /// <summary>インポート元の絶対パス。</summary>
        public string Source { get; init; } = string.Empty;
    }
}
