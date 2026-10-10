namespace ZenShaderBuild;

internal sealed class ShaderBuildJob
{
    public required string Id { get; init; }
    public required string InputPath { get; init; }
    public required string HeaderOutputPath { get; init; }
    public required string ReflectionOutputPath { get; init; }
    public required string BytecodeOutputPath { get; init; }
    public required string ShaderBinaryOutputPath { get; init; }
    public required string DepsOutputPath { get; init; }
    public required string EntryPoint { get; init; }
    public required string PackageName { get; init; } // .shaderpkg のグルーピング名(相対パスのドット結合)
    public required string NamespaceName { get; init; }
    public required string Profile { get; init; }
    public required string Format { get; init; }
    public required string TargetName { get; init; }
    public required string TargetNamespaceName { get; init; }
    public required IReadOnlyList<string> Defines { get; init; }
    public required string Optimization { get; init; } // "O0".."O3"(--optimization。キャッシュの鍵に含める)

    public static ShaderBuildJob Create(
        ShaderSource shader,
        ShaderBuildOutputLayout outputLayout,
        string commonNamespaceName,
        ShaderTarget target)
    {
        string normalizedFormat = ShaderBytecodeFormat.Normalize(target.Format);
        string targetNamespaceName = $"{commonNamespaceName}::targets::{ShaderBuildTargetNaming.ToCppIdentifier(target.Name)}";
        string id = string.Join(
            "|",
            Path.GetFullPath(shader.InputPath).ToUpperInvariant(),
            shader.EntryPoint,
            shader.OutputName,
            commonNamespaceName,
            targetNamespaceName,
            target.Profile,
            normalizedFormat,
            target.Name,
            string.Join(",", target.Defines),
            shader.Optimization);

        return new ShaderBuildJob
        {
            Id = id,
            InputPath = Path.GetFullPath(shader.InputPath),
            HeaderOutputPath = Path.GetFullPath(Path.Combine(outputLayout.HeaderDir, shader.HeaderName + ".g.h")), // ソースと同じフォルダ階層
            ReflectionOutputPath = Path.Combine(outputLayout.IntermediateDir, shader.OutputName + ".shader.json"),
            BytecodeOutputPath = Path.Combine(outputLayout.IntermediateDir, shader.OutputName + ShaderBytecodeFormat.GetExtension(normalizedFormat)),
            ShaderBinaryOutputPath = Path.Combine(outputLayout.RuntimeDir, shader.OutputName + ".shaderbin"),
            DepsOutputPath = Path.Combine(outputLayout.IntermediateDir, shader.OutputName + ".deps.json"),
            EntryPoint = shader.EntryPoint,
            PackageName = shader.PackageName,
            NamespaceName = commonNamespaceName,
            Profile = target.Profile,
            Format = normalizedFormat,
            TargetName = target.Name,
            TargetNamespaceName = targetNamespaceName,
            Defines = target.Defines.ToArray(),
            Optimization = shader.Optimization,
        };
    }

    public bool OutputsExist()
    {
        return File.Exists(HeaderOutputPath)
            && File.Exists(ReflectionOutputPath)
            && File.Exists(BytecodeOutputPath)
            && File.Exists(ShaderBinaryOutputPath);
    }

    /// <summary>
    /// コンパイル前に、このジョブの出力を消す。コンパイラは Header → Reflection → Bytecode → ShaderBinary の順に書くので、
    /// 途中で失敗・中断すると新旧の出力が混ざる。消しておけば失敗後は「出力が無い」= 次のビルドで必ず作り直す
    /// (入力を戻してジョブ鍵が前回の成功と一致しても、混ざった出力を [skip] しない)。
    /// </summary>
    public void DeleteOutputs()
    {
        foreach (string path in new[] { HeaderOutputPath, ReflectionOutputPath, BytecodeOutputPath, ShaderBinaryOutputPath })
        {
            if (File.Exists(path))
            {
                File.Delete(path);
            }
        }
    }

    public IReadOnlyList<string> ToCompilerArguments()
    {
        List<string> args =
        [
            "--input", InputPath,
            "--out-header", HeaderOutputPath,
            "--out-reflection", ReflectionOutputPath,
            "--out-bytecode", BytecodeOutputPath,
            "--out-shaderbin", ShaderBinaryOutputPath,
            "--entry", EntryPoint,
            "--namespace", TargetNamespaceName,
            "--profile", Profile,
            "--format", Format,
            "--optimization", Optimization,
        ];
        foreach (string define in Defines)
        {
            args.Add("--define");
            args.Add(define);
        }
        return args;
    }
}
