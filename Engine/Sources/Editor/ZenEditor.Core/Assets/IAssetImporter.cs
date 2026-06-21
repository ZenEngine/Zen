namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソースファイル → アセットへのインポータ。無状態(設定は引数で受け取る)・ヘッドレス・UI なし。
    /// 設定はステートフルな自身のプロパティに持たず、<see cref="CreateDefaultOptions"/> が返す
    /// reflected な options オブジェクトとして外で編集される(UE の UFactory + モーダルを避ける)。
    /// </summary>
    public interface IAssetImporter
    {
        /// <summary>
        /// 解決優先度。同じ拡張子を複数インポータが扱える時、<b>高いほど優先</b>(同値は後勝ち)。
        /// 既定インポータを上書きしたいプラグインは大きい値を返す。
        /// </summary>
        int Priority { get; }

        /// <summary>小文字・ドット付き拡張子(".png")を扱えるか。リインポートも拡張子で再解決する。</summary>
        bool CanImport(string fileExtension);

        /// <summary>このインポータの既定設定(reflected。Detail Panel で編集)。null は設定なし。</summary>
        object? CreateDefaultOptions();

        AssetImportResult Import(AssetImportContext context);
    }
}
