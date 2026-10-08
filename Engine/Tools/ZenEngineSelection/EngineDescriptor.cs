using System.Text.Json;

namespace ZenEngineSelection
{
    /// <summary>
    /// エンジンのルートにある <c>Engine.json</c>(共有。Docs/Design/ProjectLauncher.md §2-1)。
    /// パスはすべてエンジンのルートからの相対。
    /// </summary>
    public sealed class EngineDescriptor
    {
        public const string FileName = "Engine.json";
        public const int CurrentFileVersion = 1;

        /// <summary>エンジンのルート(Engine.json のあるフォルダ。絶対パス)。</summary>
        public required string Root { get; init; }

        public required string Name { get; init; }

        public required string Version { get; init; }

        /// <summary>同梱プロジェクト(.znproj のルート相対パス)。</summary>
        public IReadOnlyList<string> Projects { get; init; } = Array.Empty<string>();

        /// <summary>エディタ exe の候補(ルート相対。存在するもののうち最も新しくビルドされたものを使う)。</summary>
        public IReadOnlyList<string> Editor { get; init; } = Array.Empty<string>();

        /// <summary>ソリューション生成のスクリプト(ルート相対)。無ければ空。</summary>
        public string GenerateProjectFiles { get; init; } = string.Empty;

        public static bool Exists(string root) => File.Exists(Path.Combine(root, FileName));

        /// <summary>読む。無い・壊れている・新しい形式なら理由付きで投げる。</summary>
        public static EngineDescriptor Load(string root)
        {
            string fullRoot = Path.GetFullPath(root);
            string file = Path.Combine(fullRoot, FileName);
            if (!File.Exists(file))
            {
                throw new EngineSelectionException($"{FileName} がありません: {file}");
            }
            try
            {
                // コメント不可: エディタのビルドが同じファイルから版を取り出す(ZenEditor.App.csproj)ので、
                // コメント内の "version" で両者が食い違わないようにする。
                using JsonDocument doc = JsonDocument.Parse(File.ReadAllText(file));
                JsonElement json = doc.RootElement;
                int fileVersion = json.TryGetProperty("fileVersion", out JsonElement fv) ? fv.GetInt32() : 0;
                if (fileVersion > CurrentFileVersion)
                {
                    throw new EngineSelectionException(
                        $"{file} は新しい形式(fileVersion {fileVersion})です。ZenVersionSelector を更新してください。");
                }
                string name = RequiredString(json, "name", file);
                string version = RequiredString(json, "version", file);
                return new EngineDescriptor
                {
                    Root = fullRoot,
                    Name = name,
                    Version = version,
                    Projects = StringArray(json, "projects"),
                    Editor = StringArray(json, "editor"),
                    GenerateProjectFiles = json.TryGetProperty("generateProjectFiles", out JsonElement g)
                        ? g.GetString() ?? string.Empty : string.Empty,
                };
            }
            catch (Exception ex) when (ex is JsonException or InvalidOperationException or FormatException)
            {
                throw new EngineSelectionException($"{file} を読めません: {ex.Message}", ex);
            }
        }

        /// <summary>このエンジンが同梱するプロジェクトか(projects に入っているか)。</summary>
        public bool ListsProject(string projectFile) =>
            Projects.Any(p => PathUtil.SamePath(Path.Combine(Root, p), projectFile));

        /// <summary>
        /// エディタ exe。候補のうち存在するものから、いちばん新しくビルドされたもの(古い Release が新しい Debug に勝たない)。
        /// どれも無ければ理由付きで投げる。
        /// </summary>
        public string FindEditor()
        {
            string? newest = Editor
                .Select(candidate => Path.GetFullPath(Path.Combine(Root, candidate)))
                .Where(File.Exists)
                .OrderByDescending(File.GetLastWriteTimeUtc)
                .FirstOrDefault();
            if (newest is not null)
            {
                return newest;
            }
            string tried = Editor.Count == 0 ? "(Engine.json の editor が空)"
                : string.Join(Environment.NewLine, Editor.Select(e => "  " + Path.GetFullPath(Path.Combine(Root, e))));
            throw new EngineSelectionException($"エンジン {Describe()} のエディタがビルドされていません。探した場所:{Environment.NewLine}{tried}");
        }

        public string Describe() => $"{Name} {Version}({Root})";

        private static string RequiredString(JsonElement json, string key, string file)
        {
            if (json.TryGetProperty(key, out JsonElement value) && value.ValueKind == JsonValueKind.String
                && !string.IsNullOrWhiteSpace(value.GetString()))
            {
                return value.GetString()!;
            }
            throw new EngineSelectionException($"{file} に \"{key}\" がありません。");
        }

        private static IReadOnlyList<string> StringArray(JsonElement json, string key)
        {
            if (!json.TryGetProperty(key, out JsonElement value) || value.ValueKind != JsonValueKind.Array)
            {
                return Array.Empty<string>();
            }
            return value.EnumerateArray().Select(e => e.GetString() ?? string.Empty).Where(s => s.Length > 0).ToArray();
        }
    }
}
