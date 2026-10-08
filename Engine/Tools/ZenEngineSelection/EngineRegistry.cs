using System.Text.Json;
using System.Text.Json.Nodes;

namespace ZenEngineSelection
{
    /// <summary>登録済みエンジン 1 件の状態(場所は Engines.json、名前・版は毎回その場所の Engine.json)。</summary>
    public sealed record RegisteredEngine(string Path, EngineDescriptor? Descriptor, string? Problem)
    {
        public bool IsAvailable => Descriptor is not null;

        public string Describe() => Descriptor?.Describe() ?? $"(見つからない: {Path} — {Problem})";
    }

    /// <summary>
    /// 個人の側の <c>Engines.json</c>(登録済みエンジンの場所の一覧。Docs/Design/ProjectLauncher.md §2-2)。
    /// 場所だけを持ち、名前・版は読むたびに Engine.json から取る。
    /// </summary>
    public sealed class EngineRegistry
    {
        public const string FileName = "Engines.json";
        public const int CurrentFileVersion = 1;

        private static readonly TimeSpan LockTimeout = TimeSpan.FromSeconds(10);

        public EngineRegistry(string localAppDir)
        {
            FilePath = System.IO.Path.Combine(localAppDir, FileName);
        }

        public static EngineRegistry Default() => new(LocalAppDir.Default());

        public string FilePath { get; }

        /// <summary>登録された場所(登録順)。ファイルが無ければ空。</summary>
        public IReadOnlyList<string> ReadPaths()
        {
            if (!File.Exists(FilePath))
            {
                return Array.Empty<string>();
            }
            return Parse(File.ReadAllText(FilePath));
        }

        /// <summary>登録済みのエンジンを、各場所の Engine.json と合わせて返す(読めないものも Problem 付きで返す)。</summary>
        public IReadOnlyList<RegisteredEngine> ReadEngines()
        {
            var result = new List<RegisteredEngine>();
            foreach (string path in ReadPaths())
            {
                try
                {
                    result.Add(new RegisteredEngine(path, EngineDescriptor.Load(path), null));
                }
                catch (EngineSelectionException ex)
                {
                    result.Add(new RegisteredEngine(path, null, ex.Message));
                }
            }
            return result;
        }

        /// <summary>登録する(同じ場所が既にあれば何もしない)。登録先に Engine.json が無ければ投げる。戻り値 = 新しく足したか。</summary>
        public bool Register(string engineRoot)
        {
            EngineDescriptor.Load(engineRoot); // 中身を確かめてから登録する(壊れた場所を登録しない)
            string normalized = PathUtil.Normalize(engineRoot);
            bool added = false;
            Update(paths =>
            {
                if (paths.Any(p => PathUtil.SamePath(p, normalized)))
                {
                    return paths;
                }
                added = true;
                return paths.Append(normalized).ToList();
            });
            return added;
        }

        /// <summary>登録を外す。戻り値 = 外したか。</summary>
        public bool Unregister(string engineRoot)
        {
            bool removed = false;
            Update(paths =>
            {
                List<string> kept = paths.Where(p => !PathUtil.SamePath(p, engineRoot)).ToList();
                removed = kept.Count != paths.Count;
                return removed ? kept : paths;
            });
            return removed;
        }

        // ロックを取り、最新を読み直して変更し、一時ファイル経由で置き換える(同時に走る Setup の登録を消さない)。
        private void Update(Func<IReadOnlyList<string>, IReadOnlyList<string>> change)
        {
            Directory.CreateDirectory(System.IO.Path.GetDirectoryName(FilePath)!);
            using FileStream lockFile = AcquireLock();
            IReadOnlyList<string> current = File.Exists(FilePath) ? Parse(File.ReadAllText(FilePath)) : Array.Empty<string>();
            IReadOnlyList<string> next = change(current);
            if (ReferenceEquals(next, current))
            {
                return;
            }
            var root = new JsonObject
            {
                ["fileVersion"] = CurrentFileVersion,
                ["engines"] = new JsonArray(next.Select(p => (JsonNode)new JsonObject { ["path"] = p }).ToArray()),
            };
            PathUtil.WriteAllTextAtomic(FilePath, root.ToJsonString(new JsonSerializerOptions { WriteIndented = true }));
        }

        private FileStream AcquireLock()
        {
            string lockPath = FilePath + ".lock";
            DateTime deadline = DateTime.UtcNow + LockTimeout;
            while (true)
            {
                try
                {
                    return new FileStream(lockPath, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1,
                        FileOptions.DeleteOnClose);
                }
                catch (IOException) when (DateTime.UtcNow < deadline)
                {
                    Thread.Sleep(50);
                }
                catch (IOException ex)
                {
                    throw new EngineSelectionException($"{FilePath} のロックが {LockTimeout.TotalSeconds} 秒取れません: {lockPath}", ex);
                }
            }
        }

        private IReadOnlyList<string> Parse(string text)
        {
            try
            {
                using JsonDocument doc = JsonDocument.Parse(text,
                    new JsonDocumentOptions { CommentHandling = JsonCommentHandling.Skip, AllowTrailingCommas = true });
                JsonElement json = doc.RootElement;
                int fileVersion = json.TryGetProperty("fileVersion", out JsonElement fv) ? fv.GetInt32() : 0;
                if (fileVersion > CurrentFileVersion)
                {
                    throw new EngineSelectionException(
                        $"{FilePath} は新しい形式(fileVersion {fileVersion})です。ZenVersionSelector を更新してください。");
                }
                if (!json.TryGetProperty("engines", out JsonElement engines) || engines.ValueKind != JsonValueKind.Array)
                {
                    return Array.Empty<string>();
                }
                return engines.EnumerateArray()
                    .Select(e => e.TryGetProperty("path", out JsonElement p) ? p.GetString() : null)
                    .Where(p => !string.IsNullOrWhiteSpace(p))
                    .Select(p => p!)
                    .ToArray();
            }
            catch (Exception ex) when (ex is JsonException or InvalidOperationException or FormatException)
            {
                throw new EngineSelectionException($"{FilePath} を読めません: {ex.Message}", ex);
            }
        }
    }
}
