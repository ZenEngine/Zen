using System;
using System.Collections.Generic;
using ZenEditor.Platform.Windows;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 高速な Win32 列挙(FindFirstFile/FindNextFile)版。<see cref="FileSystem.VisitDirectoriesStat"/> を使う。
    /// Windows 専用。非 Windows では空を返す(呼び出し側は OS で <see cref="ManagedDirectoryEnumerator"/> を選ぶ)。
    /// </summary>
    public sealed class Win32DirectoryEnumerator : IDirectoryEnumerator
    {
        public IEnumerable<DirEntry> Enumerate(string realPath)
        {
            var list = new List<DirEntry>();
            if (!OperatingSystem.IsWindowsVersionAtLeast(10))
            {
                return list;
            }
            try
            {
                FileSystem.VisitDirectoriesStat(realPath, (fullPath, info) =>
                {
                    int slash = fullPath.LastIndexOf('/');
                    string name = slash < 0 ? fullPath : fullPath.Substring(slash + 1);
                    list.Add(new DirEntry(name, info.IsDirectory));
                    return true;
                });
            }
            catch
            {
                // アクセス不可等は空扱い。
            }
            return list;
        }
    }
}
