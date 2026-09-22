using Avalonia;
using System;

namespace ZenEditor.App
{
    internal static class Program
    {
        // Avalonia の初期化は SynchronizationContext 等が整う前に他コードを呼ばないよう
        // [STAThread] な Main から行う。
        [STAThread]
        public static void Main(string[] args)
        {
            // 再起動で上がってきた場合は、古い方が消えるまでここで待つ(--waitForPid)。
            // 設定を読む前・窓を出す前に待ち切ること: 古い方は終了時に UserEditor.toml を書き戻すので、
            // 先に読むと変更が古い内容で上書きされて消える(窓が 2 枚見えるのも防ぐ)。
            if (EditorRestart.ParseWaitForPid(args) is { } pid)
            {
                EditorRestart.WaitForExit(pid, EditorRestart.WaitTimeout);
            }
            BuildAvaloniaApp().StartWithClassicDesktopLifetime(args);
        }

        public static AppBuilder BuildAvaloniaApp()
            => AppBuilder.Configure<App>()
                .UsePlatformDetect()
                .WithInterFont()
                .LogToTrace();
    }
}
