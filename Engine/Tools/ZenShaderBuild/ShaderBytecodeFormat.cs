namespace ZenShaderBuild;

internal static class ShaderBytecodeFormat
{
    public static string Normalize(string format)
    {
        string lower = format.ToLowerInvariant();
        return lower switch
        {
            "dxil" or "spirv" or "hlsl" => lower,
            _ => throw new ArgumentException($"Unknown shader bytecode format: {format}"),
        };
    }

    public static string GetExtension(string format)
    {
        return format switch
        {
            "dxil" => ".dxil",
            "spirv" => ".spv",
            "hlsl" => ".hlsl",
            _ => ".bin",
        };
    }
}
