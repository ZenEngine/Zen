namespace ZenShaderBuild;

internal sealed class ShaderDeps
{
    public string JobKey { get; set; } = "";
    public string Source { get; set; } = "";
    public string Compiler { get; set; } = "";
    public string EntryPoint { get; set; } = "";
    public string Profile { get; set; } = "";
    public string Format { get; set; } = "";
    public string Target { get; set; } = "";
    public string Namespace { get; set; } = "";
    public string TargetNamespace { get; set; } = "";
    public List<string> Defines { get; set; } = [];
    public List<string> Dependencies { get; set; } = [];
}

internal sealed class BuildResultIndex
{
    public string Target { get; set; } = "";
    public List<BuildArtifact> Artifacts { get; set; } = [];
}

internal sealed class BuildArtifact
{
    public string Id { get; set; } = "";
    public string Source { get; set; } = "";
    public string Kind { get; set; } = "shader";
    public string EntryPoint { get; set; } = "";
    public string Target { get; set; } = "";
    public string Namespace { get; set; } = "";
    public string TargetNamespace { get; set; } = "";
    public string JobKey { get; set; } = "";
    public string Header { get; set; } = "";
    public string Reflection { get; set; } = "";
    public string Bytecode { get; set; } = "";
    public string ShaderBinary { get; set; } = "";
    public string Deps { get; set; } = "";

    public static BuildArtifact FromJob(ShaderBuildJob job, string jobKey)
    {
        return new BuildArtifact
        {
            Id = job.Id,
            Source = job.InputPath,
            EntryPoint = job.EntryPoint,
            Target = job.TargetName,
            Namespace = job.NamespaceName,
            TargetNamespace = job.TargetNamespaceName,
            JobKey = jobKey,
            Header = job.HeaderOutputPath,
            Reflection = job.ReflectionOutputPath,
            Bytecode = job.BytecodeOutputPath,
            ShaderBinary = job.ShaderBinaryOutputPath,
            Deps = job.DepsOutputPath,
        };
    }
}
