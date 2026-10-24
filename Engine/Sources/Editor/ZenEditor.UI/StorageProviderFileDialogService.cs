using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Platform.Storage;
using ZenEditor.Mvvm;

namespace ZenEditor.UI
{
    /// <summary>
    /// <see cref="IFileDialogService"/> の Avalonia 実装(StorageProvider)。親窓は <paramref name="anchor"/> で
    /// 都度解決する(既定はアプリの MainWindow。ツールは自窓を返す Func を渡す)。
    /// 親が無い(ヘッドレス等)ときは何も選ばれなかった扱いで返す。
    /// </summary>
    public sealed class StorageProviderFileDialogService : IFileDialogService
    {
        private readonly Func<TopLevel?> _anchor;

        public StorageProviderFileDialogService(Func<TopLevel?>? anchor = null)
        {
            _anchor = anchor ?? MainWindowAnchor;
        }

        private static TopLevel? MainWindowAnchor()
            => (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;

        private IStorageProvider? Storage => _anchor()?.StorageProvider;

        public async Task<IReadOnlyList<string>> PickOpenFilesAsync(FileDialogOptions options)
        {
            IStorageProvider? storage = Storage;
            if (storage is null)
            {
                return [];
            }
            IReadOnlyList<IStorageFile> files = await storage.OpenFilePickerAsync(new FilePickerOpenOptions
            {
                Title = options.Title,
                AllowMultiple = options.AllowMultiple,
                FileTypeFilter = ToFileTypes(options.Filters),
                SuggestedStartLocation = await StartLocationAsync(storage, options.InitialDirectory),
            });
            return files.Select(f => f.TryGetLocalPath()).Where(p => !string.IsNullOrEmpty(p)).Select(p => p!).ToList();
        }

        public async Task<string?> PickSaveFileAsync(FileDialogOptions options)
        {
            IStorageProvider? storage = Storage;
            if (storage is null)
            {
                return null;
            }
            IStorageFile? file = await storage.SaveFilePickerAsync(new FilePickerSaveOptions
            {
                Title = options.Title,
                SuggestedFileName = options.SuggestedFileName,
                FileTypeChoices = ToFileTypes(options.Filters),
                SuggestedStartLocation = await StartLocationAsync(storage, options.InitialDirectory),
            });
            return file?.TryGetLocalPath();
        }

        public async Task<string?> PickFolderAsync(FileDialogOptions options)
        {
            IStorageProvider? storage = Storage;
            if (storage is null)
            {
                return null;
            }
            IReadOnlyList<IStorageFolder> folders = await storage.OpenFolderPickerAsync(new FolderPickerOpenOptions
            {
                Title = options.Title,
                AllowMultiple = false,
                SuggestedStartLocation = await StartLocationAsync(storage, options.InitialDirectory),
            });
            return folders.Count > 0 ? folders[0].TryGetLocalPath() : null;
        }

        private static IReadOnlyList<FilePickerFileType>? ToFileTypes(IReadOnlyList<FileTypeFilter> filters)
            => filters.Count == 0
                ? null
                : filters.Select(f => new FilePickerFileType(f.Name) { Patterns = f.Patterns }).ToList();

        private static async Task<IStorageFolder?> StartLocationAsync(IStorageProvider storage, string? directory)
            => string.IsNullOrEmpty(directory) || !Directory.Exists(directory)
                ? null
                : await storage.TryGetFolderFromPathAsync(directory);
    }
}
