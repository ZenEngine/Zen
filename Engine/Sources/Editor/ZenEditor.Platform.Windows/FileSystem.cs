
using System;
using System.IO;
using System.Runtime.Versioning;
using Windows.Win32;
using Windows.Win32.Storage.FileSystem;

namespace ZenEditor.Platform.Windows
{
    public record FileInfoSlim
    {
        public bool IsDirectory { get; init; }
    }

    public static class FileSystem
    {
        [SupportedOSPlatform("windows10.0.0")]
        public static void VisitDirectoriesStat(string path, Func<string, FileInfoSlim, bool> action)
        {
            WIN32_FIND_DATAW findFileData = new();

            // @TODO FindFirstFileExの方が早いかもしれない。
            using (FindCloseSafeHandle handle = PInvoke.FindFirstFile(path + "/" + "*.*", out findFileData))
            {

                if (!handle.IsInvalid)
                {
                    do
                    {
                        ReadOnlySpan<char> fileName = findFileData.cFileName.AsReadOnlySpan().SliceAtNull();

                        if (fileName.Length == 1 && fileName[0] == '.')
                        {
                            continue;
                        }

                        if (fileName.Length == 2 && fileName[0] == '.' && fileName[1] == '.')
                        {
                            continue;
                        }

                        if(!action.Invoke(
                            path + "/" + fileName.ToString(),
                            new FileInfoSlim()
                            {
                                 IsDirectory = (findFileData.dwFileAttributes & (uint)FileAttributes.Directory) != 0,
                            }))
                        {
                            break;
                        }
                    } 
                    while (PInvoke.FindNextFile(handle, out findFileData));
                }
            }
        }
    }
}
