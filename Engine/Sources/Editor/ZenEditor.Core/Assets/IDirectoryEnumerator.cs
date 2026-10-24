using System;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>1 ディレクトリ直下のエントリ(名前 + フォルダか否か)。</summary>
    public readonly record struct DirEntry(string Name, bool IsDirectory);

    /// <summary>
    /// ディレクトリ列挙の抽象。既定は <see cref="ManagedDirectoryEnumerator"/>(BCL)。Windows では
    /// 高速な Win32 実装(FindFirstFile)を注入する。Core を特定プラットフォームへ依存させないための seam。
    /// </summary>
    public interface IDirectoryEnumerator
    {
        /// <summary>realPath 直下のエントリ(`.`/`..` は除く)。例外時は空。</summary>
        IEnumerable<DirEntry> Enumerate(string realPath);
    }

    /// <summary>BCL の <see cref="Directory.EnumerateFileSystemEntries(string)"/> 版(クロスプラットフォーム既定)。</summary>
    public sealed class ManagedDirectoryEnumerator : IDirectoryEnumerator
    {
        public IEnumerable<DirEntry> Enumerate(string realPath)
        {
            IEnumerable<string> entries;
            try
            {
                entries = Directory.EnumerateFileSystemEntries(realPath);
            }
            catch (Exception ex) when (ex is UnauthorizedAccessException or DirectoryNotFoundException or IOException)
            {
                yield break;
            }

            foreach (string entry in entries)
            {
                bool isDir;
                try { isDir = Directory.Exists(entry); }
                catch { continue; }
                yield return new DirEntry(Path.GetFileName(entry), isDir);
            }
        }
    }
}
