namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ソースファイル → アセットへのインポータ。無状態(設定は引数で受け取る)・ヘッドレス・UI なし。
    /// 設定はステートフルな自身のプロパティに持たず、<see cref="CreateDefaultOptions"/> が返す
    /// reflected な options オブジェクトとして外で編集される(UE の UFactory + モーダルを避ける)。
    /// </summary>
    public interface IAssetImporter
    {
        /// <summary>リインポート時に同定するための安定名("Texture(PNG)" 等)。</summary>
        string Name { get; }

        /// <summary>ロジック版。上げると既存アセットを「焼き直し対象」と判定できる。</summary>
        int Version { get; }

        /// <summary>小文字・ドット付き拡張子(".png")を扱えるか。</summary>
        bool CanImport(string fileExtension);

        /// <summary>このインポータの既定設定(reflected。Detail Panel で編集)。null は設定なし。</summary>
        object? CreateDefaultOptions();

        AssetImportResult Import(AssetImportContext context);
    }
}
