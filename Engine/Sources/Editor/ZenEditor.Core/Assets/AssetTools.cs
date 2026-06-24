using System.IO;
using ZenEditor.Core;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エディタ/コンテンツブラウザが起こす<b>高レベルなアセット操作</b>のファサード(UE の IAssetTools 相当)。
    /// 実装は低レベル(<see cref="IAssetFactory"/> / <see cref="AssetManager"/> / <see cref="IAssetRegistry"/>)へ
    /// 委譲するだけで、ロジックは持たない(god-class 化させない)。import パイプライン(インポータ解決・記録・
    /// reimport)は <see cref="IAssetImportService"/> の責務として別に保つ。
    /// </summary>
    public interface IAssetTools
    {
        /// <summary>型のファクトリで空アセットを作り、フォルダ(仮想)へ新規作成する。新パス or null。</summary>
        string? CreateAsset(AssetTypeDescriptor type, string targetFolderVirtual);

        /// <summary>アセットを同フォルダへ複製する(新 AssetId・"… Copy")。新パス or null。</summary>
        string? DuplicateAsset(string assetVirtualPath);

        bool DeleteAsset(string assetVirtualPath);

        bool DeleteFolder(string folderVirtualPath);

        /// <summary>アセットを改名する(AssetId 不変)。新パス or null。</summary>
        string? RenameAsset(string assetVirtualPath, string newBaseName);

        /// <summary>フォルダを改名する。新パス or null。</summary>
        string? RenameFolder(string folderVirtualPath, string newName);
    }

    public sealed class AssetTools : IAssetTools
    {
        private readonly AssetManager _manager;
        private readonly IAssetRegistry _registry;

        public AssetTools(AssetManager manager, IAssetRegistry registry)
        {
            _manager = manager;
            _registry = registry;
        }

        public string? CreateAsset(AssetTypeDescriptor type, string targetFolderVirtual)
        {
            if (type.Factory is null)
            {
                return null;
            }
            IAsset asset = type.Factory.Create(type.Factory.CreateDefaultOptions());
            byte[] bytes = _manager.Serialize(asset, AssetId.New(), editorMetadata: null);
            string fileName = "New " + type.DisplayName + AssetFile.Extension;
            return _registry.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public string? DuplicateAsset(string assetVirtualPath)
        {
            if (!AssetPathHelper.TryGetAssetPathToFilePath(assetVirtualPath, out string real)
                || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                return null;
            }
            IAsset? asset = _manager.Load(real);
            if (asset is null)
            {
                return null;
            }
            // 新 AssetId で焼き直す(props + bulk は元から復元済み)。import 情報は引き継ぐ。
            byte[] bytes = _manager.Serialize(asset, AssetId.New(), header.EditorMetadata);
            string fileName = Path.GetFileNameWithoutExtension(real) + " Copy" + AssetFile.Extension;
            return _registry.TryWriteAsset(ParentOf(assetVirtualPath), fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public bool DeleteAsset(string assetVirtualPath) => _registry.TryDeleteAsset(assetVirtualPath);

        public bool DeleteFolder(string folderVirtualPath) => _registry.TryDeleteFolder(folderVirtualPath);

        public string? RenameAsset(string assetVirtualPath, string newBaseName) =>
            _registry.TryRenameAsset(assetVirtualPath, newBaseName, out string newVirtual) ? newVirtual : null;

        public string? RenameFolder(string folderVirtualPath, string newName) =>
            _registry.TryRenameFolder(folderVirtualPath, newName, out string newVirtual) ? newVirtual : null;

        private static string ParentOf(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }
    }
}
