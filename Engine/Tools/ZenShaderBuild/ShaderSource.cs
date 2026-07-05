namespace ZenShaderBuild;

internal sealed class ShaderSource
{
    public required string InputPath { get; init; }
    public required string EntryPoint { get; init; }
    public required string OutputName { get; init; }
    public required string PackageName { get; init; }

    /// <summary>生成ヘッダの相対ステム(フォルダ階層を '/' で保持。例: "Passes/Grid.PsGrid")。</summary>
    public required string HeaderName { get; init; }
}