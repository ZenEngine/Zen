namespace ZenShaderBuild;

internal static class ShaderBuildDefaults
{
    public const string DriverVersion = "1";
    public const string Namespace = "zen::generated";
    public const string Profile = "sm_6_6";
    public const string Format = "dxil";

    /// <summary>
    /// 最適化レベルの既定(Zen-ShaderCompiler の kDefaultShaderOptimization と同じ)。エントリごとの上書きは
    /// ソースの指示行 <c>// zen-shader-optimization: O1 &lt;理由&gt;</c>(ShaderSourceDiscovery)。
    /// </summary>
    public const string Optimization = "O3";
}
