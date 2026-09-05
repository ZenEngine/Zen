using System;
using System.IO;
using ZenEditor.Core;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// エディタ/コンテンツブラウザが起こす<b>高レベルなアセット操作</b>のファサード(UE の IAssetTools 相当)。
    /// 実装は低レベル(<see cref="IAssetFactory"/> / <see cref="AssetSerializer"/> / <see cref="IContentStore"/>)へ
    /// 委譲するだけで、ロジックは持たない(god-class 化させない)。import パイプライン(インポータ解決・記録・
    /// reimport)は <see cref="IAssetImportService"/> の責務として別に保つ。
    /// </summary>
    public interface IAssetTools
    {
        /// <summary>指定型(Asset 派生)の空アセットを登録ファクトリで作り、フォルダ(仮想)へ新規作成する。新パス or null。</summary>
        string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual);

        /// <summary>
        /// まだファイルを持たない(id 無効の)メモリ上のアセットを、新しい id でフォルダ(仮想)へ書き出す
        /// (「名前を付けて保存」)。呼び出し側は返った id を実体へ結び付ける(<see cref="IAssetManager.Register{T}"/>)。
        /// 新パス or null(フォルダ不在/書込失敗)。
        /// </summary>
        string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName, string? editorMetadata, out AssetId newId);

        /// <summary>
        /// 初期状態を与えて新規作成する(例: Material Instance の親参照)。<paramref name="configure"/> は
        /// **最初の書き出しの前**に走る — 作成→ロード→編集→再保存の 2 手に分けると、その間に
        /// 不完全なアセット(親なしインスタンス等)が索引と cook に見えてしまうため。
        /// <paramref name="baseName"/> は拡張子なしのファイル名(null = "New" + 表示名)。
        /// </summary>
        string? CreateAsset(
            SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, Action<Asset>? configure);

        /// <summary>
        /// 作成オプション(factory の <see cref="IAssetFactory.CreateDefaultOptions"/> をユーザーが編集したもの)を
        /// 与えて新規作成する。<paramref name="options"/> = null は factory の既定。
        /// </summary>
        string? CreateAsset(
            SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, object? options, Action<Asset>? configure);

        /// <summary>コンパイル時型指定の糖衣。<c>CreateAsset(SubclassOf&lt;Asset&gt;.Of&lt;T&gt;(), folder)</c> と同じ。</summary>
        string? CreateAsset<T>(string targetFolderVirtual) where T : Asset;

        /// <summary>アセットを同フォルダへ複製する(新 AssetId・"… Copy")。新パス or null。</summary>
        string? DuplicateAsset(string assetVirtualPath);

        /// <summary>フォルダを作成する。新パス or null。</summary>
        string? CreateFolder(string parentVirtualPath, string folderName);

        bool DeleteAsset(string assetVirtualPath);

        bool DeleteFolder(string folderVirtualPath);

        /// <summary>アセットを改名する(AssetId 不変)。新パス or null。</summary>
        string? RenameAsset(string assetVirtualPath, string newBaseName);

        /// <summary>フォルダを改名する。新パス or null。</summary>
        string? RenameFolder(string folderVirtualPath, string newName);
    }

    internal sealed class AssetTools : IAssetTools
    {
        private readonly AssetSerializer _serializer; // create/duplicate はシリアライズだけでよい(キャッシュ不関与)
        private readonly IContentStore _content;
        private readonly IContentMount _mount;
        private readonly IAssetTypeRegistry _types; // 型 → ファクトリ/表示名 の解決

        public AssetTools(AssetSerializer serializer, IContentStore content, IContentMount mount, IAssetTypeRegistry types)
        {
            _serializer = serializer;
            _content = content;
            _mount = mount;
            _types = types;
        }

        public string? CreateAsset(SubclassOf<Asset> assetType, string targetFolderVirtual) =>
            CreateAsset(assetType, targetFolderVirtual, baseName: null, configure: null);

        public string? CreateAsset(
            SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, Action<Asset>? configure) =>
            CreateAsset(assetType, targetFolderVirtual, baseName, options: null, configure);

        public string? CreateAsset(
            SubclassOf<Asset> assetType, string targetFolderVirtual, string? baseName, object? options, Action<Asset>? configure)
        {
            if (assetType.Type is null
                || !_types.TryGetType(assetType.Type, out AssetTypeDescriptor descriptor)
                || descriptor.Factory is null)
            {
                return null;
            }
            Asset asset = descriptor.Factory.Create(options ?? descriptor.Factory.CreateDefaultOptions());
            configure?.Invoke(asset); // 最初の書き出し前に初期状態を確定(不完全な中間状態を作らない)
            byte[] bytes = _serializer.Write(asset, AssetId.New(), editorMetadata: null);
            // 既定名は空白なし("New Level" ではなく "NewLevel")。ContentDatabase 側でも禁止文字は最終的に除去される。
            string fileName = (baseName ?? "New" + descriptor.DisplayName) + AssetFile.Extension;
            return _content.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public string? SaveAsNewAsset(Asset asset, string targetFolderVirtual, string baseName, string? editorMetadata, out AssetId newId)
        {
            newId = AssetId.New();
            byte[] bytes = _serializer.Write(asset, newId, editorMetadata);
            string fileName = baseName + AssetFile.Extension;
            if (_content.TryWriteAsset(targetFolderVirtual, fileName, bytes, out string newVirtual))
            {
                return newVirtual;
            }
            newId = default;
            return null;
        }

        public string? CreateAsset<T>(string targetFolderVirtual) where T : Asset =>
            CreateAsset(SubclassOf<Asset>.Of<T>(), targetFolderVirtual);

        public string? DuplicateAsset(string assetVirtualPath)
        {
            if (!_mount.TryResolve(assetVirtualPath, out string real)
                || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                return null;
            }
            Asset? asset = _serializer.Read(real);
            if (asset is null)
            {
                return null;
            }
            // 新 AssetId で焼き直す(props + bulk は元から復元済み)。import 情報は引き継ぐ。
            byte[] bytes = _serializer.Write(asset, AssetId.New(), header.EditorMetadata);
            string fileName = Path.GetFileNameWithoutExtension(real) + " Copy" + AssetFile.Extension;
            return _content.TryWriteAsset(ParentOf(assetVirtualPath), fileName, bytes, out string newVirtual) ? newVirtual : null;
        }

        public string? CreateFolder(string parentVirtualPath, string folderName) =>
            _content.TryCreateFolder(parentVirtualPath, folderName, out string newVirtual) ? newVirtual : null;

        public bool DeleteAsset(string assetVirtualPath) => _content.TryDeleteAsset(assetVirtualPath);

        public bool DeleteFolder(string folderVirtualPath) => _content.TryDeleteFolder(folderVirtualPath);

        public string? RenameAsset(string assetVirtualPath, string newBaseName) =>
            _content.TryRenameAsset(assetVirtualPath, newBaseName, out string newVirtual) ? newVirtual : null;

        public string? RenameFolder(string folderVirtualPath, string newName) =>
            _content.TryRenameFolder(folderVirtualPath, newName, out string newVirtual) ? newVirtual : null;

        private static string ParentOf(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }
    }
}
