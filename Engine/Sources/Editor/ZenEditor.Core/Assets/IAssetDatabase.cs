

namespace ZenEditor.Core.Assets
{
    public delegate void AssetAddedHandler(AssetHandle assetHandle);
    public delegate void AssetRemovedHandler(AssetHandle assetHandle);

    public interface IAssetDatabase
    {
        void Tick();

        /// <summary>指定した仮想フォルダパス直下（または再帰）の子フォルダ仮想パスを列挙する。</summary>
        IEnumerable<string> EnumerateSubPaths(string path, System.IO.SearchOption searchOption = SearchOption.TopDirectoryOnly);

        /// <summary>指定した仮想フォルダパス直下のファイル仮想パスを列挙する。</summary>
        IEnumerable<string> EnumerateFiles(string path);

        /// <summary>scope 配下を名前部分一致で検索し、ヒットした仮想パスを返す(フォルダ・ファイル両方)。</summary>
        IEnumerable<string> Search(string query, string scopePath = "/");

        /// <summary>仮想フォルダが索引に存在するか。</summary>
        bool FolderExists(string virtualPath);

        /// <summary>
        /// 親フォルダ配下に新しいフォルダを作成する（実ファイルシステム＋索引の両方）。
        /// 仮想ルート直下などコンテンツルートに対応しないパスは作成不可。成功時 true。
        /// </summary>
        bool TryCreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath);

        /// <summary>フォルダ名を変更する（実ファイルシステム＋索引の両方、子孫も再キー）。成功時 true。</summary>
        bool TryRenameFolder(string virtualPath, string newName, out string newVirtualPath);

        /// <summary>
        /// 外部ファイルを親フォルダ（仮想）配下へ取り込む（実コピー＋索引登録＋AssetAdded 発火）。
        /// 名前衝突時は一意名に採番する。コンテンツルートに乗らない場所へは不可。成功時 true。
        /// </summary>
        bool TryAddExternalFile(string parentVirtualPath, string sourceRealPath, out string newVirtualPath);

        /// <summary>
        /// バイト列を新規アセットとして親フォルダ配下へ書き出す(実書き込み＋索引登録＋AssetAdded 発火)。
        /// 名前衝突時は一意名に採番する。成功時 true。
        /// </summary>
        bool TryWriteAsset(string parentVirtualPath, string fileName, System.ReadOnlySpan<byte> bytes, out string newVirtualPath);

        /// <summary>アセット(実ファイル)を削除する(実削除＋索引除去＋AssetRemoved 発火)。成功時 true。</summary>
        bool TryDeleteAsset(string virtualPath);

        void AddAsset(AssetHandle assetHandle);

        /// <summary>アセットが登録された際のイベント。</summary>
        event AssetAddedHandler AssetAdded;
        event AssetRemovedHandler AssetRemoved;
        event Action OnFileLoaded;
    }
}
