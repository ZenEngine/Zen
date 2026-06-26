using System.Text;
using System.Text.Json;

namespace ZenShaderBuild;

internal static class JsonFile
{
    public static void Write<T>(string path, T value)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path) ?? ".");
        JsonSerializerOptions options = new() { WriteIndented = true };
        File.WriteAllText(path, JsonSerializer.Serialize(value, options), Encoding.UTF8);
    }
}
