namespace ZenEditor.Core.Assets
{
    public interface IAssetRegistry
    {
        void Tick();

        Task ScanAsync();

        IEnumerable<string> EnumerateSubPaths(string path, System.IO.SearchOption searchOption = SearchOption.TopDirectoryOnly);

        IEnumerable<string> EnumerateFiles(string path);

        IEnumerable<string> Search(string query, string scopePath = "/");

        bool FolderExists(string virtualPath);

        bool TryCreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath);

        bool TryRenameFolder(string virtualPath, string newName, out string newVirtualPath);

        /// <summary>アセット(.znasset)をその場で改名する(AssetId は不変)。失敗時 false。</summary>
        bool TryRenameAsset(string virtualPath, string newBaseName, out string newVirtualPath);

        bool TryAddExternalFile(string parentVirtualPath, string sourceRealPath, out string newVirtualPath);

        bool TryWriteAsset(string parentVirtualPath, string fileName, System.ReadOnlySpan<byte> bytes, out string newVirtualPath);

        bool TryDeleteAsset(string virtualPath);

        /// <summary>フォルダを(中身ごと)削除する。ルート・仮想・存在しないフォルダは false。</summary>
        bool TryDeleteFolder(string virtualPath);

        bool TryGetAssetPath(AssetId id, out string virtualPath);

        event Action OnFileLoaded;
    }
}
