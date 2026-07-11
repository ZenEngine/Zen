using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    // 圧縮は外部ツール(Zen-TextureCooker.exe = C++ texcook)へ委譲。in-proc では焼かず起動仕様を返す。
    // Compression(役割)はここで読んで --compression で渡す(texcook が cxxopts でパースしフォーマット/sRGB を決める)。
    // W/H は渡さない: ツールが入力 .znasset の payload(tagged)の SourceData.Width/Height を直読みする
    // (guid も入力ヘッダから引き継ぐ)。ランタイムは cooked のヘッダ guid で参照解決する。
    internal sealed class TextureCooker : IExternalAssetCooker
    {
        private const string ToolName = "Zen-TextureCooker.exe";
        private readonly AssetSerializer _serializer;

        public TextureCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(Texture2DAsset);

        // cook 実装は外部ツールなので、exe の内容ハッシュがそのまま cook キャッシュの無効化キーになる。
        public string CacheStamp => EngineTools.ToolStamp(ToolName);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context)
        {
            string exe = EngineTools.ResolveTool(ToolName)
                ?? throw new FileNotFoundException(
                    $"{ToolName} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.");
            // ソースの Compression を読んで意味づけを渡す(BaseColor/NormalMap/PackedMask/HDR/Uncompressed)。
            TextureCompression compression = _serializer.Read(context.AssetFilePath) is Texture2DAsset tex
                ? tex.Compression : TextureCompression.BaseColor;
            return new ExternalCookCommand(
                exe,
                new[]
                {
                    "--in", context.AssetFilePath, "--out", context.OutputPath,
                    "--compression", compression.ToString().ToLowerInvariant(),
                },
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(2));
        }
    }
}
