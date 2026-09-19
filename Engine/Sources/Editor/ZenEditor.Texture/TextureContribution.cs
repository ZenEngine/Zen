using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Texture
{
    /// <summary>Texture の型/importer をレジストリへ登録する(DI 構築後の Contribute 時。Material と同型)。</summary>
    internal sealed class TextureContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetImporterRegistry _importers;

        public TextureContribution(IAssetTypeRegistry types, IAssetImporterRegistry importers)
        {
            _types = types;
            _importers = importers;
        }

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(Texture2DAsset),
                DisplayName = "Texture",
                AccentColor = "#E5484D",
                // cook は Zen-TextureCookHost.dll(C++ texcook)へ P/Invoke で委譲。Compression 等はアセットから読んで値で渡す。
                Cooker = new TextureCooker(_types),
                // ランタイム(ResTexture)はソース(TextureSource payload)を読めない → cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });
            _importers.RegisterImporter(new TextureImporter());

            // キューブテクスチャ(環境マップ。equirect .hdr/.exr → cook で cube 化)。
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(TextureCubeAsset),
                DisplayName = "Texture Cube",
                AccentColor = "#E58A2E",
                Cooker = new TextureCubeCooker(_types),
                RuntimeUsesCookedOutput = true, // ランタイム(ResTextureCube)は ZPRB のみ読む
            });
            _importers.RegisterImporter(new TextureCubeImporter());
        }
    }
}
