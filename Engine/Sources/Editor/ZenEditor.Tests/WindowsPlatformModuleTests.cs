using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Platform.Windows;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Core はプラットフォームアセンブリを参照しない(<see cref="ContentModule"/> は BCL 列挙を既定登録するだけ)。
    /// Windows 固有の高速版は <see cref="WindowsPlatformModule"/> が自己登録で**後勝ち上書き**する —
    /// ホスト(App/CLI)と同じ合成順(DataModules → Discover(Runtime))で実際にそうなることを保証する。
    /// </summary>
    public sealed class WindowsPlatformModuleTests
    {
        [Fact]
        public void DataModulesAlone_UsesManagedEnumerator()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            using ServiceProvider provider = services.BuildServiceProvider();

            Assert.IsType<ManagedDirectoryEnumerator>(provider.GetRequiredService<IDirectoryEnumerator>());
        }

        [Fact]
        public void HostComposition_OnWindows_OverridesWithWin32Enumerator()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            ModuleManager.RegisterAll(services, ModuleDiscovery.Discover(ModuleKind.Runtime));
            using ServiceProvider provider = services.BuildServiceProvider();

            IDirectoryEnumerator enumerator = provider.GetRequiredService<IDirectoryEnumerator>();
            if (OperatingSystem.IsWindows())
            {
                Assert.IsType<Win32DirectoryEnumerator>(enumerator);
            }
            else
            {
                Assert.IsType<ManagedDirectoryEnumerator>(enumerator);
            }
        }
    }
}
