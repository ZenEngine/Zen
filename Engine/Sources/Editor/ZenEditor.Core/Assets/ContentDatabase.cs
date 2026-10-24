using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// コンテンツルート配下を1回走査して保持する<b>唯一の索引(コンテンツDB)</b>。フラットなノード配列 +
    /// パス→id 辞書 + 親→子 索引で、解決 O(1)・子列挙 O(子数)。スキャンは**バックグラウンド非同期**で
    /// UI をブロックせず、<see cref="FileSystemWatcher"/> で増分更新する(SVN/他ツールの変更も拾う)。
    /// ツリーの store ビューと アセットレジストリ(メタ)ビューは、いずれもこの同じ索引への射影。
    ///
    /// 永続キャッシュ(起動表示の前倒し)は将来 <c>LoadCache/SaveCache</c> として透過追加する seam を残す。
    /// その際も起動時に実 FS へ reconcile(dir-mtime 差分)するのでキャッシュが原因で恒久的に古くなることはない。
    /// </summary>
    // 同じ索引を2つのロールインターフェースとして公開(ISP で consumer 側を分離):
    // ツリー read+write は IContentStore、アセットメタ(id/型) read だけは IAssetRegistry。
    // 監視→索引→両ビューの更新を1クラスでアトミックに保つため、状態を共有する両者を同居させる。
    public sealed class ContentDatabase : IContentStore, IAssetRegistry, IDisposable
    {
        private sealed class Node
        {
            public int Id;
            public int Parent;        // -1 = なし(ルート)
            public required string Path;
            public required string Name;
            public AssetId AssetId;
            public AssetTypeId TypeId;       // .znasset ヘッダの AssetTypeId(0=フォルダ/不明)
            public string? ImportSource; // 封筒の取り込み記録のソース絶対パス(取り込み由来でなければ null)
            public bool IsFolder;
            public List<int>? Children; // フォルダのみ
        }

        private sealed class Index
        {
            public readonly List<Node> Nodes = new();
            public readonly Dictionary<string, int> IdByPath = new(StringComparer.Ordinal);
            public readonly Dictionary<AssetId, string> PathByAssetId = new();
        }

        public event Action<string?> OnFileLoaded = delegate { };

        private readonly IContentMount _mount;
        private readonly IDirectoryEnumerator _enumerator;
        private readonly SynchronizationContext? _sync; // UI へのマーシャリング(null=同期実行)
        private readonly List<FileSystemWatcher> _watchers = new();

        // 背景スレッドの検索(読み)と UI スレッドの Watcher/SVN 反映(書き)が同じ索引(Nodes リスト・2辞書)を
        // 触るため、両者を直列化するゲート。低競合(検索1本 vs 変更1本)なので排他ロックで十分。
        // ロック対象は「背景から到達する読み(Search/FolderExists/TryGetAsset)」と「書き(InsertNode/RemoveSubtree)」のみ。
        // UI 専用の読み(Enumerate*/ナビ)は書きと同一スレッドで直列なので非ロック。
        private readonly object _gate = new();

        private volatile Index _index = NewIndex();
        private int _scanStarted;

        public ContentDatabase(
            IContentMount mount,
            IDirectoryEnumerator? enumerator = null,
            SynchronizationContext? sync = null)
        {
            _mount = mount;
            _enumerator = enumerator ?? new ManagedDirectoryEnumerator();
            _sync = sync;
        }

        private static Index NewIndex()
        {
            var idx = new Index();
            AddNode(idx, "/", string.Empty, -1, isFolder: true, AssetId.Empty);
            return idx;
        }

        // ===== 初回スキャンのキック(非同期) =====

        public void Tick()
        {
            _ = ScanAsync();
        }

        /// <summary>コンテンツルートをバックグラウンドで走査し、完了時に索引を公開する(冪等・初回のみ)。</summary>
        public async Task ScanAsync()
        {
            if (Interlocked.Exchange(ref _scanStarted, 1) == 1)
            {
                return;
            }
            Index built = await Task.Run(BuildIndex).ConfigureAwait(false);
            Publish(built);
        }

        private Index BuildIndex()
        {
            var idx = new Index();
            AddNode(idx, "/", string.Empty, -1, isFolder: true, AssetId.Empty);

            foreach (PathPair root in _mount.Roots)
            {
                string contentPath = PathHelper.Normalize(root.ContentPath).TrimEnd('/');
                string rootVirtual = root.RootPath.TrimEnd('/');
                if (string.IsNullOrEmpty(rootVirtual) || !Directory.Exists(contentPath))
                {
                    continue;
                }

                int rootId = AddNode(idx, rootVirtual, NameOf(rootVirtual), idx.IdByPath["/"], isFolder: true, AssetId.Empty);

                // 反復スキャン(深い木でもスタック安全)。
                var stack = new Stack<(string Real, int FolderId)>();
                stack.Push((contentPath, rootId));
                while (stack.Count > 0)
                {
                    (string real, int folderId) = stack.Pop();
                    string folderVirtual = idx.Nodes[folderId].Path;
                    foreach (DirEntry e in _enumerator.Enumerate(real))
                    {
                        if (IsExcluded(e.Name))
                        {
                            continue;
                        }
                        string childVirtual = Combine(folderVirtual, e.Name);
                        string childReal = real + "/" + e.Name;
                        var meta = e.IsDirectory ? default : ReadHeaderMeta(childReal);
                        int childId = AddNode(
                            idx,
                            childVirtual,
                            e.Name,
                            folderId,
                            e.IsDirectory,
                            meta.Id,
                            meta.TypeId,
                            meta.ImportSource);
                        if (e.IsDirectory)
                        {
                            stack.Push((childReal, childId));
                        }
                    }
                }
            }
            return idx;
        }

        private void Publish(Index built)
        {
            Marshal(() =>
            {
                _index = built;
                StartWatchers();
                OnFileLoaded.Invoke(null); // 初回スキャン=範囲不明(全体)。
            });
        }

        private static int AddNode(
            Index idx, string path, string name, int parent, bool isFolder, AssetId assetId, AssetTypeId typeId = default,
            string? importSource = null)
        {
            int id = idx.Nodes.Count;
            var node = new Node
            {
                Id = id,
                Parent = parent,
                Path = path,
                // 検索/保持する名前は拡張子なし(全アセットが .znasset なので持つ意味がない。Path は実ファイル解決のため拡張子付きのまま)。
                Name = isFolder ? name : StripAssetExtension(name),
                AssetId = assetId,
                TypeId = typeId,
                ImportSource = importSource,
                IsFolder = isFolder,
                Children = isFolder ? new List<int>() : null,
            };
            idx.Nodes.Add(node);
            idx.IdByPath[path] = id;
            if (assetId.IsValid)
            {
                idx.PathByAssetId[assetId] = path;
            }
            if (parent >= 0)
            {
                idx.Nodes[parent].Children!.Add(id);
            }
            return id;
        }

        private static bool IsExcluded(string name) =>
            name is ".svn" or ".git" or ".vs" || name.StartsWith('.');

        // ===== 高速クエリ(Stage 2 の source が使う) =====

        public bool FolderExists(string virtualPath)
        {
            // 検索処理中に背景スレッドからも呼ばれる(辞書 lookup + Nodes ランダムアクセス)→ ゲートで保護。
            lock (_gate)
            {
                return _index.IdByPath.TryGetValue(virtualPath, out int id) && _index.Nodes[id].IsFolder;
            }
        }

        // 列挙は確定リスト(スナップショット)で返す(Search と同方針)。遅延 yield のままだと、列挙中に
        // 索引が変わったとき「Collection was modified」になる: エディタでは UI スレッドに直列化されるが、
        // ヘッドレス(CLI)は SynchronizationContext が無く Watcher スレッドが索引を直接書くため、
        // 再インポート中(封筒書き換えの一時ファイル作成イベント)に実際に起きた。
        public IEnumerable<string> EnumerateSubPaths(string path, SearchOption searchOption = SearchOption.TopDirectoryOnly)
        {
            var results = new List<string>();
            lock (_gate)
            {
                CollectSubPaths(_index, path, searchOption, results);
            }
            return results;
        }

        private static void CollectSubPaths(Index idx, string path, SearchOption searchOption, List<string> results)
        {
            if (!idx.IdByPath.TryGetValue(path, out int id) || idx.Nodes[id].Children is not { } children)
            {
                return;
            }
            foreach (int childId in children)
            {
                Node child = idx.Nodes[childId];
                if (!child.IsFolder)
                {
                    continue;
                }
                results.Add(child.Path);
                if (searchOption == SearchOption.AllDirectories)
                {
                    CollectSubPaths(idx, child.Path, SearchOption.AllDirectories, results);
                }
            }
        }

        public IEnumerable<string> EnumerateFiles(string path)
        {
            var results = new List<string>();
            lock (_gate)
            {
                Index idx = _index;
                if (idx.IdByPath.TryGetValue(path, out int id) && idx.Nodes[id].Children is { } children)
                {
                    foreach (int childId in children)
                    {
                        Node child = idx.Nodes[childId];
                        if (!child.IsFolder)
                        {
                            results.Add(child.Path);
                        }
                    }
                }
            }
            return results;
        }

        /// <summary>scope 配下(再帰可)を名前部分一致で検索する。フラット配列の単純走査。</summary>
        public IEnumerable<string> Search(string query, string scopePath = "/")
        {
            // 背景スレッドから呼ばれる。走査は _gate 内で完結させ、結果をスナップショット List に確定して返す
            // (遅延 yield のままだと列挙中に UI スレッドの Add/Remove が割り込み「Collection was modified」になる)。
            var results = new List<string>();
            lock (_gate)
            {
                Index idx = _index;
                if (string.IsNullOrEmpty(query) || !idx.IdByPath.TryGetValue(scopePath, out int scopeId))
                {
                    return results;
                }
                string prefix = scopePath == "/" ? "/" : scopePath + "/";
                foreach (Node n in idx.Nodes)
                {
                    if (n.Parent < 0 || n.Id == scopeId)
                    {
                        continue;
                    }
                    if ((scopePath == "/" || n.Path.StartsWith(prefix, StringComparison.Ordinal))
                        && n.Name.Contains(query, StringComparison.OrdinalIgnoreCase))
                    {
                        results.Add(n.Path);
                    }
                }
            }
            return results;
        }

        // ===== 変異(実 FS + 索引) =====

        public bool TryCreateFolder(string parentVirtualPath, string folderName, out string newVirtualPath)
        {
            string name = AssetNaming.Sanitize(folderName, "Folder"); // フォルダ名も禁止文字(空白/^ 等)を許可しない
            newVirtualPath = Combine(parentVirtualPath, name);
            if (!FolderExists(parentVirtualPath) || _index.IdByPath.ContainsKey(newVirtualPath))
            {
                return false;
            }
            if (!_mount.TryResolve(newVirtualPath, out string realPath) || string.IsNullOrEmpty(realPath))
            {
                return false;
            }
            try { Directory.CreateDirectory(realPath); }
            catch { return false; }

            InsertNode(newVirtualPath, name, isFolder: true);
            OnFileLoaded.Invoke(parentVirtualPath); // 親フォルダの列挙が変わった。
            return true;
        }

        public bool TryRenameFolder(string virtualPath, string newName, out string newVirtualPath)
        {
            string parent = ParentOf(virtualPath);
            newVirtualPath = Combine(parent, AssetNaming.Sanitize(newName, "Folder")); // 禁止文字を許可しない
            if (newVirtualPath == virtualPath)
            {
                return true;
            }
            if (!FolderExists(virtualPath) || _index.IdByPath.ContainsKey(newVirtualPath))
            {
                return false;
            }
            if (!_mount.TryResolve(virtualPath, out string oldReal) ||
                !_mount.TryResolve(newVirtualPath, out string newReal) ||
                string.IsNullOrEmpty(oldReal) || string.IsNullOrEmpty(newReal))
            {
                return false;
            }
            try { Directory.Move(oldReal, newReal); }
            catch { return false; }

            RemoveSubtree(virtualPath);
            RescanFolderInto(newVirtualPath);
            OnFileLoaded.Invoke(parent); // 改名前後とも同じ親フォルダ内。
            return true;
        }

        public bool TryRenameAsset(string virtualPath, string newBaseName, out string newVirtualPath)
        {
            newVirtualPath = string.Empty;
            if (FolderExists(virtualPath) // フォルダは TryRenameFolder の責務
                || !_mount.TryResolve(virtualPath, out string oldReal)
                || string.IsNullOrEmpty(oldReal) || !File.Exists(oldReal))
            {
                return false;
            }
            string parent = ParentOf(virtualPath);
            // アセット名は禁止文字(空白/^ 等)を許可しない。拡張子(.znasset)は維持。
            string fileName = AssetNaming.Sanitize(newBaseName) + Path.GetExtension(oldReal);
            newVirtualPath = Combine(parent, fileName);
            if (newVirtualPath == virtualPath)
            {
                return true;
            }
            if (_index.IdByPath.ContainsKey(newVirtualPath)
                || !_mount.TryResolve(newVirtualPath, out string newReal)
                || string.IsNullOrEmpty(newReal))
            {
                return false;
            }
            try { File.Move(oldReal, newReal); }
            catch { return false; }

            RemoveSubtree(virtualPath);                       // 旧パスの索引(AssetId 含む)を除去
            InsertNode(newVirtualPath, fileName, isFolder: false); // 新パスを挿入(AssetId は再読込)
            OnFileLoaded.Invoke(parent); // 改名前後とも同じ親フォルダ内。
            return true;
        }

        public bool TryAddExternalFile(string parentVirtualPath, string sourceRealPath, out string newVirtualPath)
        {
            newVirtualPath = string.Empty;
            if (!FolderExists(parentVirtualPath) ||
                !_mount.TryResolve(parentVirtualPath, out string parentReal) ||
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
            catch { return false; }

            newVirtualPath = Combine(parentVirtualPath, Path.GetFileName(destReal));
            InsertNode(newVirtualPath, Path.GetFileName(destReal), isFolder: false);
            OnFileLoaded.Invoke(parentVirtualPath); // 追加先フォルダの列挙が変わった。
            return true;
        }

        public bool TryWriteAsset(string parentVirtualPath, string fileName, ReadOnlySpan<byte> bytes, out string newVirtualPath)
        {
            newVirtualPath = string.Empty;
            if (!FolderExists(parentVirtualPath)
                || !_mount.TryResolve(parentVirtualPath, out string parentReal)
                || string.IsNullOrEmpty(parentReal))
            {
                return false;
            }
            // アセット名は禁止文字(空白/^ 等)を許可しない(作成/複製/インポート採用すべてがここを通る)。
            string destReal = UniqueDestination(parentReal, AssetNaming.SanitizeFileName(fileName));
            try
            {
                Directory.CreateDirectory(parentReal);
                File.WriteAllBytes(destReal, bytes);
            }
            catch
            {
                return false;
            }

            newVirtualPath = Combine(parentVirtualPath, Path.GetFileName(destReal));
            InsertNode(newVirtualPath, Path.GetFileName(destReal), isFolder: false);
            OnFileLoaded.Invoke(parentVirtualPath); // 書込み先フォルダの列挙が変わった。
            return true;
        }

        public async Task OverwriteAsync(string virtualPath, byte[] bytes)
        {
            // 既存アセットの上書き(保存)。仮想パスも AssetId も索引ノードも一切変わらない=純粋な in-place 書込み。
            // ここで OnFileLoaded(構造変更イベント)を撒くと購読側(コンテンツブラウザ)がフォルダを丸ごと再構築し、
            // スクロール/選択が飛ぶ。保存で変わるのは「そのアセットの中身」だけなので構造イベントは発火しない。
            // サムネ等の中身依存の更新は dirty 解除(AssetDirtyChanged)を購読する側でターゲット無効化する。
            if (!_mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real))
            {
                throw new System.IO.FileNotFoundException($"Cannot resolve asset path for overwrite: {virtualPath}");
            }
            await File.WriteAllBytesAsync(real, bytes);
        }

        public bool TryDeleteAsset(string virtualPath)
        {
            if (!_mount.TryResolve(virtualPath, out string real)
                || string.IsNullOrEmpty(real) || !File.Exists(real))
            {
                return false;
            }
            try
            {
                File.Delete(real);
            }
            catch
            {
                return false;
            }
            ApplyRemoved(real); // 索引除去 + AssetRemoved + OnFileLoaded。Watcher の Deleted 再発火は冪等。
            return true;
        }

        public bool TryDeleteFolder(string virtualPath)
        {
            // ルート(コンテンツルート/仮想)や存在しないフォルダは対象外。中身ごと再帰削除する。
            if (!FolderExists(virtualPath) || IsContentRoot(virtualPath)
                || !_mount.TryResolve(virtualPath, out string real)
                || string.IsNullOrEmpty(real) || !Directory.Exists(real))
            {
                return false;
            }
            try
            {
                Directory.Delete(real, recursive: true);
            }
            catch
            {
                return false;
            }
            RemoveSubtree(virtualPath); // 索引から subtree を除去(Watcher の Deleted 再発火は冪等)
            OnFileLoaded.Invoke(ParentOf(virtualPath)); // 親フォルダから 1 つ消えた。
            return true;
        }

        private bool IsContentRoot(string virtualPath)
        {
            string v = virtualPath.TrimEnd('/');
            foreach (PathPair r in _mount.Roots)
            {
                if (v.Equals(r.RootPath.TrimEnd('/'), StringComparison.OrdinalIgnoreCase))
                {
                    return true;
                }
            }
            return false;
        }

        // ===== FileSystemWatcher による増分更新 =====

        public IEnumerable<AssetRecord> Enumerate()
        {
            // 索引を走査して全アセット(非フォルダ + 有効 AssetId)をスナップショットで返す。
            // 遅延 yield のままだと列挙中に索引が差し替わり得るため、確定リストで返す(Search と同方針)。
            var results = new List<AssetRecord>();
            lock (_gate)
            {
                Index idx = _index;
                // IdByPath が live なノードの集合(RemoveSubtree は Nodes スロットを残すため直走査は stale を拾う)。
                foreach (int id in idx.IdByPath.Values)
                {
                    Node n = idx.Nodes[id];
                    if (!n.IsFolder && n.AssetId.IsValid)
                    {
                        results.Add(new AssetRecord(n.Path, n.AssetId, n.TypeId));
                    }
                }
            }
            return results;
        }

        public bool TryGetAsset(string virtualPath, out AssetRecord record)
        {
            // 走査時に拾った AssetId/型 ID をメモリからサーブ(ディスク再読みなし)。
            // フォルダ・未知パス・読めなかったアセットは false。検索処理中に背景スレッドからも呼ばれる→ゲート保護。
            lock (_gate)
            {
                if (_index.IdByPath.TryGetValue(virtualPath, out int node))
                {
                    Node n = _index.Nodes[node];
                    if (n.AssetId.IsValid)
                    {
                        record = new AssetRecord(n.Path, n.AssetId, n.TypeId);
                        return true;
                    }
                }
            }
            record = default;
            return false;
        }

        public bool TryGetAsset(AssetId id, out AssetRecord record)
        {
            // 安定 id → 仮想パス → ノード。未知 id は false。背景スレッドからも到達しうる→ゲート保護。
            lock (_gate)
            {
                if (id.IsValid
                    && _index.PathByAssetId.TryGetValue(id, out string? path)
                    && _index.IdByPath.TryGetValue(path, out int node))
                {
                    Node n = _index.Nodes[node];
                    record = new AssetRecord(n.Path, n.AssetId, n.TypeId);
                    return true;
                }
            }
            record = default;
            return false;
        }

        private void StartWatchers()
        {
            foreach (PathPair root in _mount.Roots)
            {
                string real = PathHelper.Normalize(root.ContentPath).TrimEnd('/');
                if (!Directory.Exists(real))
                {
                    continue;
                }
                try
                {
                    var w = new FileSystemWatcher(real)
                    {
                        IncludeSubdirectories = true,
                        NotifyFilter = NotifyFilters.FileName | NotifyFilters.DirectoryName,
                    };
                    w.Created += (_, e) => OnFsChange(e.FullPath);
                    w.Deleted += (_, e) => OnFsRemove(e.FullPath);
                    w.Renamed += (_, e) => { OnFsRemove(e.OldFullPath); OnFsChange(e.FullPath); };
                    w.Error += (_, _) => Marshal(() => { /* バッファ溢れ時はフル再走査の余地(将来) */ });
                    w.EnableRaisingEvents = true;
                    _watchers.Add(w);
                }
                catch
                {
                    // 監視不可でもレジストリは動作する。
                }
            }
        }

        private void OnFsChange(string realFullPath) => Marshal(() => ApplyCreated(realFullPath));

        private void OnFsRemove(string realFullPath) => Marshal(() => ApplyRemoved(realFullPath));

        /// <summary>外部で作成された実パスを索引へ反映する(Watcher / テストから)。UI スレッド前提。</summary>
        public void ApplyCreated(string realFullPath)
        {
            if (!TryRealToVirtual(realFullPath, out string vpath))
            {
                return;
            }
            if (!_index.IdByPath.ContainsKey(vpath))
            {
                bool isDir = Directory.Exists(realFullPath);
                InsertNode(vpath, NameOf(vpath), isDir);
                OnFileLoaded.Invoke(ParentOf(vpath)); // 親フォルダに 1 つ増えた。
            }
            else if (!Directory.Exists(realFullPath))
            {
                InsertNode(vpath, NameOf(vpath), isFolder: false); // 既存ノードがメタ無しなら埋める(FillMissingMeta)
            }
        }

        /// <summary>外部で削除された実パスを索引から取り除く(Watcher / テストから)。UI スレッド前提。</summary>
        public void ApplyRemoved(string realFullPath)
        {
            if (TryRealToVirtual(realFullPath, out string vpath) && _index.IdByPath.ContainsKey(vpath))
            {
                RemoveSubtree(vpath);
                OnFileLoaded.Invoke(ParentOf(vpath)); // 親フォルダから 1 つ消えた。
            }
        }

        // ===== 索引の局所変異(UI スレッド前提) =====

        private void InsertNode(string virtualPath, string name, bool isFolder)
        {
            // ヘッダ読み(disk I/O)はゲート外で先に済ませ、索引変更だけをゲート内に閉じる
            // (ロックを I/O 中に握ったままにしない=背景検索を長く待たせない)。
            var meta = isFolder ? default : ReadHeaderMetaFromVirtual(virtualPath);
            lock (_gate)
            {
                Index idx = _index;
                if (idx.IdByPath.TryGetValue(virtualPath, out int existing))
                {
                    FillMissingMeta(idx, existing, meta);
                    return;
                }
                string parent = ParentOf(virtualPath);
                if (!idx.IdByPath.TryGetValue(parent, out int parentId))
                {
                    return;
                }
                AddNode(idx, virtualPath, name, parentId, isFolder, meta.Id, meta.TypeId, meta.ImportSource);
            }
        }

        /// <summary>
        /// 既存ノードがメタ無し(ヘッダを読めなかった)なら、いま読めたメタで埋める。Watcher の作成通知は書き込みの
        /// 途中で届きうる: 同期コンテキスト無し(headless)では通知が即座に索引へ入るので、<see cref="TryWriteAsset"/> が
        /// 書き終えて索引へ足す時点には「メタ無しのノード」が先に居て、そのままだと TryGetAsset が永久に false になる。
        /// </summary>
        private static void FillMissingMeta(Index idx, int nodeId, (AssetId Id, AssetTypeId TypeId, string? ImportSource) meta)
        {
            Node node = idx.Nodes[nodeId];
            if (node.IsFolder || node.AssetId.IsValid || !meta.Id.IsValid)
            {
                return;
            }
            node.AssetId = meta.Id;
            node.TypeId = meta.TypeId;
            node.ImportSource = meta.ImportSource;
            idx.PathByAssetId[meta.Id] = node.Path;
        }

        private void RemoveSubtree(string virtualPath)
        {
            lock (_gate)
            {
                Index idx = _index;
                if (!idx.IdByPath.TryGetValue(virtualPath, out int id))
                {
                    return;
                }
                // 親の子リストから外す。
                int parent = idx.Nodes[id].Parent;
                if (parent >= 0)
                {
                    idx.Nodes[parent].Children?.Remove(id);
                }
                // 自身 + 子孫を辞書から除く(Nodes のスロットは放置=軽微なリーク、無害)。
                var stack = new Stack<int>();
                stack.Push(id);
                while (stack.Count > 0)
                {
                    Node n = idx.Nodes[stack.Pop()];
                    idx.IdByPath.Remove(n.Path);
                    if (n.AssetId.IsValid)
                    {
                        idx.PathByAssetId.Remove(n.AssetId);
                    }
                    if (n.Children != null)
                    {
                        foreach (int c in n.Children)
                        {
                            stack.Push(c);
                        }
                    }
                }
            }
        }

        // newVirtualPath(実在フォルダ)を索引へ再走査して挿入する(リネーム先など)。
        private void RescanFolderInto(string newVirtualPath)
        {
            InsertNode(newVirtualPath, NameOf(newVirtualPath), isFolder: true);
            if (!_mount.TryResolve(newVirtualPath, out string real) || string.IsNullOrEmpty(real))
            {
                return;
            }
            var stack = new Stack<(string Real, string Virtual)>();
            stack.Push((PathHelper.Normalize(real).TrimEnd('/'), newVirtualPath));
            while (stack.Count > 0)
            {
                (string r, string v) = stack.Pop();
                foreach (DirEntry e in _enumerator.Enumerate(r))
                {
                    if (IsExcluded(e.Name))
                    {
                        continue;
                    }
                    string cv = Combine(v, e.Name);
                    InsertNode(cv, e.Name, e.IsDirectory);
                    if (e.IsDirectory)
                    {
                        stack.Push((r + "/" + e.Name, cv));
                    }
                }
            }
        }

        // ===== ヘルパ =====

        private void Marshal(Action action)
        {
            if (_sync != null)
            {
                _sync.Post(_ => action(), null);
            }
            else
            {
                action();
            }
        }

        // 実パス→仮想パス。ContentPath/監視パスの区切り(\/)と大文字小文字の差を吸収する
        // (マウントの TryResolve は ContentPath を正規化せず StartsWith するため Watcher のパスと合わない)。
        private (AssetId Id, AssetTypeId TypeId, string? ImportSource) ReadHeaderMetaFromVirtual(string virtualPath)
        {
            if (!_mount.TryResolve(virtualPath, out string real)
                || string.IsNullOrEmpty(real))
            {
                return default;
            }
            return ReadHeaderMeta(real);
        }

        // .znasset ヘッダから AssetId・型 ID・取り込み元を 1 回の読みで拾う(走査/増分でノードに保持)。
        // 読む前に消えた / 書き込み中で開けないファイルはメタ無し(default)で返す: Watcher の通知や走査とファイル操作は
        // 競合する(作成 → 即削除・一時ファイルの rename → 削除)。例外を出すと Watcher のスレッドで未処理になりプロセスが落ちる。
        // 消えたファイルは続く削除通知で索引から外れる。
        private static (AssetId Id, AssetTypeId TypeId, string? ImportSource) ReadHeaderMeta(string realPath)
        {
            try
            {
                if (realPath.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                    && AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
                {
                    return (header.AssetId, header.AssetTypeId, AssetImportInfo.TryParse(header.EditorMetadata)?.Source);
                }
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                // FileNotFound / DirectoryNotFound は IOException の派生。
            }
            return default;
        }

        public bool TryGetVirtualPath(string realPath, out string virtualPath) => TryRealToVirtual(realPath, out virtualPath);

        public IEnumerable<ImportedAssetRecord> EnumerateImported()
        {
            // Enumerate と同じくスナップショット(確定リスト)で返す。背景スレッドからも呼ばれる → ゲート保護。
            var results = new List<ImportedAssetRecord>();
            lock (_gate)
            {
                Index idx = _index;
                foreach (int id in idx.IdByPath.Values)
                {
                    Node n = idx.Nodes[id];
                    if (!n.IsFolder && n.AssetId.IsValid && !string.IsNullOrEmpty(n.ImportSource))
                    {
                        results.Add(new ImportedAssetRecord(n.Path, n.AssetId, n.TypeId, n.ImportSource));
                    }
                }
            }
            return results;
        }

        private bool TryRealToVirtual(string realPath, out string virtualPath)
        {
            string norm = PathHelper.Normalize(realPath).TrimEnd('/');
            foreach (PathPair r in _mount.Roots)
            {
                string cp = PathHelper.Normalize(r.ContentPath).TrimEnd('/');
                string rv = r.RootPath.TrimEnd('/');
                if (norm.Equals(cp, StringComparison.OrdinalIgnoreCase))
                {
                    virtualPath = rv;
                    return true;
                }
                if (norm.StartsWith(cp + "/", StringComparison.OrdinalIgnoreCase))
                {
                    virtualPath = rv + norm.Substring(cp.Length);
                    return true;
                }
            }
            virtualPath = string.Empty;
            return false;
        }

        private static string NameOf(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i < 0 ? virtualPath : virtualPath.Substring(i + 1);
        }

        // アセット名から .znasset を落とす(全アセット共通の拡張子なので保持しない)。
        private static string StripAssetExtension(string name) =>
            name.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase)
                ? name[..^AssetFile.Extension.Length]
                : name;

        private static string ParentOf(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }

        private static string Combine(string parent, string name) =>
            parent == "/" ? "/" + name : parent.TrimEnd('/') + "/" + name;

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

        public void Dispose()
        {
            foreach (FileSystemWatcher w in _watchers)
            {
                try { w.Dispose(); } catch { }
            }
            _watchers.Clear();
        }
    }
}
