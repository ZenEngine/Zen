using System;
using System.Collections.Generic;
using System.Collections.Immutable;
using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;

namespace ZenEditor.Operations.SourceGen
{
    /// <summary>
    /// <c>[Operation]</c> 付き request record を集め、アセンブリごとに <c>IOperationBindingProvider</c>
    /// (名前→値辞書から request を**反射なし**で構築する <c>IOperationBinding</c> 群)と
    /// <c>[assembly: OperationBindings(...)]</c> を生成する。System.CommandLine への変換は zen.exe の CliAdapter が行う
    /// (契約アセンブリは依存ゼロのまま)。真実は Docs/Design/Operations.md §2。
    /// </summary>
    [Generator(LanguageNames.CSharp)]
    public sealed class OperationSourceGenerator : IIncrementalGenerator
    {
        private const string Ns = "ZenEditor.Operations";
        private const string OperationAttr = Ns + ".OperationAttribute";
        private const string ArgumentAttr = Ns + ".ArgumentAttribute";
        private const string OptionAttr = Ns + ".OptionAttribute";
        private const string RequestIface = Ns + ".IOperationRequest<TResponse>";

        private static readonly DiagnosticDescriptor UnsupportedType = new(
            "ZENOP001", "Unsupported operation parameter type",
            "Property '{0}' of '{1}' has type '{2}'; [Argument]/[Option] support string, int, long, double, bool, string[], int[], double[], double[][] (and nullable)",
            "ZenOperations", DiagnosticSeverity.Error, isEnabledByDefault: true);

        private static readonly DiagnosticDescriptor NotRequest = new(
            "ZENOP002", "Operation must implement IOperationRequest<T>",
            "'{0}' has [Operation] but does not implement ZenEditor.Operations.IOperationRequest<TResponse>",
            "ZenOperations", DiagnosticSeverity.Error, isEnabledByDefault: true);

        private static readonly DiagnosticDescriptor MissingDescription = new(
            "ZENOP004", "Operation must have a Description",
            "'{0}' has [Operation] without Description; agents cannot use an operation they cannot read about (AgentOperations.md §6)",
            "ZenOperations", DiagnosticSeverity.Error, isEnabledByDefault: true);

        private static readonly DiagnosticDescriptor NotRecord = new(
            "ZENOP003", "Operation request must be a record with a parameterless constructor",
            "'{0}' must be a record with a public parameterless constructor and init/set properties (binding uses 'with')",
            "ZenOperations", DiagnosticSeverity.Error, isEnabledByDefault: true);

        private static readonly SymbolDisplayFormat Fq = SymbolDisplayFormat.FullyQualifiedFormat;

        public void Initialize(IncrementalGeneratorInitializationContext context)
        {
            IncrementalValuesProvider<Model> models = context.SyntaxProvider.ForAttributeWithMetadataName(
                OperationAttr,
                predicate: static (node, _) => node is TypeDeclarationSyntax,
                transform: static (ctx, _) => Build((INamedTypeSymbol)ctx.TargetSymbol, ctx.Attributes[0]));

            context.RegisterSourceOutput(models.Collect(), static (spc, all) =>
            {
                var valid = new List<Model>();
                foreach (Model m in all)
                {
                    foreach (Diagnostic d in m.Diagnostics)
                    {
                        spc.ReportDiagnostic(d);
                    }
                    if (m.Diagnostics.Count == 0)
                    {
                        valid.Add(m);
                    }
                }
                if (valid.Count == 0)
                {
                    return;
                }
                valid.Sort(static (a, b) => string.CompareOrdinal(a.Name, b.Name));
                spc.AddSource("OperationBindings.g.cs", Emit(valid));
            });
        }

