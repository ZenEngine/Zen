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

        /// <summary>
        /// Field の計画(Docs/Design/TerrainFields.md §2)を一時ファイルへ書いてパスを返す(Field の行もボリュームも無ければ null)。
        /// 属性表は <see cref="AssetCookContext.TryOpenSource"/> で読む = cook の依存に記録され、表を変えると再 cook される。
        /// </summary>
        private static string? WriteFieldPlan(AssetCookContext context)
        {
            Terrain.TerrainAttributeTable table = Terrain.TerrainAttributeTable.CreateDefault();
            if (Terrain.TerrainAttributes.ConfigDir is { } configDir)
            {
                // 元のファイルを読む = cook の依存に記録される(表を変えると再 cook)。中身の解釈は窓口と同じ手順。
                if (Terrain.TerrainAttributes.SourceFilePath is { } sourcePath)
                {
                    _ = context.TryOpenSource(sourcePath, out _);
                }
                table = Terrain.TerrainAttributes.Load(configDir, out string error);
                if (error.Length > 0)
                {
                    // 通らない表で黙って別の結果を焼かない(ゲーム設定 › 地形の属性 を直す)。
                    throw new InvalidDataException($"地形の属性の表が検証に通りません: {error}");
                }
            }
            return Terrain.TerrainFieldPlan.WriteSideInput(context.AssetFilePath, table);
        }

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
            string? fields = WriteFieldPlan(context);
            if (fields != null)
            {
                arguments.Add("--fields");
                arguments.Add(fields);
            }
            return new ExternalCookCommand(
                exe,
                arguments,
                Path.GetDirectoryName(context.AssetFilePath) ?? ".",
                TimeSpan.FromMinutes(5));
        }
    }
}
