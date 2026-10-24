using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Platform.Windows
{
    /// <summary>
    /// 高速な Win32 列挙(FindFirstFile/FindNextFile)版。<see cref="FileSystem.VisitDirectoriesStat"/> を使う。
    /// Windows 専用。<see cref="WindowsPlatformModule"/> が Windows 上でのみ <see cref="IDirectoryEnumerator"/> を上書き登録する
    /// (Core は <see cref="ManagedDirectoryEnumerator"/> を既定登録し、このアセンブリを知らない)。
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
