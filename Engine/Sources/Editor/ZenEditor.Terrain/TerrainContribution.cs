using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Terrain
{
    /// <summary>Terrain の型(Factory + 外部 cooker)をレジストリへ登録する。ファイルドロップの importer は持たない(UE 同型)。</summary>
    internal sealed class TerrainContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public TerrainContribution(IAssetTypeRegistry types)
        {
            _types = types;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(TerrainAsset),
                DisplayName = "Terrain",
                AccentColor = "#5CA85C",
                Factory = new TerrainFactory(), // "New Asset → Terrain"。ハイトマップは後から Import Heightmap…
                Cooker = new TerrainCooker(),
                // ランタイム(ResTerrain)は ZPRB TerrainProduct のみ読む → cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
