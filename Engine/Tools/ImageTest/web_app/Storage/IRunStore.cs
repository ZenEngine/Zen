namespace ImageTest.WebApp.Storage;

public interface IRunStore
{
    Task<StoredRun> UpsertRunAsync(StoredRun run, CancellationToken cancellationToken = default);
    Task<StoredRun?> GetRunAsync(string runId, CancellationToken cancellationToken = default);
    Task<IReadOnlyList<StoredRun>> ListRunsAsync(int maxCount, CancellationToken cancellationToken = default);
    Task<StoredRun?> UpdateStatusAsync(string runId, string status, CancellationToken cancellationToken = default);
    Task SaveImageAsync(string runId, string testName, string fileName, Stream source, CancellationToken cancellationToken = default);
    string GetImagePath(string runId, string testName, string fileName);
}
