namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// コンテンツ・ディレクトリツリー(フォルダ + ファイル)。スキャン/監視で索引を維持し、列挙/検索/
    /// 存在判定(read)と、フォルダ/アセットファイルの作成/改名/削除/書き込み(write)を1面で提供する
    /// (query + mutate を同居)。書き込みは実 FS を変更し索引も即時更新する。
    /// アセットの「メタデータ(id/型)」だけが要る consumer は <see cref="IAssetRegistry"/> を見る。
    /// 高レベル操作(create/duplicate/import 等)は <see cref="IAssetTools"/> / <see cref="IAssetImportService"/>。
    /// </summary>
    public interface IContentStore
    {
        // ===== 索引 / 監視 =====
        void Tick();

        Task ScanAsync();

        /// <summary>
        /// 内容が変わった(スキャン完了/監視増分/作成・改名・削除)。引数は<b>影響を受けた仮想フォルダ</b>
        /// (そのフォルダの列挙結果が変わった)。<c>null</c> = 範囲不明(初回スキャン等・全体が変わり得る)。
        /// 購読側は自分が表示中のフォルダに関係するときだけ取り直せばよい。
        /// </summary>
        event Action<string?> OnFileLoaded;

        // ===== read(ツリー問い合わせ) =====
        IEnumerable<string> EnumerateSubPaths(string path, System.IO.SearchOption searchOption = SearchOption.TopDirectoryOnly);

        IEnumerable<string> EnumerateFiles(string path);

        IEnumerable<string> Search(string query, string scopePath = "/");

        bool FolderExists(string virtualPath);

        /// <summary>実パス → 仮想パス(マウントの逆引き。存在確認はしない)。ルート外は false。既定 = 解決不可。</summary>
        bool TryGetVirtualPath(string realPath, out string virtualPath)
        {
            virtualPath = string.Empty;
            return false;
        }

        // ===== write(FS 変更 + 即時索引更新) =====
        bool TryCreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath);

        bool TryRenameFolder(string virtualPath, string newName, out string newVirtualPath);

        /// <summary>アセット(.znasset)をその場で改名する(AssetId は不変)。失敗時 false。</summary>
        bool TryRenameAsset(string virtualPath, string newBaseName, out string newVirtualPath);

        bool TryAddExternalFile(string parentVirtualPath, string sourceRealPath, out string newVirtualPath);

        bool TryWriteAsset(string parentVirtualPath, string fileName, System.ReadOnlySpan<byte> bytes, out string newVirtualPath);

        /// <summary>既存アセット(仮想パス)をその場で上書きする(保存)。AssetId は不変。解決できなければ例外。</summary>
        Task OverwriteAsync(string virtualPath, byte[] bytes);

        bool TryDeleteAsset(string virtualPath);

        /// <summary>フォルダを(中身ごと)削除する。ルート・仮想・存在しないフォルダは false。</summary>
        bool TryDeleteFolder(string virtualPath);
    }
}
