using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Placement.Ledger;
using ZenEditor.Placement.Model;

namespace ZenEditor.Placement
{
    /// <summary>
    /// Procedural placement ドメイン(型 'BIOM' = <see cref="BiomeAsset"/>、'PLCG' = <see cref="PlacementGraphAsset"/>、
    /// レベル拡張 = 台帳)を基盤へ自己登録するモジュール。UI 非依存(CLI の焼きからも走査される)。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class PlacementModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, PlacementContribution>();
            // レベルに載る台帳(ブロブ)。SceneService が IEnumerable<IEntityDocumentExtension> で拾う。
            services.AddSingleton<PlacementOverridesLevelExtension>();
            services.AddSingleton<IEntityDocumentExtension>(sp => sp.GetRequiredService<PlacementOverridesLevelExtension>());
        }
    }

    /// <summary>Biome / PlacementGraph の型(Factory)をレジストリへ登録する。cook(recipe/焼き)は焼きホスト側の別経路。</summary>
    internal sealed class PlacementContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public PlacementContribution(IAssetTypeRegistry types)
        {
            _types = types;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(BiomeAsset),
                DisplayName = "Biome",
                AccentColor = "#7FB069",
                Factory = new BiomeFactory(), // "New Asset → Biome"
                Cooker = new Recipe.BiomeCooker(_types), // 'PLRC' レシピを product に(ランタイム = Runtime tier の GPU 生成)
                RuntimeUsesCookedOutput = true,
            });
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(PlacementGraphAsset),
                DisplayName = "Placement Graph",
                AccentColor = "#5C9EAD",
                Factory = new PlacementGraphFactory(), // "New Asset → Placement Graph"
            });
        }
    }

    /// <summary>"New Asset → Biome"。空のバイオーム(レイヤーなし)。</summary>
    public sealed class BiomeFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options) => new BiomeAsset();
    }

    /// <summary>"New Asset → Placement Graph"。Output ノードだけの空グラフ。</summary>
    public sealed class PlacementGraphFactory : IAssetFactory
    {
        public object? CreateDefaultOptions() => null;

        public Asset Create(object? options)
        {
            var graph = new PlacementGraphAsset();
            graph.Nodes.Add(new PlacementGraphNode { Kind = PlacementNodeKind.Output, EditorX = 400, EditorY = 200 });
            return graph;
        }
    }
}
