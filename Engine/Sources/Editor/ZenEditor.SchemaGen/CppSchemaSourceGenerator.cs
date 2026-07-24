using System;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Text;

namespace ZenEditor.SchemaGen;

/// <summary>
/// AssetSystemV2 N1: 言語境界の C# 消費側。
/// AdditionalFiles の <c>*.schema.json</c>(ZenHeaderTool 出力・ビルド成果物)を読み、
/// C++ enum のミラーを <c>ZenEditor.Generated.Cpp</c> 名前空間へ生成する。
/// N5 で ProductWriter / product レイアウト生成へ拡張する。
///
/// ビルド順の契約: Tools → Engine(schema.json 出力)→ Editor。
/// schema.json が 1 つも無い場合は ZENSG001(「先に Engine をビルドせよ」)を出す。
/// </summary>
[Generator]
public sealed class CppSchemaSourceGenerator : IIncrementalGenerator
{
    private static readonly DiagnosticDescriptor MissingSchema = new(
        id: "ZENSG001",
        title: "schema.json not found",
        messageFormat: "No *.schema.json AdditionalFiles were found. Build the engine first (ZenHeaderTool emits Intermediate/Generated/Schema/*.schema.json); build order is Tools -> Engine -> Editor.",
        category: "ZenSchema",
        DiagnosticSeverity.Warning,
        isEnabledByDefault: true);

    private static readonly DiagnosticDescriptor InvalidSchema = new(
        id: "ZENSG002",
        title: "schema.json could not be parsed",
        messageFormat: "Failed to parse '{0}': {1}",
        category: "ZenSchema",
        DiagnosticSeverity.Warning,
        isEnabledByDefault: true);

    private static readonly DiagnosticDescriptor DuplicateEnumName = new(
        id: "ZENSG003",
        title: "duplicate C++ enum name across modules",
        messageFormat: "C++ enum '{0}' is declared in multiple modules ({1}); only the first (module-name order) is mirrored",
        category: "ZenSchema",
        DiagnosticSeverity.Warning,
        isEnabledByDefault: true);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        IncrementalValueProvider<ImmutableArray<(string Path, string Text)>> schemas =
            context.AdditionalTextsProvider
                .Where(static file => file.Path.EndsWith(".schema.json", StringComparison.OrdinalIgnoreCase))
                .Select(static (file, cancellation) => (file.Path, Text: file.GetText(cancellation)?.ToString() ?? string.Empty))
                .Collect();

        // ZenSchemaGenInternal=true のプロジェクトは生成型を internal にする(ZenEditor.Ipc 用。
        // 複数プロジェクトが同じ schema から生成しても public 型の重複=CS0433 を起こさない)。
        // ZenSchemaGenMessageInterface=<完全修飾名> のプロジェクトでは、生成 Reader にその
        // インターフェース(CRTP・static abstract)の実装を付ける = 受信側が型パラメータだけで
        // 登録できる(ZenEditor.Ipc の IZenIpcMessage)。空なら素の Reader のみ。
        IncrementalValueProvider<(bool Internal, string MessageInterface)> options =
            context.AnalyzerConfigOptionsProvider.Select(static (provider, _) =>
            {
                bool isInternal = provider.GlobalOptions.TryGetValue(
                        "build_property.ZenSchemaGenInternal", out string? internalValue)
                    && string.Equals(internalValue, "true", StringComparison.OrdinalIgnoreCase);
                provider.GlobalOptions.TryGetValue(
                    "build_property.ZenSchemaGenMessageInterface", out string? messageInterface);
                return (isInternal, messageInterface ?? string.Empty);
            });