        private static Model Build(INamedTypeSymbol symbol, AttributeData attr)
        {
            var model = new Model
            {
                TypeName = symbol.ToDisplayString(Fq),
                Name = attr.ConstructorArguments.Length > 0 ? attr.ConstructorArguments[0].Value as string ?? symbol.Name : symbol.Name,
            };
            Location loc = symbol.Locations.FirstOrDefault() ?? Location.None;

            bool isRequest = symbol.AllInterfaces.Any(i => i.OriginalDefinition.ToDisplayString() == RequestIface);
            if (!isRequest)
            {
                model.Diagnostics.Add(Diagnostic.Create(NotRequest, loc, symbol.Name));
            }
            if (string.IsNullOrWhiteSpace(Named(attr, "Description") as string))
            {
                model.Diagnostics.Add(Diagnostic.Create(MissingDescription, loc, symbol.Name));
            }
            bool hasDefaultCtor = symbol.InstanceConstructors.Any(c =>
                c.Parameters.Length == 0 && c.DeclaredAccessibility == Accessibility.Public);
            if (!symbol.IsRecord || !hasDefaultCtor)
            {
                model.Diagnostics.Add(Diagnostic.Create(NotRecord, loc, symbol.Name));
            }

            foreach (IPropertySymbol prop in symbol.GetMembers().OfType<IPropertySymbol>())
            {
                AttributeData? arg = Find(prop, ArgumentAttr);
                AttributeData? opt = Find(prop, OptionAttr);
                if (arg == null && opt == null)
                {
                    continue;
                }
                if (!TryClassify(prop.Type, out string kind, out bool nullable, out string clrType))
                {
                    model.Diagnostics.Add(Diagnostic.Create(UnsupportedType, prop.Locations.FirstOrDefault() ?? loc,
                        prop.Name, symbol.Name, prop.Type.ToDisplayString()));
                    continue;
                }
                bool isOption = opt != null;
                AttributeData a = (opt ?? arg)!;
                string raw = a.ConstructorArguments.ElementAtOrDefault(0).Value as string ?? prop.Name;
                string cliName = isOption && !raw.StartsWith("-", StringComparison.Ordinal) ? "--" + raw : raw;
                model.Parameters.Add(new Param
                {
                    PropertyName = prop.Name,
                    CliName = cliName,
                    IsOption = isOption,
                    Kind = kind,
                    Nullable = nullable,
                    // 引数は既定で必須([Argument(Optional=true)] で省略可)、オプションは既定で任意([Option(Required=true)] で必須)。
                    Required = isOption
                        ? Named(a, "Required") is bool r && r
                        : !(Named(a, "Optional") is bool o && o),
                    Description = Named(a, "Description") as string,
                    ClrType = clrType,
                });
            }
            return model;
        }

        private static bool TryClassify(ITypeSymbol type, out string kind, out bool nullable, out string clrType)
        {
            nullable = type.NullableAnnotation == NullableAnnotation.Annotated;
            if (type is INamedTypeSymbol { OriginalDefinition.SpecialType: SpecialType.System_Nullable_T } nt)
            {
                nullable = true;
                type = nt.TypeArguments[0];
            }
            kind = string.Empty;
            clrType = string.Empty;
            if (type is IArrayTypeSymbol { ElementType.SpecialType: SpecialType.System_String })
            {
                kind = "StringArray";
                clrType = "string[]";
                return true;
            }
            // 構造のある値(座標・矩形・点列)は数値の配列で持つ。文字列からの変換は CLI の入口(CliAdapter)だけにある。
            if (type is IArrayTypeSymbol { ElementType.SpecialType: SpecialType.System_Int32 })
            {
                kind = "Int32Array";
                clrType = "int[]";
                return true;
            }
            if (type is IArrayTypeSymbol { ElementType.SpecialType: SpecialType.System_Double })
            {
                kind = "DoubleArray";
                clrType = "double[]";
                return true;
            }
            if (type is IArrayTypeSymbol { ElementType: IArrayTypeSymbol { ElementType.SpecialType: SpecialType.System_Double } })
            {
                kind = "DoubleArrayList";
                clrType = "double[][]";
                return true;
            }
            switch (type.SpecialType)
            {
                case SpecialType.System_String: kind = "String"; clrType = "string"; return true;
                case SpecialType.System_Int32: kind = "Int32"; clrType = "int"; return true;
                case SpecialType.System_Int64: kind = "Int64"; clrType = "long"; return true;
                case SpecialType.System_Double: kind = "Double"; clrType = "double"; return true;
                case SpecialType.System_Boolean: kind = "Boolean"; clrType = "bool"; return true;
                default: return false;
            }
        }

