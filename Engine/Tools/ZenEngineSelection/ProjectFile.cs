using Tomlyn;
using Tomlyn.Model;

namespace ZenEngineSelection
{
    /// <summary>エンジンの選択に要る <c>.znproj</c> の情報(場所と EngineVersion だけ)。</summary>
    public sealed class ProjectFile
    {
        public const string Extension = ".znproj";

        public required string Path { get; init; }

        /// <summary>このプロジェクトを作ったエンジンの版(範囲指定なし。完全一致で探す)。</summary>
        public required string EngineVersion { get; init; }

        public string Directory => System.IO.Path.GetDirectoryName(Path)!;

        public static ProjectFile Load(string path)
        {
            string full = System.IO.Path.GetFullPath(path);
            if (!File.Exists(full))
            {
                throw new EngineSelectionException($"プロジェクトファイルがありません: {full}");
            }
            TomlTable model;
            try
            {
                model = Toml.ToModel(File.ReadAllText(full));
            }
            catch (TomlException ex)
            {
                throw new EngineSelectionException($"{full} を読めません: {ex.Message}", ex);
            }
            if (!model.TryGetValue("EngineVersion", out object? value) || value is not string version
                || string.IsNullOrWhiteSpace(version))
            {
                throw new EngineSelectionException($"{full} に EngineVersion がありません(どの版のエンジンで開くか決められません)。");
            }
            return new ProjectFile { Path = full, EngineVersion = version.Trim() };
        }
    }
}
