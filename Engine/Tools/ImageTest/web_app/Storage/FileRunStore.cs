using System.Text.Json;
using ImageTest.WebApp.Configuration;
using Microsoft.Extensions.Options;

namespace ImageTest.WebApp.Storage;

public sealed class FileRunStore : IRunStore
{
    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
    };

    private readonly SemaphoreSlim _lock = new(1, 1);
    private readonly string _rootDirectory;
    private readonly string _runFileName;

    public FileRunStore(IOptions<StorageOptions> options, IWebHostEnvironment env)
    {
        var storageOptions = options.Value;
        _runFileName = string.IsNullOrWhiteSpace(storageOptions.RunMetadataFileName)
            ? "run.json"
            : storageOptions.RunMetadataFileName;

        _rootDirectory = ResolveRootDirectory(storageOptions, env.ContentRootPath);
        Directory.CreateDirectory(_rootDirectory);
    }

    public async Task<StoredRun> UpsertRunAsync(StoredRun run, CancellationToken cancellationToken = default)
    {
        var normalizedRun = NormalizeRun(run);
        await _lock.WaitAsync(cancellationToken);
        try
        {
            var existing = await LoadRunCoreAsync(normalizedRun.RunId, cancellationToken);
            if (existing is not null)
            {
                normalizedRun.CreatedAt = existing.CreatedAt;
            }

            var runFilePath = GetRunFilePath(normalizedRun.RunId);
            Directory.CreateDirectory(Path.GetDirectoryName(runFilePath)!);
            var json = JsonSerializer.Serialize(normalizedRun, JsonOptions);
            await File.WriteAllTextAsync(runFilePath, json, cancellationToken);
            return normalizedRun;
        }
        finally
        {
            _lock.Release();
        }
    }

    public async Task<StoredRun?> GetRunAsync(string runId, CancellationToken cancellationToken = default)
    {
        await _lock.WaitAsync(cancellationToken);
        try
        {
            return await LoadRunCoreAsync(runId, cancellationToken);
        }
        finally
        {
            _lock.Release();
        }
    }

    public async Task<IReadOnlyList<StoredRun>> ListRunsAsync(int maxCount, CancellationToken cancellationToken = default)
    {
        var runs = new List<StoredRun>();

        await _lock.WaitAsync(cancellationToken);
        try
        {
            if (!Directory.Exists(_rootDirectory))
            {
                return runs;
            }

            foreach (var runDirectory in Directory.EnumerateDirectories(_rootDirectory))
            {
                cancellationToken.ThrowIfCancellationRequested();
                var runFilePath = Path.Combine(runDirectory, _runFileName);
                if (!File.Exists(runFilePath))
                {
                    continue;
                }

                var json = await File.ReadAllTextAsync(runFilePath, cancellationToken);
                var run = JsonSerializer.Deserialize<StoredRun>(json, JsonOptions);
                if (run is not null)
                {
                    runs.Add(NormalizeRun(run));
                }
            }
        }
        finally
        {
            _lock.Release();
        }

        return runs
            .OrderByDescending(run => run.CreatedAt)
            .Take(maxCount)
            .ToList();
    }

    public async Task<StoredRun?> UpdateStatusAsync(string runId, string status, CancellationToken cancellationToken = default)
    {
        await _lock.WaitAsync(cancellationToken);
        try
        {
            var run = await LoadRunCoreAsync(runId, cancellationToken);
            if (run is null)
            {
                return null;
            }

            run.Status = status;
            var runFilePath = GetRunFilePath(run.RunId);
            var json = JsonSerializer.Serialize(run, JsonOptions);
            await File.WriteAllTextAsync(runFilePath, json, cancellationToken);
            return run;
        }
        finally
        {
            _lock.Release();
        }
    }

    public async Task SaveImageAsync(string runId, string testName, string fileName, Stream source, CancellationToken cancellationToken = default)
    {
        var filePath = GetImagePath(runId, testName, fileName);
        var directory = Path.GetDirectoryName(filePath)!;
        Directory.CreateDirectory(directory);

        await using var fileStream = File.Create(filePath);
        await source.CopyToAsync(fileStream, cancellationToken);
    }

    public string GetImagePath(string runId, string testName, string fileName)
    {
        return Path.Combine(
            GetRunDirectoryPath(runId),
            GetSafeRelativeTestPath(testName),
            SanitizePathSegment(fileName));
    }

    private async Task<StoredRun?> LoadRunCoreAsync(string runId, CancellationToken cancellationToken)
    {
        var runFilePath = GetRunFilePath(runId);
        if (!File.Exists(runFilePath))
        {
            return null;
        }

        var json = await File.ReadAllTextAsync(runFilePath, cancellationToken);
        var run = JsonSerializer.Deserialize<StoredRun>(json, JsonOptions);
        return run is null ? null : NormalizeRun(run);
    }

    private string GetRunDirectoryPath(string runId)
    {
        var safeRunId = SanitizePathSegment(runId);
        return Path.Combine(_rootDirectory, safeRunId);
    }

    private string GetRunFilePath(string runId)
    {
        return Path.Combine(GetRunDirectoryPath(runId), _runFileName);
    }

    private static string ResolveRootDirectory(StorageOptions options, string contentRootPath)
    {
        if (!string.IsNullOrWhiteSpace(options.ResultsRootPath))
        {
            return Path.GetFullPath(options.ResultsRootPath);
        }

        var directoryName = string.IsNullOrWhiteSpace(options.ResultsDirectoryName)
            ? "results"
            : options.ResultsDirectoryName;
        return Path.Combine(contentRootPath, directoryName);
    }

    private static string GetSafeRelativeTestPath(string testName)
    {
        var parts = testName
            .Split(['/', '\\'], StringSplitOptions.RemoveEmptyEntries)
            .Where(part => part is not "." and not "..")
            .Select(SanitizePathSegment)
            .Where(part => !string.IsNullOrWhiteSpace(part))
            .ToArray();

        if (parts.Length == 0)
        {
            return "unknown";
        }

        return Path.Combine(parts);
    }

    private static string SanitizePathSegment(string segment)
    {
        if (string.IsNullOrWhiteSpace(segment))
        {
            return "unknown";
        }

        var invalidChars = Path.GetInvalidFileNameChars();
        var cleaned = new string(segment
            .Select(ch => invalidChars.Contains(ch) ? '_' : ch)
            .ToArray());
        return cleaned.Replace("..", "_").Trim();
    }

    private static StoredRun NormalizeRun(StoredRun run)
    {
        run.RunId = run.RunId ?? string.Empty;
        run.PrNumber = run.PrNumber ?? string.Empty;
        run.CommitSha = run.CommitSha ?? string.Empty;
        run.Branch = run.Branch ?? string.Empty;
        run.Repo = run.Repo ?? string.Empty;
        run.VcsProvider = string.IsNullOrWhiteSpace(run.VcsProvider) ? "github" : run.VcsProvider.ToLowerInvariant();
        run.Status = NormalizeStatus(run.Status);
        run.Results ??= [];
        run.CreatedAt = run.CreatedAt == default ? DateTime.UtcNow : run.CreatedAt;
        return run;
    }

    private static string NormalizeStatus(string? status)
    {
        if (string.IsNullOrWhiteSpace(status))
        {
            return "pending";
        }

        return status.ToLowerInvariant() switch
        {
            "approved" => "approved",
            "rejected" => "rejected",
            _ => "pending",
        };
    }
}
