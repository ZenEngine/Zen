using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    // BC7 圧縮は重いので外部ツール(Zen-TextureCooker.exe = C++ texcook)へ委譲。in-proc では焼かず起動仕様を返す。
    // W/H は渡さない: ツールが入力 .znasset の payload(tagged)の SourceData.Width/Height を直読みする
    // (guid も入力ヘッダから引き継ぐ)。ランタイムは cooked のヘッダ guid で参照解決する。
    internal sealed class TextureCooker : IExternalAssetCooker
    {
        private const string ToolName = "Zen-TextureCooker.exe";

        public Type AssetType => typeof(Texture2DAsset);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context)
        {
            string exe = EngineTools.ResolveTool(ToolName)
                ?? throw new FileNotFoundException(
                    $"{ToolName} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.");
            return new ExternalCookCommand(
                exe,
                new[] { "--in", context.AssetFilePath, "--out", context.OutputPath, "--format", "bc7" },
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(2));
        }
    }
}
