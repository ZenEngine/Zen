namespace ZenShaderBuild;

internal sealed class ShaderManifest
{
    public string SourceDir { get; set; } = "";
    public string CppNamespace { get; set; } = "";
    public string DefaultTarget { get; set; } = "";
    public ShaderTarget Target { get; set; } = new();
}

internal sealed class ShaderTarget
{
    public string Name { get; set; } = "";
    public string Profile { get; set; } = "";
    public string Format { get; set; } = "";
    public bool SupportsFloat16 { get; set; }
    public List<string> Defines { get; } = [];
}
