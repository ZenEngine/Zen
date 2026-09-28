using System;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 地形の cook は外部ツール(Zen-TerrainCooker.exe = C++ terraincook)へ委譲する。ツールは入力 .znasset の
    /// payload(ZTFS v2)からパラメータを、bulk から高さ/マテリアル ID を読み、ZPRB TerrainProduct を書く。
    /// </summary>
    internal sealed class TerrainCooker : IExternalAssetCooker
    {
        private const string ToolName = "Zen-TerrainCooker.exe";

        public Type AssetType => typeof(TerrainAsset);

        /// <summary>cook の実装 = Zen-TerrainCookHost.dll(exe は薄いラッパ)。</summary>
        private const string ImplementationName = "Zen-TerrainCookHost.dll";

        /// <summary>
        /// キャッシュのスタンプは**実装 DLL** のもの。exe のスタンプだと、DLL だけ作り直したとき(exe は再リンクされない)に
        /// ソースがバイナリより新しい → exe のバイナリハッシュへフォールバック → キーが変わらず旧 cook を掴む(2026-09-29 に発生)。
        /// </summary>
        public string CacheStamp => EngineTools.ToolSourceStamp(ImplementationName);

        public object? CreateDefaultOptions() => null;

        public ExternalCookCommand BuildCommand(AssetCookContext context)
        {
            string exe = EngineTools.ResolveTool(ToolName)
                ?? throw new FileNotFoundException(
                    $"{ToolName} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.");
            var arguments = new System.Collections.Generic.List<string>
            {
                "--in", context.AssetFilePath, "--out", context.OutputPath,
            };
            return new ExternalCookCommand(
                exe,
                arguments,
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(5));
        }
    }
}
