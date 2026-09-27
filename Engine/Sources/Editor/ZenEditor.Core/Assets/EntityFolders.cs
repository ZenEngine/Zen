using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// アウトライナーのフォルダパス(<c>/</c> 区切り・空 = ルート)の規則。比較は ordinal(大文字小文字を区別)。
    /// Docs/Design/OutlinerFolders.md。
    /// </summary>
    public static class EntityFolderPath
    {
        public const char Separator = '/';

        /// <summary>各段を trim し、空の段を落として連結し直す(<c>" A//B/ "</c> → <c>"A/B"</c>)。</summary>
        public static string Normalize(string? path)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                return string.Empty;
            }
            return string.Join(Separator, path.Split(Separator)
                .Select(segment => segment.Trim())
                .Where(segment => segment.Length > 0));
        }

        /// <summary>1 段ぶんの名前として使える形にする(区切り文字は '_' へ。空なら空)。</summary>
        public static string SanitizeLeaf(string? name) =>
            (name ?? string.Empty).Replace(Separator, '_').Trim();

        public static string Combine(string parent, string leaf) =>
            Normalize(parent.Length == 0 ? leaf : parent + Separator + leaf);

        /// <summary>親フォルダのパス(ルート直下なら空)。</summary>
        public static string Parent(string path)
        {
            int slash = path.LastIndexOf(Separator);
            return slash < 0 ? string.Empty : path[..slash];
        }

        /// <summary>最後の段(表示名)。</summary>
        public static string Leaf(string path)
        {
            int slash = path.LastIndexOf(Separator);
            return slash < 0 ? path : path[(slash + 1)..];
        }

        /// <summary><paramref name="path"/> が <paramref name="ancestor"/> 自身かその配下か(ancestor が空 = 全部)。</summary>
        public static bool IsSameOrUnder(string path, string ancestor) =>
            ancestor.Length == 0
            || string.Equals(path, ancestor, StringComparison.Ordinal)
            || (path.Length > ancestor.Length && path[ancestor.Length] == Separator
                && path.StartsWith(ancestor, StringComparison.Ordinal));

        /// <summary><paramref name="path"/>(<paramref name="oldPrefix"/> 配下)の先頭を <paramref name="newPrefix"/> へ付け替える。</summary>
        public static string Rebase(string path, string oldPrefix, string newPrefix) =>
            Normalize(newPrefix + Separator + path[oldPrefix.Length..]);

        /// <summary>path 自身を含む全祖先(<c>"A/B/C"</c> → A, A/B, A/B/C)。</summary>
        public static IEnumerable<string> SelfAndAncestors(string path)
        {
            if (path.Length == 0)
            {
                yield break;
            }
            for (int i = path.IndexOf(Separator); i >= 0; i = path.IndexOf(Separator, i + 1))
            {
                yield return path[..i];
            }
            yield return path;
        }
    }

    /// <summary>エンティティのフォルダ(<see cref="Entity.FolderPath"/>)を変更する(Undo 可)。</summary>
    public sealed class SetEntityFolder : ISceneChange
    {
        private readonly EntityId _id;
        private readonly string _folder;
        private bool _captured;
        private string _oldFolder = string.Empty;

        public SetEntityFolder(EntityId id, string folder)
        {
            _id = id;
            _folder = EntityFolderPath.Normalize(folder);
        }

        public string Label => "Move to Folder";
        public SceneChangeKind Kind => SceneChangeKind.FolderChanged;
        public EntityId Entity => _id;
        public string Folder => _folder;

        public void Apply(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            if (!_captured)
            {
                _oldFolder = entity.FolderPath;
                _captured = true;
            }
            entity.FolderPath = _folder;
            entity.Revision++;
        }

        public void Invert(EntityDocument doc)
        {
            Entity entity = doc.GetEntity(_id);
            entity.FolderPath = _oldFolder;
            entity.Revision++;
        }
    }

    /// <summary>フォルダを明示的に作る(<see cref="EntityAsset.Folders"/> へ追加。既に在れば何もしない)。</summary>
    public sealed class AddEntityFolder : ISceneChange
    {
        private readonly string _path;
        private bool _captured;
        private bool _existed;

        public AddEntityFolder(string path) => _path = EntityFolderPath.Normalize(path);

        public string Label => "New Folder";
        public SceneChangeKind Kind => SceneChangeKind.FolderChanged;
        public EntityId Entity => EntityId.None;
        public string Path => _path;

        public void Apply(EntityDocument doc)
        {
            List<string> folders = doc.Asset.Folders;
            if (!_captured)
            {
                _existed = folders.Contains(_path);
                _captured = true;
            }
            if (!_existed && _path.Length > 0)
            {
                folders.Add(_path);
            }
        }

        public void Invert(EntityDocument doc)
        {
            if (!_existed)
            {
                doc.Asset.Folders.Remove(_path);
            }
        }
    }

    /// <summary>明示的なフォルダを消す(<see cref="EntityAsset.Folders"/> から除く。中身の移動は別の変更)。</summary>
    public sealed class RemoveEntityFolder : ISceneChange
    {
        private readonly string _path;
        private bool _captured;
        private int _index = -1;

        public RemoveEntityFolder(string path) => _path = EntityFolderPath.Normalize(path);

        public string Label => "Delete Folder";
        public SceneChangeKind Kind => SceneChangeKind.FolderChanged;
        public EntityId Entity => EntityId.None;
        public string Path => _path;

        public void Apply(EntityDocument doc)
        {
            List<string> folders = doc.Asset.Folders;
            if (!_captured)
            {
                _index = folders.IndexOf(_path);
                _captured = true;
            }
            folders.Remove(_path);
        }

        public void Invert(EntityDocument doc)
        {
            if (_index >= 0 && !doc.Asset.Folders.Contains(_path))
            {
                doc.Asset.Folders.Insert(Math.Min(_index, doc.Asset.Folders.Count), _path);
            }
        }
    }

    /// <summary>
    /// フォルダ操作 → <see cref="ISceneChange"/> 列の組み立て(適用は呼び出し側が 1 バッチ = 1 Undo で)。
    /// フォルダは**整理専用で状態を持たない**: 操作は「パスの付け替え」だけで、エンティティを消したり親子を変えたりしない。
    /// </summary>
    public static class EntityFolders
    {
        /// <summary>
        /// 表示すべき全フォルダ = 明示フォルダ ∪ ルートエンティティのフォルダ、それぞれの全祖先。ordinal 昇順。
        /// </summary>
        public static SortedSet<string> All(EntityAsset asset)
        {
            var all = new SortedSet<string>(StringComparer.Ordinal);
            foreach (string folder in asset.Folders)
            {
                all.UnionWith(EntityFolderPath.SelfAndAncestors(EntityFolderPath.Normalize(folder)));
            }
            foreach (Entity root in asset.Entities)
            {
                all.UnionWith(EntityFolderPath.SelfAndAncestors(root.FolderPath));
            }
            return all;
        }

        /// <summary><paramref name="parent"/> 直下で未使用の名前(<c>NewFolder</c>, <c>NewFolder1</c>, ...)を返す。</summary>
        public static string UniqueChildPath(EntityAsset asset, string parent, string baseName = "NewFolder")
        {
            SortedSet<string> existing = All(asset);
            string candidate = EntityFolderPath.Combine(parent, baseName);
            for (int n = 1; existing.Contains(candidate); n++)
            {
                candidate = EntityFolderPath.Combine(parent, baseName + n);
            }
            return candidate;
        }

        /// <summary>フォルダを作り、<paramref name="moveIn"/>(ルートのみ有効)をその中へ移す。</summary>
        public static List<ISceneChange> Create(string path, IEnumerable<Entity> moveIn)
        {
            var changes = new List<ISceneChange> { new AddEntityFolder(path) };
            changes.AddRange(MoveEntities(moveIn, path));
            return changes;
        }

        /// <summary>エンティティのフォルダを付け替える(既に同じなら変更を出さない)。</summary>
        public static List<ISceneChange> MoveEntities(IEnumerable<Entity> entities, string folder)
        {
            folder = EntityFolderPath.Normalize(folder);
            return entities
                .Where(entity => !string.Equals(entity.FolderPath, folder, StringComparison.Ordinal))
                .Select(entity => (ISceneChange)new SetEntityFolder(entity.Id, folder))
                .ToList();
        }

        /// <summary>
        /// フォルダの改名/移動(<paramref name="oldPath"/> → <paramref name="newPath"/>)。配下のフォルダとエンティティも付け替える。
        /// 行き先が既存フォルダなら中身が合流する。自分の配下へは動かせない(空を返す)。
        /// </summary>
        public static List<ISceneChange> Move(EntityAsset asset, string oldPath, string newPath)
        {
            oldPath = EntityFolderPath.Normalize(oldPath);
            newPath = EntityFolderPath.Normalize(newPath);
            var changes = new List<ISceneChange>();
            if (oldPath.Length == 0 || newPath.Length == 0
                || string.Equals(oldPath, newPath, StringComparison.Ordinal)
                || EntityFolderPath.IsSameOrUnder(newPath, oldPath))
            {
                return changes;
            }
            return Rebase(asset, oldPath, newPath, keepSelf: true);
        }

        /// <summary>
        /// フォルダを解散する(フォルダだけを消し、中身 = サブフォルダとエンティティは 1 つ上へ出す)。
        /// エンティティは消さない。
        /// </summary>
        public static List<ISceneChange> Dissolve(EntityAsset asset, string path)
        {
            path = EntityFolderPath.Normalize(path);
            return path.Length == 0
                ? new List<ISceneChange>()
                : Rebase(asset, path, EntityFolderPath.Parent(path), keepSelf: false);
        }

        private static List<ISceneChange> Rebase(EntityAsset asset, string oldPath, string newPath, bool keepSelf)
        {
            var changes = new List<ISceneChange>();
            var added = new HashSet<string>(StringComparer.Ordinal);
            foreach (string folder in asset.Folders.ToList())
            {
                if (!EntityFolderPath.IsSameOrUnder(folder, oldPath))
                {
                    continue;
                }
                changes.Add(new RemoveEntityFolder(folder));
                bool self = string.Equals(folder, oldPath, StringComparison.Ordinal);
                if (!self || keepSelf)
                {
                    string moved = EntityFolderPath.Rebase(folder, oldPath, newPath);
                    if (moved.Length > 0 && added.Add(moved))
                    {
                        changes.Add(new AddEntityFolder(moved));
                    }
                }
            }
            // 暗黙のフォルダ(エンティティだけが指していた)を改名したときも、行き先を明示して残す。
            if (keepSelf && added.Add(newPath))
            {
                changes.Add(new AddEntityFolder(newPath));
            }
            foreach (Entity root in asset.Entities)
            {
                if (root.FolderPath.Length > 0 && EntityFolderPath.IsSameOrUnder(root.FolderPath, oldPath))
                {
                    changes.Add(new SetEntityFolder(root.Id, EntityFolderPath.Rebase(root.FolderPath, oldPath, newPath)));
                }
            }
            return changes;
        }
    }
}
