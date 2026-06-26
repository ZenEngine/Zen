using System.CommandLine;

namespace ZenShaderBuild;

internal static class Program
{
    public static int Main(string[] args)
    {
        List<string> expandedArgs;
        try
        {
            expandedArgs = ResponseFileExpander.Expand(args);
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"[error] {ex.Message}");
            return 1;
        }

        RootCommand rootCommand = ShaderBuildCommandLine.CreateRootCommand();
        return rootCommand.Parse(expandedArgs).Invoke();
    }
}
