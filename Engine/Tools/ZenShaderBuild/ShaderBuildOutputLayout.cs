namespace ZenShaderBuild;

internal sealed class ShaderBuildOutputLayout
{
    public required string HeaderDir { get; init; }
    public required string RuntimeDir { get; init; }
    public required string IntermediateDir { get; init; }
    public required string LegacyTargetDir { get; init; }

    public static ShaderBuildOutputLayout Create(string generatedDir, string targetName)
    {
        string targetSegment = ShaderBuildTargetNaming.ToPathSegment(targetName);
        string root = Path.GetFullPath(generatedDir);
        return new ShaderBuildOutputLayout
        {
            HeaderDir = Path.Combine(root, "include", "targets", targetSegment),
            RuntimeDir = Path.Combine(root, "runtime", "targets", targetSegment),
            IntermediateDir = Path.Combine(root, "obj", "targets", targetSegment),
            LegacyTargetDir = Path.Combine(root, "targets", targetSegment),
        };
    }
}
