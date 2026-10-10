using System.Text.Json;

namespace ZenShaderBuild;

internal sealed class BuildCache
{
    private readonly string _path;
    private readonly Dictionary<string, CacheEntry> _entries;

    private BuildCache(string path, Dictionary<string, CacheEntry> entries)
    {
        _path = path;
        _entries = entries;
    }

    public static BuildCache Load(string path)
    {
        if (!File.Exists(path))
        {
            return new BuildCache(path, CreateEntries());
        }

        try
        {
            Dictionary<string, CacheEntry>? entries = JsonSerializer.Deserialize<Dictionary<string, CacheEntry>>(File.ReadAllText(path));
            return new BuildCache(
                path,
                entries is null
                    ? CreateEntries()
                    : new Dictionary<string, CacheEntry>(entries, StringComparer.OrdinalIgnoreCase));
        }
        catch
        {
            return new BuildCache(path, CreateEntries());
        }
    }

    public CacheEntry? TryGet(string id)
    {
        return _entries.TryGetValue(id, out CacheEntry? entry) ? entry : null;
    }

    public void Set(string id, CacheEntry entry)
    {
        _entries[id] = entry;
    }

    public void Remove(string id)
    {
        _entries.Remove(id);
    }

    public int RemoveExcept(IReadOnlySet<string> idsToKeep)
    {
        List<string> staleIds = _entries.Keys
            .Where(id => !idsToKeep.Contains(id))
            .ToList();
        foreach (string id in staleIds)
        {
            _entries.Remove(id);
        }
        return staleIds.Count;
    }

    public void Save()
    {
        JsonFile.Write(_path, _entries);
    }

    private static Dictionary<string, CacheEntry> CreateEntries()
    {
        return new Dictionary<string, CacheEntry>(StringComparer.OrdinalIgnoreCase);
    }
}

internal sealed class CacheEntry
{
    public string JobKey { get; set; } = "";
    public string Header { get; set; } = "";
    public string Reflection { get; set; } = "";
    public string Bytecode { get; set; } = "";
    public string ShaderBinary { get; set; } = "";
}
