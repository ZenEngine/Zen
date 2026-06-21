using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// お気に入り(アセット/フォルダへの**参照**)の永続リスト。JSON でユーザディレクトリへ保存する。
    /// 実フォルダではなく参照なので、対象が消えても壊れない(解決時に存在チェック)。
    /// </summary>
    public sealed class FavoritesStore
    {
        private readonly string _filePath;
        private readonly List<string> _paths = new();

        public FavoritesStore(string filePath)
        {
            _filePath = filePath;
            Load();
        }

        public event Action? Changed;

        public IReadOnlyList<string> Paths => _paths;

        public bool Contains(string virtualPath) => _paths.Contains(virtualPath);

        public void Add(string virtualPath)
        {
            if (string.IsNullOrEmpty(virtualPath) || _paths.Contains(virtualPath))
            {
                return;
            }
            _paths.Add(virtualPath);
            Save();
            Changed?.Invoke();
        }

        public void Remove(string virtualPath)
        {
            if (_paths.Remove(virtualPath))
            {
                Save();
                Changed?.Invoke();
            }
        }

        public void Toggle(string virtualPath)
        {
            if (Contains(virtualPath))
            {
                Remove(virtualPath);
            }
            else
            {
                Add(virtualPath);
            }
        }

        private void Load()
        {
            try
            {
                if (File.Exists(_filePath) &&
                    JsonSerializer.Deserialize<List<string>>(File.ReadAllText(_filePath)) is { } list)
                {
                    _paths.Clear();
                    _paths.AddRange(list);
                }
            }
            catch
            {
                // 壊れていても空で続行。
            }
        }

        private void Save()
        {
            try
            {
                string? dir = Path.GetDirectoryName(_filePath);
                if (!string.IsNullOrEmpty(dir))
                {
                    Directory.CreateDirectory(dir);
                }
                File.WriteAllText(_filePath, JsonSerializer.Serialize(_paths));
            }
            catch
            {
                // 保存失敗は致命でない。
            }
        }
    }
}
