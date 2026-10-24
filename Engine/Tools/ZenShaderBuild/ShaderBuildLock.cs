using System.Text;

namespace ZenShaderBuild;

internal sealed class ShaderBuildLock : IDisposable
{
    private readonly FileStream _stream;

    private ShaderBuildLock(string path, FileStream stream)
    {
        Path = path;
        _stream = stream;
    }

    public string Path { get; }

    public static ShaderBuildLock Acquire(string generatedDir, string targetName)
    {
        string lockDir = System.IO.Path.Combine(System.IO.Path.GetFullPath(generatedDir), ".locks");
        Directory.CreateDirectory(lockDir);

        string lockPath = System.IO.Path.Combine(
            lockDir,
            ShaderBuildTargetNaming.ToPathSegment(targetName) + ".lock");

        bool reportedWait = false;
        for (;;)
        {
            try
            {
                FileStream stream = new(
                    lockPath,
                    FileMode.OpenOrCreate,
                    FileAccess.ReadWrite,
                    FileShare.None);
                WriteOwnerMetadata(stream);
                return new ShaderBuildLock(lockPath, stream);
            }
            catch (IOException)
            {
                ReportWaitOnce(lockPath, ref reportedWait);
                Thread.Sleep(100);
            }
            catch (UnauthorizedAccessException)
            {
                ReportWaitOnce(lockPath, ref reportedWait);
                Thread.Sleep(100);
            }
        }
    }

    public void Dispose()
    {
        _stream.Dispose();
    }

    private static void WriteOwnerMetadata(FileStream stream)
    {
        stream.SetLength(0);
        using StreamWriter writer = new(stream, new UTF8Encoding(false), leaveOpen: true);
        writer.WriteLine($"pid={Environment.ProcessId}");
        writer.WriteLine($"startedUtc={DateTimeOffset.UtcNow:O}");
        writer.Flush();
        stream.Flush(flushToDisk: true);
    }

    private static void ReportWaitOnce(string lockPath, ref bool reportedWait)
    {
        if (reportedWait)
        {
            return;
        }

        Console.WriteLine($"[lock] Waiting for shader build lock: {lockPath}");
        reportedWait = true;
    }
}