        private static string Emit(List<Model> models)
        {
            var sb = new StringBuilder();
            sb.AppendLine("// <auto-generated/>");
            sb.AppendLine("#nullable enable");
            sb.AppendLine("[assembly: global::ZenEditor.Operations.OperationBindings(typeof(global::ZenEditor.Operations.Generated.GeneratedOperationBindingProvider))]");
            sb.AppendLine();
            sb.AppendLine("namespace ZenEditor.Operations.Generated");
            sb.AppendLine("{");
            sb.AppendLine("    internal sealed class GeneratedOperationBindingProvider : global::ZenEditor.Operations.IOperationBindingProvider");
            sb.AppendLine("    {");
            sb.AppendLine("        public global::System.Collections.Generic.IReadOnlyList<global::ZenEditor.Operations.IOperationBinding> Bindings { get; } =");
            sb.AppendLine("            new global::ZenEditor.Operations.IOperationBinding[]");
            sb.AppendLine("            {");
            for (int i = 0; i < models.Count; i++)
            {
                sb.Append("                new Binding_").Append(i).AppendLine("(),");
            }
            sb.AppendLine("            };");
            for (int i = 0; i < models.Count; i++)
            {
                EmitBinding(sb, i, models[i]);
            }
            sb.AppendLine("    }");
            sb.AppendLine("}");
            return sb.ToString();
        }

        private static void EmitBinding(StringBuilder sb, int index, Model m)
        {
            sb.AppendLine();
            sb.Append("        private sealed class Binding_").Append(index).AppendLine(" : global::ZenEditor.Operations.IOperationBinding");
            sb.AppendLine("        {");
            sb.Append("            public string OperationName => ").Append(Lit(m.Name)).AppendLine(";");
            sb.Append("            public global::System.Type RequestType => typeof(").Append(m.TypeName).AppendLine(");");
            sb.AppendLine("            public global::System.Collections.Generic.IReadOnlyList<global::ZenEditor.Operations.OperationParameter> Parameters { get; } =");
            sb.AppendLine("                new global::ZenEditor.Operations.OperationParameter[]");
            sb.AppendLine("                {");
            foreach (Param p in m.Parameters)
            {
                sb.Append("                    new global::ZenEditor.Operations.OperationParameter(")
                    .Append(Lit(p.PropertyName)).Append(", ").Append(Lit(p.CliName)).Append(", ")
                    .Append(p.IsOption ? "true" : "false").Append(", global::ZenEditor.Operations.ParameterKind.").Append(p.Kind).Append(", ")
                    .Append(p.Nullable ? "true" : "false").Append(", ").Append(p.Required ? "true" : "false").Append(", ")
                    .Append(p.Description != null ? Lit(p.Description) : "null").AppendLine("),");
            }
            sb.AppendLine("                };");
            sb.AppendLine("            public object Bind(global::System.Collections.Generic.IReadOnlyDictionary<string, object?> values)");
            sb.AppendLine("            {");
            sb.Append("                var r = new ").Append(m.TypeName).AppendLine("();");
            for (int i = 0; i < m.Parameters.Count; i++)
            {
                Param p = m.Parameters[i];
                // 指定された値だけ上書きし、未指定は record のプロパティ初期化子(既定値)を保つ。
                sb.Append("                if (values.TryGetValue(").Append(Lit(p.PropertyName)).Append(", out object? v").Append(i)
                    .Append(") && v").Append(i).Append(" is ").Append(p.ClrType).Append(" t").Append(i).Append(") r = r with { ")
                    .Append(p.PropertyName).Append(" = t").Append(i).AppendLine(" };");
            }
            sb.AppendLine("                return r;");
            sb.AppendLine("            }");
            sb.AppendLine("        }");
        }

        private static AttributeData? Find(ISymbol symbol, string metadataName) =>
            symbol.GetAttributes().FirstOrDefault(a => a.AttributeClass?.ToDisplayString() == metadataName);

        private static object? Named(AttributeData attr, string name) =>
            attr.NamedArguments.FirstOrDefault(n => n.Key == name).Value.Value;

        private static string Lit(string value) => SymbolDisplay.FormatLiteral(value, quote: true);

        private sealed class Model
        {
            public string TypeName = "";
            public string Name = "";
            public List<Param> Parameters = new();
            public List<Diagnostic> Diagnostics = new();
        }

        private sealed class Param
        {
            public string PropertyName = "";
            public string CliName = "";
            public bool IsOption;
            public string Kind = "";
            public bool Nullable;
            public bool Required;
            public string? Description;
            public string ClrType = "";
        }
    }
}
