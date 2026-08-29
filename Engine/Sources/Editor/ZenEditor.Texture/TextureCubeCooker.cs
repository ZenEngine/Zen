using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// <see cref="TextureCubeAsset"/> の cook(外部ツール委譲)。Zen-TextureCooker.exe --cube が
    /// bulk[0](元 .hdr/.exr)をデコードし equirect→cube 6 面 RGBA16F+mips の ZPRB を書く。
    /// </summary>
    internal sealed class TextureCubeCooker : IExternalAssetCooker
    {
        private const string ToolName = "Zen-TextureCooker.exe";
        private readonly AssetSerializer _serializer;

        public TextureCubeCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(TextureCubeAsset);

        public string CacheStamp => EngineTools.ToolSourceStamp(ToolName);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context)
        {
            string exe = EngineTools.ResolveTool(ToolName)
                ?? throw new FileNotFoundException(
                    $"{ToolName} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.");
            var arguments = new System.Collections.Generic.List<string>
            {
                "--in", context.AssetFilePath, "--out", context.OutputPath, "--cube",
            };
            // オーサリング設定(FaceSize/Compression)。native は payload を掘らない(CLI で渡す)。
            if (_serializer.Read(context.AssetFilePath) is TextureCubeAsset cube)
            {
                if (cube.FaceSize > 0)
                {
                    arguments.Add("--facesize");
                    arguments.Add(cube.FaceSize.ToString(System.Globalization.CultureInfo.InvariantCulture));
                }
                arguments.Add("--compression");
                arguments.Add(cube.Compression == TextureCompression.Uncompressed ? "uncompressed" : "hdr");
            }
            return new ExternalCookCommand(
                exe,
                arguments,
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(2));
        }
    }
}
