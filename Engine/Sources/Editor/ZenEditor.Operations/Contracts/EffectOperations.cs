namespace ZenEditor.Operations.Contracts
{
    /// <summary>
    /// <c>zen effect compile &lt;assetPath&gt; [--source-dir &lt;dir&gt;] [--no-shader] [--modules &lt;dir&gt;…]</c> —
    /// Effect 資産を検査する: モジュールの解決・属性の分類とレイアウト・カーネル生成・シェーダの実コンパイルと機械検査
    /// (Docs/Design/EffectSystem.md §2-4 / §5)。診断はモジュールファイルの行とスタック上の位置で返す。
    /// エラーがあっても応答は返す(<c>succeeded = false</c>)。AI と CI は <c>--json</c> で読む。
    /// </summary>
    [Operation("effect.compile", Description = "Check an Effect asset: resolve modules, classify attributes, generate and compile kernels, report diagnostics",
        Target = OperationTarget.Headless, ReadOnly = true, TimeoutSeconds = 300)]
    public sealed record EffectCompileRequest : IOperationRequest<EffectCompileResponse>
    {
        [Argument(Description = "Virtual path of the Effect asset")]
        public string AssetPath { get; init; } = string.Empty;

        [Option("source-dir", Description = "Write the generated Slang (one file per Part) into this directory")]
        public string? SourceDir { get; init; }

        [Option("no-shader", Description = "Skip shader compilation (analysis and code generation only)")]
        public bool NoShader { get; init; }

        [Option("modules", Description = "Additional module directories (besides Engine/Content/Effects/Modules)")]
        public string[]? Modules { get; init; }
    }

    public sealed record EffectAttributeInfo(string Name, string Type, string Class, bool Stored, bool Displayed);

    public sealed record EffectPartSummary(
        string Name,
        int Capacity,
        int StoredBytesPerParticle,
        int ParticleBufferBytes,
        int DisplayBufferBytes,
        int ParamBytes,
        string[] Modules,
        EffectAttributeInfo[] Attributes,
        string[] Kernels,
        string? SourceFile);

    public sealed record EffectDiagnosticInfo(
        string Severity, string Message, string? Code, string? File, int Line, int Column, string? Part, string? Module, string? Hint);

    public sealed record EffectCompileResponse(
        string AssetPath, bool Succeeded, int Errors, int Warnings, EffectPartSummary[] Parts, EffectDiagnosticInfo[] Diagnostics)
        : IHasSummary
    {
        public string Summary =>
            $"{(Succeeded ? "OK" : "FAILED")}: {AssetPath} — {Parts.Length} part(s), {Errors} error(s), {Warnings} warning(s)";
    }
}
