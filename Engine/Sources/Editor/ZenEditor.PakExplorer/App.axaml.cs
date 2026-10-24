using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using ZenEditor.Controls;
using ZenEditor.PakExplorer.Archive;
using ZenEditor.PakExplorer.UnrealPak;
using ZenEditor.PakExplorer.ViewModels;
using ZenEditor.UI;

namespace ZenEditor.PakExplorer;

public partial class App : Application
{
    public override void Initialize()
    {
        AvaloniaXamlLoader.Load(this);
        // ZenEditor.Controls のブラシ既定(テーマが定義済みなら何もしない)。
        ControlResources.Ensure();
    }

    public override void OnFrameworkInitializationCompleted()
    {
        if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
        {
            // 形式の台帳: 新しいアーカイブ形式はここに 1 行足す(UI は IArchiveDocument しか見ない)。
            var formats = new ArchiveFormatRegistry()
                .Register(new UePakFormat());

            var window = new Views.MainWindow();
            var dialogs = new StorageProviderFileDialogService(() => window);
            var vm = new MainViewModel(formats, dialogs);
            window.DataContext = vm;
            desktop.MainWindow = window;

            // 引数にパスがあれば起動時に開く(関連付け/ドラッグ起動)。
            string? initial = desktop.Args?.FirstOrDefault(a => !a.StartsWith('-') && File.Exists(a));
            if (initial is not null)
            {
                window.Opened += async (_, _) => await vm.OpenPathAsync(initial);
            }
        }
        base.OnFrameworkInitializationCompleted();
    }
}
