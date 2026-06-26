using System.Text;
using System.Text.RegularExpressions;

namespace ZenShaderBuild;

internal static partial class ShaderManifestReader
{
    public static ShaderManifest Read(string path, string requestedTargetName)
    {
        Dictionary<string, string> project = new(StringComparer.Ordinal);
        Dictionary<string, string> generated = new(StringComparer.Ordinal);
        Dictionary<string, string> build = new(StringComparer.Ordinal);
        Dictionary<string, Dictionary<string, string>> targets = new(StringComparer.OrdinalIgnoreCase);

        string section = "";
        string[] lines = File.ReadAllLines(path, Encoding.UTF8);
        for (int i = 0; i < lines.Length; ++i)
        {
            string line = StripTomlComment(lines[i]).Trim();
            if (line.Length == 0)
            {
                continue;
            }

            if (line.StartsWith('[') && line.EndsWith(']'))
            {
                section = line[1..^1].Trim();
                continue;
            }

            int equals = line.IndexOf('=');
            if (equals < 0)
            {
                continue;
            }

            string key = line[..equals].Trim();
            string value = line[(equals + 1)..].Trim();
            if (value.StartsWith('['))
            {
                while (!value.Contains(']') && i + 1 < lines.Length)
                {
                    value += "\n" + StripTomlComment(lines[++i]);
                }
            }

            Dictionary<string, string>? destination = section switch
            {
                "project" => project,
                "generated" => generated,
                "build" => build,
                _ when section.StartsWith("target.", StringComparison.Ordinal) => GetTargetTable(targets, section["target.".Length..]),
                _ => null,
            };
            if (destination is not null)
            {
                destination[key] = value.Trim();
            }
        }

        ShaderManifest manifest = new();
        if (project.TryGetValue("sourceDir", out string? sourceDir))
        {
            manifest.SourceDir = ParseString(sourceDir);
        }

        manifest.CppNamespace = ReadString(generated, "cppNamespace")
            ?? ReadString(project, "namespace")
            ?? ShaderBuildDefaults.Namespace;

        manifest.DefaultTarget = ReadString(build, "defaultTarget") ?? "";

        string targetName = requestedTargetName;
        if (string.IsNullOrWhiteSpace(targetName))
        {
            targetName = manifest.DefaultTarget;
        }
        if (string.IsNullOrWhiteSpace(targetName) && targets.Count == 1)
        {
            targetName = targets.Keys.Single();
        }
        if (string.IsNullOrWhiteSpace(targetName))
        {
            targetName = "default";
        }

        Dictionary<string, string>? targetTable = null;
        if (targets.Count > 0 && !targets.TryGetValue(targetName, out targetTable))
        {
            throw new InvalidOperationException($"Target '{targetName}' is not defined in the shader manifest.");
        }

        ShaderTarget target = new()
        {
            Name = targetName,
            Profile = ReadString(targetTable, "shaderProfile")
                ?? ReadString(targetTable, "profile")
                ?? ReadString(build, "shaderProfile")
                ?? ReadString(build, "profile")
                ?? ShaderBuildDefaults.Profile,
            Format = ShaderBytecodeFormat.Normalize(
                ReadString(targetTable, "bytecodeFormat")
                ?? ReadString(targetTable, "format")
                ?? ReadString(build, "bytecodeFormat")
                ?? ReadString(build, "format")
                ?? ShaderBuildDefaults.Format),
            SupportsFloat16 = ReadBool(targetTable, "supportsFloat16") ?? false,
        };

        foreach (string define in ReadStringArray(targetTable, "defines"))
        {
            target.Defines.Add(define);
        }
        target.Defines.Add(target.SupportsFloat16 ? "ZEN_GPU_FLOAT16=1" : "ZEN_GPU_FLOAT16=0");

        manifest.Target = target;
        return manifest;
    }

    private static Dictionary<string, string> GetTargetTable(
        Dictionary<string, Dictionary<string, string>> targets,
        string targetName)
    {
        if (!targets.TryGetValue(targetName, out Dictionary<string, string>? table))
        {
            table = new Dictionary<string, string>(StringComparer.Ordinal);
            targets.Add(targetName, table);
        }
        return table;
    }

    private static string? ReadString(Dictionary<string, string>? table, string key)
    {
        return table is not null && table.TryGetValue(key, out string? value)
            ? ParseString(value)
            : null;
    }

    private static bool? ReadBool(Dictionary<string, string>? table, string key)
    {
        string? value = ReadString(table, key);
        if (value is null)
        {
            return null;
        }
        return bool.TryParse(value, out bool result)
            ? result
            : throw new InvalidOperationException($"Expected boolean value for '{key}', got '{value}'.");
    }

    private static IEnumerable<string> ReadStringArray(Dictionary<string, string>? table, string key)
    {
        if (table is null || !table.TryGetValue(key, out string? value))
        {
            yield break;
        }

        foreach (Match match in QuotedStringRegex().Matches(value).Cast<Match>())
        {
            yield return match.Groups[1].Value;
        }
    }

    private static string StripTomlComment(string line)
    {
        bool inQuote = false;
        for (int i = 0; i < line.Length; ++i)
        {
            if (line[i] == '"')
            {
                inQuote = !inQuote;
            }
            if (!inQuote && line[i] == '#')
            {
                return line[..i];
            }
        }
        return line;
    }

    private static string ParseString(string value)
    {
        value = value.Trim().TrimEnd(',');
        if (value.Length >= 2 && value[0] == '"' && value[^1] == '"')
        {
            return value[1..^1];
        }
        return value;
    }

    [GeneratedRegex("\"([^\"]+)\"")]
    private static partial Regex QuotedStringRegex();
}
