using System.Security.Cryptography;
using System.Text;

namespace ZenShaderBuild;

internal static class ShaderBuildHash
{
    public static string ComputeJobKey(
        ShaderBuildJob job,
        IReadOnlyList<string> dependencies,
        string compilerFingerprint)
    {
        StringBuilder text = new();
        text.AppendLine($"driver={ShaderBuildDefaults.DriverVersion}");
        text.AppendLine($"compiler={compilerFingerprint}");
        text.AppendLine($"input={Path.GetFullPath(job.InputPath)}");
        text.AppendLine($"entry={job.EntryPoint}");
        text.AppendLine($"namespace={job.NamespaceName}");
        text.AppendLine($"targetNamespace={job.TargetNamespaceName}");
        text.AppendLine($"profile={job.Profile}");
        text.AppendLine($"format={job.Format}");
        text.AppendLine($"target={job.TargetName}");
        text.AppendLine($"optimization={job.Optimization}");
        foreach (string define in job.Defines.OrderBy(static value => value, StringComparer.Ordinal))
        {
            text.AppendLine($"define={define}");
        }
        foreach (string dependency in dependencies.OrderBy(static path => path, StringComparer.OrdinalIgnoreCase))
        {
            text.AppendLine($"dep={Path.GetFullPath(dependency)}");
            text.AppendLine($"hash={FileContentHash(dependency)}");
        }
        return HashText(text.ToString());
    }

    public static string FileFingerprint(string path)
    {
        FileInfo info = new(path);
        return $"{Path.GetFileName(path)}:{info.Length}:{info.LastWriteTimeUtc.Ticks}";
    }

    private static string FileContentHash(string path)
    {
        using FileStream stream = File.OpenRead(path);
        byte[] hash = SHA256.HashData(stream);
        return Convert.ToHexString(hash).ToLowerInvariant();
    }

    private static string HashText(string text)
    {
        byte[] hash = SHA256.HashData(Encoding.UTF8.GetBytes(text));
        return Convert.ToHexString(hash).ToLowerInvariant();
    }
}
