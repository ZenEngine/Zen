namespace ZenShaderBuild;

internal sealed class ShaderSource
{
    public required string InputPath { get; init; }
    public required string EntryPoint { get; init; }
    public required string OutputName { get; init; }
    public required string PackageName { get; init; }
}