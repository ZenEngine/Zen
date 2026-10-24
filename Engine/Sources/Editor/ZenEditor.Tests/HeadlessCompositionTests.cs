using System;
using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 独立ヘッドレス exe(cook/import CLI)が <b>UI(Avalonia)無し</b>で
    /// データ層 DI を組み、import/cook サービスを解決できることを保証する。
    /// </summary>
    public class HeadlessCompositionTests
    {
        [Fact]
        public void DataModules_ComposeAssetServices_WithoutUi()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            // レイアウト(EditorPaths)は static。マウント表はホスト(App/CLI)が起動時に与える単一の真実。
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            using ServiceProvider provider = services.BuildServiceProvider();

            // import/cook CLI が必要とする中核サービスが UI 抜きで解決できる。
            Assert.NotNull(provider.GetRequiredService<IAssetImportService>());
            Assert.NotNull(provider.GetRequiredService<IAssetTools>()); // create/duplicate/delete/rename(CLI からも)
            Assert.NotNull(provider.GetRequiredService<IAssetManager>());
            Assert.NotNull(provider.GetRequiredService<IAssetTypeRegistry>());
            Assert.NotNull(provider.GetRequiredService<IAssetImporterRegistry>());
        }

        /// <summary>
        /// ヘッドレス合成(DataModules のビルトイン型 + ドメインモジュール。CLI は同じものを
        /// <c>ModuleDiscovery.Discover(ModuleKind.Runtime)</c> の自己登録で集める)で、
        /// 貢献を回すと型/importer が載ることを保証。型登録は eager factory → **Contribute 時**へ移行済。
        /// Texture は独立ドメイン(<c>ZenEditor.Texture.TextureModule</c>)= DataModules には**含まれない**ことも同時に示す。
        /// </summary>
        [Fact]
        public void HeadlessComposition_RunningContributions_RegistersBuiltinAndDomainTypes()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            // ドメインモジュール(CLI の ModuleDiscovery(Runtime) が拾うものをテストでは明示登録)。
            ModuleManager.RegisterAll(services, new IModule[]
            {
                new ZenEditor.Texture.TextureModule(),
                new ZenEditor.Terrain.TerrainModule(),
                new ZenEditor.Mesh.MeshModule(),
                new ZenEditor.UiLayout.UiLayoutModule(),
            });
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            using ServiceProvider provider = services.BuildServiceProvider();

            // composition root で貢献を一度だけ回す(App.axaml.cs / CliComposition と同じ契約)。
            foreach (IModuleContribution contribution in provider.GetServices<IModuleContribution>())
            {
                contribution.Contribute();
            }

            var types = provider.GetRequiredService<IAssetTypeRegistry>();
            Assert.True(types.TryGetType(typeof(LevelAsset), out _));        // BuiltinAssetTypesModule
            Assert.True(types.TryGetType(typeof(StaticMeshAsset), out _));   // BuiltinAssetTypesModule
            Assert.True(types.TryGetType(typeof(SkinnedMeshAsset), out _));  // BuiltinAssetTypesModule
            Assert.True(types.TryGetType(typeof(UiLayoutAsset), out _));     // BuiltinAssetTypesModule
            Assert.True(types.TryGetType(typeof(Texture2DAsset), out _));    // TextureModule(独立ドメイン)
            Assert.True(types.TryGetType(typeof(TerrainAsset), out _));      // TerrainModule(独立ドメイン)

            var importers = provider.GetRequiredService<IAssetImporterRegistry>();
            Assert.NotNull(importers.FindImporter("foo.fbx")); // FbxMeshImporter(builtin)
            Assert.NotNull(importers.FindImporter("foo.tga")); // TextureImporter(TextureModule)
            Assert.Null(importers.FindImporter("foo.r16"));    // Terrain はドロップ importer を持たない(Create → Import Heightmap)
            Assert.True(types.TryGetType(typeof(TerrainAsset), out AssetTypeDescriptor terrainType) && terrainType.Factory != null);
        }
    }
}
