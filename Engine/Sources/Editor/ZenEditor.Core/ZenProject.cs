using System.IO;
using Tomlyn;
using Tomlyn.Model;

namespace ZenEditor.Core
{
    /// <summary>
    /// プロジェクトファイル(<c>*.znproj</c>, TOML)の<b>シリアライズ DTO</b>。中身は版数のみ
    /// (<see cref="FileVersion"/> / <see cref="EngineVersion"/>)。
    /// ディレクトリ・レイアウト(Content/Plugins/Saved/Config)は派生情報なのでここには持たず、
    /// <see cref="EditorPaths"/> が .znproj の場所を起点に決める。
    /// </summary>
    public sealed class ZenProject
    {
        /// <summary>.znproj フォーマット版(TOML <c>FileVersion</c>)。</summary>
        public int FileVersion { get; init; }

        /// <summary>対象エンジン版(TOML <c>EngineVersion</c>)。</summary>
        public string EngineVersion { get; init; } = string.Empty;

        /// <summary>.znproj(TOML)を読み、DTO へパースする。失敗時 false(out は空モデル)。</summary>
        public static bool TryLoad(string projectFilePath, out ZenProject project)
        {
            project = new ZenProject();
            if (string.IsNullOrEmpty(projectFilePath) || !File.Exists(projectFilePath))
            {
                return false;
            }

            TomlTable model;
            try
            {
                model = Toml.ToModel(File.ReadAllText(projectFilePath));
            }
            catch
            {
                return false; // パース失敗。
            }

            project = new ZenProject
            {
                FileVersion = GetInt(model, "FileVersion"),
                EngineVersion = GetString(model, "EngineVersion") ?? string.Empty,
            };
            return true;
        }

        private static int GetInt(TomlTable model, string key) =>
            model.TryGetValue(key, out object? v) && v is long l ? (int)l : 0; // TOML 整数は long

        private static string? GetString(TomlTable model, string key) =>
            model.TryGetValue(key, out object? v) && v is string s ? s : null;
    }
}
