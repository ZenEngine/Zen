using Avalonia;
using System;

namespace ZenEditor.App
{
    internal static class Program
    {
        // Avalonia の初期化は SynchronizationContext 等が整う前に他コードを呼ばないよう
        // [STAThread] な Main から行う。
        [STAThread]
        public static void Main(string[] args) => BuildAvaloniaApp()
            .StartWithClassicDesktopLifetime(args);

        public static AppBuilder BuildAvaloniaApp()
            => AppBuilder.Configure<App>()
                .UsePlatformDetect()
                .WithInterFont()
                .LogToTrace();
    }
}
