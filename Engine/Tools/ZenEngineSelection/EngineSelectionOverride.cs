using System.Text.Json;
using System.Text.Json.Nodes;

namespace ZenEngineSelection
{
    /// <summary>
    /// 個人の上書き <c>&lt;プロジェクト&gt;/Saved/EngineSelection.json</c>(Git 管理外。Docs/Design/ProjectLauncher.md §2-3)。
    /// このプロジェクトをどのエンジンで開くかを、この PC だけで決める。.znproj は書き換えない。
    /// </summary>
    public static class EngineSelectionOverride
    {
        public const string RelativePath = "Saved/EngineSelection.json";
        public const int CurrentFileVersion = 1;

        public static string FilePathFor(ProjectFile project) => Path.Combine(project.Directory, RelativePath);

        /// <summary>上書きのエンジンの場所。無ければ null。</summary>
        public static string? Read(ProjectFile project)
        {
            string file = FilePathFor(project);
            if (!File.Exists(file))
            {
                return null;
            }
            try
            {
                using JsonDocument doc = JsonDocument.Parse(File.ReadAllText(file),
                    new JsonDocumentOptions { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true });
                JsonElement json = doc.RootElement;
                int fileVersion = json.TryGetProperty("fileVersion", out JsonElement fv) ? fv.GetInt32() : 0;
                if (fileVersion > CurrentFileVersion)
                {
                    throw new EngineSelectionException(
                        $"{file} は新しい形式(fileVersion {fileVersion})です。ZenVersionSelector を更新してください。");
                }
                string? path = json.TryGetProperty("enginePath", out JsonElement p) ? p.GetString() : null;
                if (string.IsNullOrWhiteSpace(path))
                {
                    throw new EngineSelectionException($"{file} に enginePath がありません。");
                }
                return path;
            }
            catch (Exception ex) when (ex is JsonException or InvalidOperationException or FormatException)
            {
                throw new EngineSelectionException($"{file} を読めません: {ex.Message}", ex);
            }
        }

        /// <summary>
        /// 書く。既存のファイルが新しい形式なら、内容を残したまま投げる(知らない情報を消さない)。
        /// 壊れているだけなら書き直してよい(このファイルは選択ツールだけが書く)。
        /// </summary>
        public static void Write(ProjectFile project, string engineRoot)
        {
            string file = FilePathFor(project);
            if (File.Exists(file) && ReadFileVersion(file) is int existing && existing > CurrentFileVersion)
            {
                throw new EngineSelectionException(
                    $"{file} は新しい形式(fileVersion {existing})です。ZenVersionSelector を更新してください(上書きしません)。");
            }
            var root = new JsonObject
            {
                ["fileVersion"] = CurrentFileVersion,
                ["enginePath"] = PathUtil.Normalize(engineRoot),
            };
            PathUtil.WriteAllTextAtomic(FilePathFor(project), root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }

        private static int? ReadFileVersion(string file)
        {
            try
            {
                using JsonDocument doc = JsonDocument.Parse(File.ReadAllText(file),
                    new JsonDocumentOptions { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true });
                JsonElement root = doc.RootElement;
                if (root.ValueKind != JsonValueKind.Object)
                {
                    return null; // 形が壊れている
                }
                if (!root.TryGetProperty("fileVersion", out JsonElement fv))
                {
                    return 0;
                }
                return fv.ValueKind == JsonValueKind.Number && fv.TryGetInt32(out int v) ? v : null;
            }
            catch (JsonException)
            {
                return null;
            }
        }

        public static bool Clear(ProjectFile project)
        {
            string file = FilePathFor(project);
            if (!File.Exists(file))
            {
                return false;
            }
            File.Delete(file);
            return true;
        }
    }
}
