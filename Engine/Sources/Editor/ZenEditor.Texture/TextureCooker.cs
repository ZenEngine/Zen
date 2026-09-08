using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    // 圧縮は外部ツール(Zen-TextureCooker.exe = C++ texcook)へ委譲。in-proc では焼かず起動仕様を返す。
    // Compression(役割)と W/H はここで読んで CLI(--compression/--width/--height)で渡す。
    // **native に source payload を読ませない**(AssetSystemV2: source は C# 閉域。v2 FieldTagged 化で
    // native の ZTBS 直読みは新規アセットに対して成立しなくなった。native 側の payload fallback は
    // 旧 ZTBS アセット専用の遺物)。guid は入力ヘッダから引き継ぎ、ランタイムは cooked のヘッダ guid で参照解決する。
    internal sealed class TextureCooker : IExternalAssetCooker
    {
        private const string ToolName = "Zen-TextureCooker.exe";
        private readonly AssetSerializer _serializer;

        public TextureCooker(IAssetTypeRegistry types) => _serializer = new AssetSerializer(types);

        public Type AssetType => typeof(Texture2DAsset);

        // cook 実装は外部ツールなので、exe のリンク閉包のソース内容ハッシュが cook キャッシュの無効化キーになる。
        public string CacheStamp => EngineTools.ToolSourceStamp(ToolName);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context)
        {
            string exe = EngineTools.ResolveTool(ToolName)
                ?? throw new FileNotFoundException(
                    $"{ToolName} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.");
            // ソースの Compression/寸法を読んで CLI で渡す(native は payload を掘らない)。
            var texture = _serializer.Read(context.AssetFilePath) as Texture2DAsset;
            TextureCompression compression = texture?.Compression ?? TextureCompression.BaseColor;
            // AddressMode も CLI で渡す(native は payload を掘らない契約)。cook キャッシュは
            // アセット payload のハッシュ + ToolStamp(exe 内容)で無効化される = 値変更/ツール更新の両方で再 cook。
            TextureAddress address = texture?.AddressMode ?? TextureAddress.Wrap;
            var arguments = new System.Collections.Generic.List<string>
            {
                "--in", context.AssetFilePath, "--out", context.OutputPath,
                "--compression", compression.ToString().ToLowerInvariant(),
                "--address", address.ToString().ToLowerInvariant(),
            };
            // sRGB は Compression から導出する(BaseColor のみ sRGB)。導出は C# 側で完結させ、
            // 値として --srgb で渡す = native は意味づけを知らない(payload を掘らない契約と同じ)。
            arguments.Add("--srgb");
            arguments.Add(compression == TextureCompression.BaseColor ? "1" : "0");
            // mip 生成方式(TextureAsset.MipGen)。texcook 側の既定は average。NoMipmaps = mip0 のみ。
            // Sharpen は未実装(average と同じ)。FromTextureGroup = グループ既定 = average。
            string mipgen = (texture?.MipGen ?? MipGenSettings.FromTextureGroup) switch
            {
                MipGenSettings.NoMipmaps => "none",
                MipGenSettings.PreserveAlphaCoverage => "coverage",
                _ => "average",
            };
            arguments.Add("--mipgen");
            arguments.Add(mipgen);
            if (texture != null && texture.MipGen == MipGenSettings.PreserveAlphaCoverage)
            {
                arguments.Add("--alpha-coverage");
                arguments.Add(Math.Clamp(texture.AlphaCoverageThreshold, 0.0, 1.0)
                    .ToString(System.Globalization.CultureInfo.InvariantCulture));
            }
            if (texture?.SourceData is { Width: > 0, Height: > 0 } source)
            {
                arguments.Add("--width");
                arguments.Add(source.Width.ToString(System.Globalization.CultureInfo.InvariantCulture));
                arguments.Add("--height");
                arguments.Add(source.Height.ToString(System.Globalization.CultureInfo.InvariantCulture));
            }
            return new ExternalCookCommand(
                exe,
                arguments,
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(2));
        }
    }
}
