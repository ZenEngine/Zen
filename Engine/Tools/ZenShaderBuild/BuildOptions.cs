namespace ZenShaderBuild;

internal sealed class BuildOptions
{
    public string ManifestPath { get; set; } = "";
    public string SourceRootPath { get; set; } = "";
    public string GeneratedDir { get; set; } = "";
    public string TargetName { get; set; } = "";
    public string StampPath { get; set; } = "";
    public string CompilerPath { get; set; } = "";
}
