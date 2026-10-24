using Avalonia;
using Avalonia.Headless;
using Avalonia.Themes.Fluent;
using ZenEditor.UITests;

[assembly: AvaloniaTestApplication(typeof(TestAppBuilder))]

namespace ZenEditor.UITests
{
    /// <summary>
    /// ヘッドレスUIテスト用の最小 Avalonia アプリ(Fluent のみ)。
    /// Nodify テーマはあえて入れない = MaterialEditorView がテーマを自前で取り込み、
    /// 素の Window でも自己完結して描画できることまで保証する。
    /// </summary>
    public sealed class HeadlessTestApp : Application
    {
        public override void Initialize() => Styles.Add(new FluentTheme());
    }

    public static class TestAppBuilder
    {
        public static AppBuilder BuildAvaloniaApp() =>
            AppBuilder.Configure<HeadlessTestApp>().UseHeadless(new AvaloniaHeadlessPlatformOptions());
    }
}