        context.RegisterSourceOutput(schemas.Combine(options),
            static (production, input) => Emit(production, input.Left, input.Right.Internal, input.Right.MessageInterface));
    }

    private static void Emit(SourceProductionContext production, ImmutableArray<(string Path, string Text)> files,
        bool internalTypes, string messageInterface)
    {
        string visibility = internalTypes ? "internal" : "public";
        if (files.IsEmpty)
        {
            production.ReportDiagnostic(Diagnostic.Create(MissingSchema, Location.None));
            return;
        }

        var modules = new List<CppSchemaModule>();
        foreach ((string path, string text) in files)
        {
            try
            {
                modules.Add(CppSchemaModule.Parse(text));
            }
            catch (Exception exception) when (exception is FormatException or InvalidCastException or KeyNotFoundException)
            {
                production.ReportDiagnostic(Diagnostic.Create(InvalidSchema, Location.None, path, exception.Message));
            }
        }

        // 決定性: モジュール名順に処理(AdditionalFiles の列挙順に依存しない)。
        modules.Sort(static (a, b) => string.CompareOrdinal(a.Module, b.Module));

        // product blob 共通型(いずれかのモジュールに products があれば 1 回だけ)。
        if (modules.Any(static m => m.Products.Count > 0))
        {
            production.AddSource("ProductCommon.g.cs",
                SourceText.From(ProductWriterEmitter.CommonSourceFor(visibility), Encoding.UTF8));
        }

        // C# 側は名前空間 ZenEditor.Generated.Cpp にフラット展開するため、単純名の衝突を検出する。
        var claimed = new Dictionary<string, string>(StringComparer.Ordinal); // 単純名 → モジュール
        foreach (CppSchemaModule module in modules)
        {
            if (module.Products.Any(p => p.CsWriter))
            {
                try
                {
                    production.AddSource($"{module.Module}.Products.g.cs",
                        SourceText.From(ProductWriterEmitter.Generate(module, visibility), Encoding.UTF8));
                }
                catch (FormatException exception)
                {
                    production.ReportDiagnostic(Diagnostic.Create(
                        InvalidSchema, Location.None, module.Module, exception.Message));
                }
            }
            // Reader(CsReader = 書き手が C++ の blob。IPC のランタイム→エディタ便)。
            if (module.Products.Any(p => p.CsReader))
            {
                try
                {
                    production.AddSource($"{module.Module}.Readers.g.cs",
                        SourceText.From(ProductReaderEmitter.Generate(module, visibility, messageInterface), Encoding.UTF8));
                }
                catch (FormatException exception)
                {
                    production.ReportDiagnostic(Diagnostic.Create(
                        InvalidSchema, Location.None, module.Module, exception.Message));
                }
            }
            var builder = new StringBuilder();
            builder.AppendLine("// <auto-generated/>");
            builder.AppendLine($"// ZenEditor.SchemaGen: C++ モジュール '{module.Module}' の schema.json から生成。手で編集しない。");
            builder.AppendLine("#nullable enable");
            builder.AppendLine();
            builder.AppendLine("namespace ZenEditor.Generated.Cpp;");

            int emitted = 0;
            foreach (CppSchemaEnum enumType in module.Enums)
            {
                string simpleName = SimpleName(enumType.Name);
                if (claimed.TryGetValue(simpleName, out string? owner))
                {
                    production.ReportDiagnostic(Diagnostic.Create(
                        DuplicateEnumName, Location.None, enumType.Name, $"{owner}, {module.Module}"));
                    continue;
                }
                claimed.Add(simpleName, module.Module);

                bool needsLong = enumType.Entries.Any(static e => e.Value > int.MaxValue || e.Value < int.MinValue);
                builder.AppendLine();
                builder.AppendLine("/// <summary>");
                builder.AppendLine($"/// C++ <c>{enumType.Name}</c>({enumType.Header})のミラー。値は C++ 宣言と同一。");
                builder.AppendLine("/// </summary>");
                builder.AppendLine(needsLong
                    ? $"{visibility} enum {simpleName} : long"
                    : $"{visibility} enum {simpleName}");
                builder.AppendLine("{");
                foreach (CppSchemaEnumEntry entry in enumType.Entries)
                {
                    builder.AppendLine($"    {entry.Name} = {entry.Value},");
                }
                builder.AppendLine("}");
                ++emitted;
            }

            if (emitted > 0)
            {
                production.AddSource($"{module.Module}.CppEnums.g.cs", SourceText.From(builder.ToString(), Encoding.UTF8));
            }
        }
    }

    private static string SimpleName(string qualifiedName)
    {
        int index = qualifiedName.LastIndexOf(':');
        return index >= 0 ? qualifiedName.Substring(index + 1) : qualifiedName;
    }
}
