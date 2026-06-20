using ZenEditor.Core;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// コンテンツルート配下を走査し、仮想アセットパス空間（"/Assets/..." 等）として
    /// フォルダ／ファイルを提供するアセットメタデータ管理クラス。
    ///
    /// アセットのバイナリフォーマットは未確定のため、ここではフォーマット解釈は行わず、
    /// ファイルシステム上のフォルダ・ファイル構造のみを索引する。
    /// </summary>
    public sealed class AssetDatabase : IAssetDatabase
    {
        private sealed class FolderNode
        {
            public readonly List<string> ChildFolders = new();
            public readonly List<string> Files = new();
        }

        public event AssetAddedHandler AssetAdded = delegate { };
        public event AssetRemovedHandler AssetRemoved = delegate { };
        public event Action OnFileLoaded = delegate { };

        private readonly Dictionary<string, FolderNode> _folders = new();
        private readonly IReadOnlyList<PathPair> _contentRoots;
        private bool _initialScanCompleted;

        public AssetDatabase()
            : this(LongPackagePathsSingleton.Instance.ContentRootToPath)
        {
        }

        public AssetDatabase(IReadOnlyList<PathPair> contentRoots)
        {
            _contentRoots = contentRoots;
            GetOrCreateNode("/");
        }

        /// <summary>
        /// 毎フレーム呼び出す。初回呼び出しでコンテンツルートを走査する。
        /// </summary>
        public void Tick()
        {
            if (_initialScanCompleted)
            {
                return;
            }

            _initialScanCompleted = true;
            ScanAllRoots();
            OnFileLoaded.Invoke();
        }

        private void ScanAllRoots()
        {
            foreach (PathPair root in _contentRoots)
            {
                string contentPath = PathHelper.Normalize(root.ContentPath).TrimEnd('/');
                string rootVirtual = root.RootPath.TrimEnd('/');
                if (string.IsNullOrEmpty(rootVirtual) || !Directory.Exists(contentPath))
                {
                    continue;
                }

                // "/" -> "/Assets" を子として登録。
                AddChildFolder("/", rootVirtual);
                ScanDirectory(contentPath, rootVirtual);
            }
        }

        private void ScanDirectory(string realPath, string virtualPath)
        {
            FolderNode node = GetOrCreateNode(virtualPath);

            IEnumerable<string> entries;
            try
            {
                entries = Directory.EnumerateFileSystemEntries(realPath);
            }
            catch (UnauthorizedAccessException)
            {
                return;
            }
            catch (DirectoryNotFoundException)
            {
                return;
            }

            foreach (string entry in entries)
            {
                string name = Path.GetFileName(entry);
                string childVirtual = virtualPath + "/" + name;

                if (Directory.Exists(entry))
                {
                    if (!node.ChildFolders.Contains(childVirtual))
                    {
                        node.ChildFolders.Add(childVirtual);
                    }
                    ScanDirectory(PathHelper.Normalize(entry), childVirtual);
                }
                else
                {
                    node.Files.Add(childVirtual);
                    AddAsset(new AssetHandle(childVirtual));
                }
            }
        }

        private FolderNode GetOrCreateNode(string virtualPath)
        {
            if (!_folders.TryGetValue(virtualPath, out FolderNode? node))
            {
                node = new FolderNode();
                _folders.Add(virtualPath, node);
            }
            return node;
        }

        private void AddChildFolder(string parentVirtual, string childVirtual)
        {
            FolderNode parent = GetOrCreateNode(parentVirtual);
            if (!parent.ChildFolders.Contains(childVirtual))
            {
                parent.ChildFolders.Add(childVirtual);
            }
        }

        public void AddAsset(AssetHandle assetHandle)
        {
            AssetAdded.Invoke(assetHandle);
        }

        public bool TryAddExternalFile(string parentVirtualPath, string sourceRealPath, out string newVirtualPath)
        {
            newVirtualPath = string.Empty;

            // 親が索引に在り、コンテンツルートに乗る実フォルダで、ソースが存在すること。
            if (!_folders.TryGetValue(parentVirtualPath, out FolderNode? node))
            {
                return false;
            }
            if (!AssetPathHelper.TryGetAssetPathToFilePath(parentVirtualPath, out string parentReal) ||
                string.IsNullOrEmpty(parentReal) || !File.Exists(sourceRealPath))
            {
                return false;
            }

            string destReal = UniqueDestination(parentReal, Path.GetFileName(sourceRealPath));
            try
            {
                Directory.CreateDirectory(parentReal);
                File.Copy(sourceRealPath, destReal);
            }
            catch (Exception)
            {
                return false;
            }

            newVirtualPath = CombineVirtual(parentVirtualPath, Path.GetFileName(destReal));
            if (!node.Files.Contains(newVirtualPath))
            {
                node.Files.Add(newVirtualPath);
            }
            AddAsset(new AssetHandle(newVirtualPath));
            return true;
        }

        // 既存と衝突しない採番名("tex.png" → "tex 2.png")の実パスを返す。
        private static string UniqueDestination(string dir, string fileName)
        {
            string dest = Path.Combine(dir, fileName);
            if (!File.Exists(dest))
            {
                return dest;
            }
            string stem = Path.GetFileNameWithoutExtension(fileName);
            string ext = Path.GetExtension(fileName);
            for (int i = 2; ; i++)
            {
                string candidate = Path.Combine(dir, $"{stem} {i}{ext}");
                if (!File.Exists(candidate))
                {
                    return candidate;
                }
            }
        }

        public IEnumerable<string> EnumerateSubPaths(string path, System.IO.SearchOption searchOption = SearchOption.TopDirectoryOnly)
        {
            if (!_folders.TryGetValue(path, out FolderNode? node))
            {
                yield break;
            }

            foreach (string child in node.ChildFolders)
            {
                yield return child;

                if (searchOption == SearchOption.AllDirectories)
                {
                    foreach (string sub in EnumerateSubPaths(child, SearchOption.AllDirectories))
                    {
                        yield return sub;
                    }
                }
            }
        }

        public IEnumerable<string> EnumerateFiles(string path)
        {
            if (_folders.TryGetValue(path, out FolderNode? node))
            {
                foreach (string file in node.Files)
                {
                    yield return file;
                }
            }
        }

        public bool FolderExists(string virtualPath) => _folders.ContainsKey(virtualPath);

        public bool TryCreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath)
        {
            newVirtualPath = CombineVirtual(parentVirtualPath, folderName);

            // 親が索引に無い／既に同名がある場合は失敗。
            if (!_folders.ContainsKey(parentVirtualPath) || _folders.ContainsKey(newVirtualPath))
            {
                return false;
            }

            // 仮想パス→実パス。仮想ルート直下などコンテンツルートに乗らないパスは作成不可。
            if (!AssetPathHelper.TryGetAssetPathToFilePath(newVirtualPath, out string realPath) ||
                string.IsNullOrEmpty(realPath))
            {
                return false;
            }

            try
            {
                Directory.CreateDirectory(realPath);
            }
            catch (Exception)
            {
                return false;
            }

            GetOrCreateNode(newVirtualPath);
            AddChildFolder(parentVirtualPath, newVirtualPath);
            return true;
        }

        public bool TryRenameFolder(string virtualPath, string newName, out string newVirtualPath)
        {
            string parent = GetParentPath(virtualPath);
            newVirtualPath = CombineVirtual(parent, newName);

            if (newVirtualPath == virtualPath)
            {
                return true; // 変更なし。
            }
            if (!_folders.ContainsKey(virtualPath) || _folders.ContainsKey(newVirtualPath))
            {
                return false;
            }

            if (!AssetPathHelper.TryGetAssetPathToFilePath(virtualPath, out string oldReal) ||
                !AssetPathHelper.TryGetAssetPathToFilePath(newVirtualPath, out string newReal) ||
                string.IsNullOrEmpty(oldReal) || string.IsNullOrEmpty(newReal))
            {
                return false;
            }

            try
            {
                Directory.Move(oldReal, newReal);
            }
            catch (Exception)
            {
                return false;
            }

            RekeyFolderSubtree(virtualPath, newVirtualPath);
            return true;
        }

        /// <summary>oldPath 以下の全フォルダノード（自身＋子孫）のキーと内部仮想パスを newPath 基準に書き換える。</summary>
        private void RekeyFolderSubtree(string oldPath, string newPath)
        {
            var affected = _folders.Keys
                .Where(k => k == oldPath || k.StartsWith(oldPath + "/", StringComparison.Ordinal))
                .ToList();

            foreach (string oldKey in affected)
            {
                FolderNode node = _folders[oldKey];
                _folders.Remove(oldKey);

                for (int i = 0; i < node.ChildFolders.Count; i++)
                {
                    node.ChildFolders[i] = newPath + node.ChildFolders[i].Substring(oldPath.Length);
                }
                for (int i = 0; i < node.Files.Count; i++)
                {
                    node.Files[i] = newPath + node.Files[i].Substring(oldPath.Length);
                }

                string newKey = newPath + oldKey.Substring(oldPath.Length);
                _folders[newKey] = node;
            }

            // 親の子フォルダ一覧のエントリも差し替える。
            string parent = GetParentPath(oldPath);
            if (_folders.TryGetValue(parent, out FolderNode? parentNode))
            {
                int idx = parentNode.ChildFolders.IndexOf(oldPath);
                if (idx >= 0)
                {
                    parentNode.ChildFolders[idx] = newPath;
                }
            }
        }

        private static string GetParentPath(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }

        private static string CombineVirtual(string parent, string name)
        {
            return parent == "/" ? "/" + name : parent.TrimEnd('/') + "/" + name;
        }
    }
}
