using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    // BC7 圧縮は重いので外部ツールへ。in-proc では焼かず、起動仕様を返すだけ(実行はドライバ)。
    internal sealed class TextureCooker : IExternalAssetCooker
    {
        public Type AssetType => typeof(TextureAsset);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context) =>
            new(
                "Tools/texcook.exe",
                new[] { "--in", context.AssetFilePath, "--out", context.OutputPath, "--format", "bc7", "--mips" },
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(2));
    }
}
