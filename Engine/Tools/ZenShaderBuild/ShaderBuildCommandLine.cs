using System.CommandLine;

namespace ZenShaderBuild;

internal static class ShaderBuildCommandLine
{
    public static RootCommand CreateRootCommand()
    {
        Option<string> buildManifestOption = CreateManifestOption();
        Option<string> buildSourceRootOption = CreateSourceRootOption();
        Option<string> buildGeneratedDirOption = CreateGeneratedDirOption();
        Option<string> buildTargetOption = CreateTargetOption();
        Option<string> buildStampOption = CreateStampOption();
        Option<string> compilerOption = new("--compiler")
        {
            Description = "Optional Zen-ShaderCompiler path override.",
        };

        Command buildCommand = new("build", "Build shader artifacts from a manifest with incremental job caching.");
        buildCommand.Options.Add(buildManifestOption);
        buildCommand.Options.Add(buildSourceRootOption);
        buildCommand.Options.Add(buildGeneratedDirOption);
        buildCommand.Options.Add(buildTargetOption);
        buildCommand.Options.Add(buildStampOption);
        buildCommand.Options.Add(compilerOption);
        buildCommand.SetAction(parseResult =>
        {
            BuildOptions opts = new()
            {
                ManifestPath = parseResult.GetValue(buildManifestOption) ?? "",
                SourceRootPath = parseResult.GetValue(buildSourceRootOption) ?? "",
                GeneratedDir = parseResult.GetValue(buildGeneratedDirOption) ?? "",
                TargetName = parseResult.GetValue(buildTargetOption) ?? "",
                StampPath = parseResult.GetValue(buildStampOption) ?? "",
                CompilerPath = parseResult.GetValue(compilerOption) ?? "",
            };
            return ShaderBuildDriver.Build(opts);
        });

        Option<string> cleanManifestOption = CreateManifestOption();
        Option<string> cleanGeneratedDirOption = CreateGeneratedDirOption();
        Option<string> cleanTargetOption = CreateTargetOption();
        Option<string> cleanStampOption = CreateStampOption();

        Command cleanCommand = new("clean", "Remove generated shader artifacts for a manifest target.");
        cleanCommand.Options.Add(cleanManifestOption);
        cleanCommand.Options.Add(cleanGeneratedDirOption);
        cleanCommand.Options.Add(cleanTargetOption);
        cleanCommand.Options.Add(cleanStampOption);
        cleanCommand.SetAction(parseResult =>
        {
            CleanOptions opts = new()
            {
                ManifestPath = parseResult.GetValue(cleanManifestOption) ?? "",
                GeneratedDir = parseResult.GetValue(cleanGeneratedDirOption) ?? "",
                TargetName = parseResult.GetValue(cleanTargetOption) ?? "",
                StampPath = parseResult.GetValue(cleanStampOption) ?? "",
            };
            return ShaderBuildDriver.Clean(opts);
        });

        Option<string> listManifestOption = CreateManifestOption();
        Option<string> listSourceRootOption = CreateSourceRootOption();
        Option<string> listTargetOption = CreateTargetOption();

        Command listShadersCommand = new("list-shaders", "List convention-discovered shader entry points.");
        listShadersCommand.Options.Add(listManifestOption);
        listShadersCommand.Options.Add(listSourceRootOption);
        listShadersCommand.Options.Add(listTargetOption);
        listShadersCommand.SetAction(parseResult =>
        {
            ListShadersOptions opts = new()
            {
                ManifestPath = parseResult.GetValue(listManifestOption) ?? "",
                SourceRootPath = parseResult.GetValue(listSourceRootOption) ?? "",
                TargetName = parseResult.GetValue(listTargetOption) ?? "",
            };
            return ShaderBuildDriver.ListShaders(opts);
        });

        RootCommand rootCommand = new("Zen shader build driver. Owns build graph, cache, incremental checks, and job scheduling.");
        rootCommand.Subcommands.Add(buildCommand);
        rootCommand.Subcommands.Add(cleanCommand);
        rootCommand.Subcommands.Add(listShadersCommand);
        return rootCommand;
    }

    private static Option<string> CreateManifestOption()
    {
        return new Option<string>("--manifest")
        {
            Description = "Shader TOML manifest path.",
            Required = true,
        };
    }

    private static Option<string> CreateGeneratedDirOption()
    {
        return new Option<string>("--generated-dir")
        {
            Description = "Generated shader artifact directory.",
            Required = true,
        };
    }

    private static Option<string> CreateSourceRootOption()
    {
        return new Option<string>("--source-root")
        {
            Description = "Root directory used to resolve manifest paths.",
        };
    }

    private static Option<string> CreateTargetOption()
    {
        return new Option<string>("--target")
        {
            Description = "Shader build target name. Uses [build].defaultTarget when omitted.",
        };
    }

    private static Option<string> CreateStampOption()
    {
        return new Option<string>("--stamp")
        {
            Description = "Optional build stamp output for build systems.",
        };
    }
}
