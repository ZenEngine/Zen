using System;

namespace ZenEditor.Effect.Compile
{
    public enum EffectDiagnosticSeverity : byte
    {
        Error = 0,
        Warning = 1,
        Info = 2,
    }

    /// <summary>
    /// コンパイル診断。<see cref="File"/> / <see cref="Line"/> はモジュールファイルの位置(生成ソースではない)、
    /// <see cref="Part"/> / <see cref="ModuleInstance"/> はスタック上の位置(参照先の中の診断なら参照先の Part / 行)。
    /// <see cref="Reference"/> は参照(EffectSystem.md §1-1)から出た診断のときの参照の Id。<see cref="Hint"/> は直し方(AI と人間の両方向け)。
    /// </summary>
    public sealed record EffectDiagnostic(
        EffectDiagnosticSeverity Severity,
        string Message,
        string? Code = null,
        string? File = null,
        int Line = 0,
        int Column = 0,
        Guid? Part = null,
        Guid? ModuleInstance = null,
        string? Hint = null,
        Guid? Reference = null)
    {
        public static EffectDiagnostic Error(
            string message, string? file = null, int line = 0, Guid? part = null, Guid? module = null, string? hint = null) =>
            new(EffectDiagnosticSeverity.Error, message, File: file, Line: line, Part: part, ModuleInstance: module, Hint: hint);

        public static EffectDiagnostic Warning(
            string message, string? file = null, int line = 0, Guid? part = null, Guid? module = null, string? hint = null) =>
            new(EffectDiagnosticSeverity.Warning, message, File: file, Line: line, Part: part, ModuleInstance: module, Hint: hint);

        /// <summary>重大度を除いた 1 行(CLI が error: / warning: を自分で付ける経路用)。</summary>
        public string Describe()
        {
            string where = File != null ? $"{File}({Line},{Column}): " : string.Empty;
            string code = Code != null ? $"{Code}: " : string.Empty;
            string hint = Hint != null ? $" [hint] {Hint}" : string.Empty;
            return $"{where}{code}{Message}{hint}";
        }

        public override string ToString()
        {
            string where = File != null ? $"{File}({Line},{Column}): " : string.Empty;
            string code = Code != null ? $" {Code}" : string.Empty;
            string hint = Hint != null ? $" [hint] {Hint}" : string.Empty;
            return $"{where}{Severity.ToString().ToLowerInvariant()}{code}: {Message}{hint}";
        }
    }
}
