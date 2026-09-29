using System.Collections.Immutable;
using System.Globalization;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;

namespace ZenManaged.SourceGen;

/// <summary>
/// ユーザー設定(Docs/Design/UserSettings.md §3)。<c>UserSettingsSection</c> を継承した record ごとに「設定の木 ↔ record」の変換と
/// 検証(<c>UserSettingsCodec</c>)を生成し、モジュール初期化子で登録する。あわせて規則をコンパイルエラーにする:
///  - ZENSG011: 設定の型は sealed record(引数なしで作れる)
///  - ZENSG012: プロパティは get + init だけ(set・インスタンスのフィールドは不可)
///  - ZENSG013: プロパティの型は使える型の一覧だけ(深い不変性を一覧で閉じる)
///  - ZENSG014: UserSettings.OnChange の戻り値を捨てない(購読が外せなくなる)
/// </summary>
[Generator]
public sealed class UserSettingsGenerator : IIncrementalGenerator
{
    private static readonly DiagnosticDescriptor NotSealedRecord = new(
        "ZENSG011", "設定の型は sealed record にします",
        "{0} は UserSettingsSection を継承していますが {1}。'public sealed record {0} : UserSettingsSection' の形にしてください(Docs/Design/UserSettings.md §3.1)",
        "ZenManaged", DiagnosticSeverity.Error, true);

    private static readonly DiagnosticDescriptor NotInitOnly = new(
        "ZENSG012", "設定のプロパティは get + init だけにします",
        "{0}.{1}: {2}。'public T {1} {{ get; init; }} = 既定値;' の形にしてください(値は不変。変更は UserSettings.Set(s with {{ ... }}))",
        "ZenManaged", DiagnosticSeverity.Error, true);

    private static readonly DiagnosticDescriptor UnsupportedType = new(
        "ZENSG013", "設定のプロパティに使えない型です",
        "{0}.{1} の型 {2} は使えません。使えるのは bool・int・uint・long・float・double・string・enum・Vector2・Vector3・Color・TimeSpan・"
        + "これらと値の sealed record の ImmutableArray<>・値の sealed record だけです(Docs/Design/UserSettings.md §3.2)",
        "ZenManaged", DiagnosticSeverity.Error, true);

    private static readonly DiagnosticDescriptor DiscardedSubscription = new(
        "ZENSG014", "UserSettings.OnChange の戻り値を捨てています",
        "UserSettings.OnChange の戻り値(IDisposable)を捨てると購読を外せません。'_subscription = UserSettings.OnChange<T>(...);' のように保持し、不要になったら Dispose してください",
        "ZenManaged", DiagnosticSeverity.Error, true);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        IncrementalValuesProvider<INamedTypeSymbol> sections = context.SyntaxProvider.CreateSyntaxProvider(
            static (node, _) => node is TypeDeclarationSyntax { BaseList: not null },
            static (syntaxContext, cancellationToken) =>
            {
                var symbol = syntaxContext.SemanticModel.GetDeclaredSymbol((TypeDeclarationSyntax)syntaxContext.Node, cancellationToken) as INamedTypeSymbol;
                return symbol != null && !symbol.IsAbstract && DerivesFromSection(symbol) ? symbol : null;
            }).Where(static s => s != null)!;

        context.RegisterSourceOutput(sections.Collect().Combine(context.CompilationProvider), static (production, pair) =>
        {
            (ImmutableArray<INamedTypeSymbol> types, Compilation compilation) = pair;
            var unique = types.Distinct<INamedTypeSymbol>(SymbolEqualityComparer.Default).OrderBy(static t => t.ToDisplayString(), StringComparer.Ordinal).ToList();
            var emitter = new SettingsEmitter(compilation, production.ReportDiagnostic);
            string? source = emitter.Emit(unique);
            if (source != null)
            {
                production.AddSource("ZenUserSettings.g.cs", SourceText.From(source, Encoding.UTF8));
            }
        });

        IncrementalValuesProvider<Location> discarded = context.SyntaxProvider.CreateSyntaxProvider(
            static (node, _) => node is ExpressionStatementSyntax { Expression: InvocationExpressionSyntax },
            static (syntaxContext, cancellationToken) =>
            {
                var invocation = (InvocationExpressionSyntax)((ExpressionStatementSyntax)syntaxContext.Node).Expression;
                return syntaxContext.SemanticModel.GetSymbolInfo(invocation, cancellationToken).Symbol is IMethodSymbol
                    {
                        Name: "OnChange",
                        ContainingType: { Name: "UserSettings", ContainingNamespace: { Name: "ZenManaged", ContainingNamespace.IsGlobalNamespace: true } },
                    }
                    ? invocation.GetLocation()
                    : null;
            }).Where(static l => l != null)!;
        context.RegisterSourceOutput(discarded, static (production, location) =>
            production.ReportDiagnostic(Diagnostic.Create(DiscardedSubscription, location)));
    }

    internal static bool DerivesFromSection(INamedTypeSymbol type)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (current is { Name: "UserSettingsSection", ContainingNamespace: { Name: "ZenManaged", ContainingNamespace.IsGlobalNamespace: true } })
            {
                return true;
            }
        }
        return false;
    }

    // ===== 生成 =====

    private enum Kind { Bool, Int, UInt, Long, Float, Double, String, Enum, Vector2, Vector3, Color, TimeSpan, Array, Record }

    private sealed class FieldModel
    {
        public IPropertySymbol Property = null!;
        public Kind Kind;
        public Kind ElementKind;
        public ITypeSymbol? ElementType;
        public double? Min;
        public double? Max;
        public List<string> FormerNames = new();
        public string? Description;
        public string TypeDisplay = "";
    }

    private sealed class SettingsEmitter
    {
        private readonly Compilation _compilation;
        private readonly Action<Diagnostic> _report;
        private readonly StringBuilder _helpers = new();
        private readonly HashSet<string> _emittedRecords = new(StringComparer.Ordinal);
        private bool _failed;

        public SettingsEmitter(Compilation compilation, Action<Diagnostic> report)
        {
            _compilation = compilation;
            _report = report;
        }

        public string? Emit(List<INamedTypeSymbol> types)
        {
            if (types.Count == 0)
            {
                return null;
            }
            bool isEngine = _compilation.AssemblyName == "ZenManaged";
            var codecs = new StringBuilder();
            var registrations = new List<string>();
            foreach (INamedTypeSymbol type in types)
            {
                _failed = false;
                if (!CheckRecordShape(type, isSection: true))
                {
                    continue;
                }
                List<FieldModel>? fields = Analyze(type);
                if (fields == null || _failed)
                {
                    continue;
                }
                string codecName = "UserSettingsCodec_" + Sanitize(type.ToDisplayString());
                EmitCodec(codecs, codecName, type, fields, isEngine);
                registrations.Add(codecName);
            }
            if (registrations.Count == 0)
            {
                return null;
            }
            var output = new StringBuilder();
            output.AppendLine("// <auto-generated/> ZenManaged.SourceGen: ユーザー設定の変換(Docs/Design/UserSettings.md §3)");
            output.AppendLine("#nullable enable");
            output.AppendLine("#pragma warning disable CS0618");
            output.AppendLine("namespace ZenManaged.Generated");
            output.AppendLine("{");
            output.Append(codecs);
            output.AppendLine("    internal static class UserSettingsRegistration");
            output.AppendLine("    {");
            output.AppendLine("        [global::System.Runtime.CompilerServices.ModuleInitializer]");
            output.AppendLine("        internal static void Register()");
            output.AppendLine("        {");
            foreach (string name in registrations)
            {
                output.AppendLine($"            global::ZenManaged.UserSettings.RegisterCodec(new {name}());");
            }
            output.AppendLine("        }");
            output.AppendLine("    }");
            output.AppendLine("}");
            return output.ToString();
        }

        private bool CheckRecordShape(INamedTypeSymbol type, bool isSection)
        {
            string? problem = null;
            if (!type.IsRecord)
            {
                problem = "record ではありません";
            }
            else if (!type.IsSealed)
            {
                problem = "sealed ではありません";
            }
            else if (isSection && !(type.BaseType is { Name: "UserSettingsSection", ContainingNamespace: { Name: "ZenManaged", ContainingNamespace.IsGlobalNamespace: true } }))
            {
                problem = "UserSettingsSection を直接継承していません(設定の型どうしの継承は使えません)";
            }
            else if (!isSection && type.BaseType?.SpecialType != SpecialType.System_Object)
            {
                problem = "他の record を継承しています(値の record は継承なしにします)";
            }
            else if (!type.InstanceConstructors.Any(static c => c.Parameters.Length == 0 && c.DeclaredAccessibility is Accessibility.Public or Accessibility.Internal))
            {
                problem = "引数なしで作れません(位置指定の引数を持つ record は使えません)";
            }
            else if (type.DeclaredAccessibility is Accessibility.Private or Accessibility.Protected
                || type.ContainingType is { DeclaredAccessibility: Accessibility.Private or Accessibility.Protected })
            {
                problem = "private / protected で、生成コードから見えません";
            }
            if (problem != null)
            {
                _report(Diagnostic.Create(NotSealedRecord, type.Locations.FirstOrDefault(), type.Name, problem));
                return false;
            }
            return true;
        }

        private List<FieldModel>? Analyze(INamedTypeSymbol type)
        {
            var fields = new List<FieldModel>();
            foreach (ISymbol member in type.GetMembers())
            {
                if (member.IsImplicitlyDeclared || member.IsStatic)
                {
                    continue;
                }
                if (member is IFieldSymbol field && !field.IsConst && field.AssociatedSymbol == null)
                {
                    _report(Diagnostic.Create(NotInitOnly, field.Locations.FirstOrDefault(), type.Name, field.Name, "フィールドは使えません"));
                    _failed = true;
                    continue;
                }
                if (member is not IPropertySymbol property || property.Name == "EqualityContract")
                {
                    continue;
                }
                if (property.GetMethod == null)
                {
                    continue;
                }
                bool isAuto = property.DeclaringSyntaxReferences.Any(static r =>
                    r.GetSyntax() is PropertyDeclarationSyntax { AccessorList: { } list } && list.Accessors.All(static a => a.Body == null && a.ExpressionBody == null));
                if (!isAuto)
                {
                    continue; // 計算プロパティは値を持たないので対象外
                }
                if (property.SetMethod == null || !property.SetMethod.IsInitOnly)
                {
                    _report(Diagnostic.Create(NotInitOnly, property.Locations.FirstOrDefault(), type.Name, property.Name,
                        property.SetMethod == null ? "init がありません" : "set は使えません"));
                    _failed = true;
                    continue;
                }
                if (property.DeclaredAccessibility != Accessibility.Public)
                {
                    continue;
                }
                FieldModel? model = Classify(type, property);
                if (model == null)
                {
                    _failed = true;
                    continue;
                }
                fields.Add(model);
            }
            return fields;
        }

        private FieldModel? Classify(INamedTypeSymbol owner, IPropertySymbol property)
        {
            ITypeSymbol type = property.Type;
            Kind? kind = ScalarKind(type);
            var model = new FieldModel { Property = property, Kind = Kind.Bool, TypeDisplay = type.ToDisplayString() };
            if (kind != null)
            {
                model.Kind = kind.Value;
            }
            else if (type is INamedTypeSymbol { Name: "ImmutableArray", TypeArguments.Length: 1 } array
                && array.ContainingNamespace.ToDisplayString() == "System.Collections.Immutable")
            {
                ITypeSymbol element = array.TypeArguments[0];
                Kind? elementKind = ScalarKind(element);
                if (elementKind is Kind.Vector2 or Kind.Vector3 or Kind.Color or Kind.TimeSpan)
                {
                    elementKind = null; // 配列の中の複数値の型は v1 では扱わない(値の record で包む)
                }
                if (elementKind == null && element is INamedTypeSymbol elementRecord && IsValueRecord(elementRecord))
                {
                    elementKind = Kind.Record;
                }
                if (elementKind == null)
                {
                    return Unsupported(owner, property);
                }
                model.Kind = Kind.Array;
                model.ElementKind = elementKind.Value;
                model.ElementType = element;
            }
            else if (type is INamedTypeSymbol record && IsValueRecord(record))
            {
                model.Kind = Kind.Record;
            }
            else
            {
                return Unsupported(owner, property);
            }
            if ((model.Kind == Kind.Record || model.ElementKind == Kind.Record)
                && !EnsureValueRecord((INamedTypeSymbol)(model.Kind == Kind.Record ? type : model.ElementType!)))
            {
                return null;
            }
            foreach (AttributeData attribute in property.GetAttributes())
            {
                string? name = attribute.AttributeClass?.ToDisplayString();
                if (name == "System.ComponentModel.DataAnnotations.RangeAttribute" && attribute.ConstructorArguments.Length == 2
                    && ToDouble(attribute.ConstructorArguments[0].Value) is { } min && ToDouble(attribute.ConstructorArguments[1].Value) is { } max)
                {
                    model.Min = min;
                    model.Max = max;
                }
                else if (name == "ZenManaged.FormerNameAttribute" && attribute.ConstructorArguments.Length == 1
                    && attribute.ConstructorArguments[0].Value is string former)
                {
                    model.FormerNames.Add(former);
                }
            }
            model.Description = ReadDescription(property);
            return model;
        }

        private FieldModel? Unsupported(INamedTypeSymbol owner, IPropertySymbol property)
        {
            _report(Diagnostic.Create(UnsupportedType, property.Locations.FirstOrDefault(), owner.Name, property.Name, property.Type.ToDisplayString()));
            return null;
        }

        private static Kind? ScalarKind(ITypeSymbol type)
        {
            switch (type.SpecialType)
            {
                case SpecialType.System_Boolean: return Kind.Bool;
                case SpecialType.System_Int32: return Kind.Int;
                case SpecialType.System_UInt32: return Kind.UInt;
                case SpecialType.System_Int64: return Kind.Long;
                case SpecialType.System_Single: return Kind.Float;
                case SpecialType.System_Double: return Kind.Double;
                case SpecialType.System_String: return Kind.String;
            }
            if (type.TypeKind == TypeKind.Enum)
            {
                return Kind.Enum;
            }
            string name = type.ToDisplayString();
            return name switch
            {
                "System.Numerics.Vector2" => Kind.Vector2,
                "System.Numerics.Vector3" => Kind.Vector3,
                "ZenManaged.Color" => Kind.Color,
                "System.TimeSpan" => Kind.TimeSpan,
                _ => null,
            };
        }

        private static bool IsValueRecord(INamedTypeSymbol type)
            => type.IsRecord && type.TypeKind == TypeKind.Class && !DerivesFromSection(type);

        /// <summary>値の record(入れ子)を検査し、読み書きの補助を 1 回だけ生成する。</summary>
        private bool EnsureValueRecord(INamedTypeSymbol record)
        {
            string key = record.ToDisplayString();
            if (_emittedRecords.Contains(key))
            {
                return true;
            }
            _emittedRecords.Add(key);
            bool wasFailed = _failed;
            _failed = false;
            if (!CheckRecordShape(record, isSection: false))
            {
                return false;
            }
            List<FieldModel>? fields = Analyze(record);
            if (fields == null || _failed)
            {
                return false;
            }
            _failed = wasFailed;
            string full = TypeName(record);
            string name = Sanitize(key);
            _helpers.AppendLine($"        internal static {full} Read_{name}(global::ZenManaged.Settings.SettingsTable? t, {full} d, global::ZenManaged.Settings.SettingsReadContext ctx)");
            _helpers.AppendLine("        {");
            _helpers.AppendLine($"            return new {full}");
            _helpers.AppendLine("            {");
            foreach (FieldModel f in fields)
            {
                _helpers.AppendLine($"                {f.Property.Name} = {ReadExpression(f, inline: true)},");
            }
            _helpers.AppendLine("            };");
            _helpers.AppendLine("        }");
            _helpers.AppendLine($"        internal static void Write_{name}(global::ZenManaged.Settings.SettingsTable t, {full} v, {full} d)");
            _helpers.AppendLine("        {");
            foreach (FieldModel f in fields)
            {
                _helpers.AppendLine($"            {WriteStatement(f, includeDefaults: "true", inline: true)}");
            }
            _helpers.AppendLine("        }");
            _helpers.AppendLine($"        internal static string? Validate_{name}({full} v)");
            _helpers.AppendLine("        {");
            _helpers.AppendLine($"            return {ValidateExpression(fields)};");
            _helpers.AppendLine("        }");
            return true;
        }

        private void EmitCodec(StringBuilder output, string codecName, INamedTypeSymbol type, List<FieldModel> fields, bool isEngine)
        {
            string full = TypeName(type);
            string section = SectionName(type.Name, isEngine);
            var formerSections = type.GetAttributes()
                .Where(static a => a.AttributeClass?.ToDisplayString() == "ZenManaged.FormerNameAttribute" && a.ConstructorArguments.Length == 1)
                .Select(a => a.ConstructorArguments[0].Value as string)
                .Where(static s => !string.IsNullOrEmpty(s))
                .Select(s => SectionName(s!.Substring(s!.LastIndexOf('.') + 1), isEngine))
                .ToList();

            output.AppendLine("    [global::System.ComponentModel.EditorBrowsable(global::System.ComponentModel.EditorBrowsableState.Never)]");
            output.AppendLine($"    internal sealed class {codecName} : global::ZenManaged.Settings.UserSettingsCodec");
            output.AppendLine("    {");
            foreach (FieldModel f in fields)
            {
                output.AppendLine($"        private static readonly string[] F_{f.Property.Name} = {StringArray(f.FormerNames)};");
            }
            output.AppendLine($"        public override global::System.Type SectionType => typeof({full});");
            output.AppendLine($"        public override string Section => {Literal(section)};");
            output.AppendLine($"        public override global::System.Collections.Generic.IReadOnlyList<string> FormerSections {{ get; }} = {StringArray(formerSections)};");
            output.AppendLine($"        public override bool IsEngine => {(isEngine ? "true" : "false")};");
            output.AppendLine("        public override global::System.Collections.Generic.IReadOnlyList<global::ZenManaged.Settings.SettingsFieldInfo> Fields { get; } = new global::ZenManaged.Settings.SettingsFieldInfo[]");
            output.AppendLine("        {");
            foreach (FieldModel f in fields)
            {
                output.AppendLine($"            new({Literal(f.Property.Name)}, {Literal(f.TypeDisplay)}, {Literal(RangeText(f))}, {Literal(f.Description)}, F_{f.Property.Name}),");
            }
            output.AppendLine("        };");
            output.AppendLine($"        public override global::ZenManaged.UserSettingsSection CreateDefault() => new {full}();");
            output.AppendLine("        public override global::ZenManaged.UserSettingsSection Read(global::ZenManaged.Settings.SettingsTable? t, global::ZenManaged.Settings.SettingsReadContext ctx)");
            output.AppendLine("        {");
            output.AppendLine($"            var d = new {full}();");
            output.AppendLine($"            return new {full}");
            output.AppendLine("            {");
            foreach (FieldModel f in fields)
            {
                output.AppendLine($"                {f.Property.Name} = {ReadExpression(f)},");
            }
            output.AppendLine("            };");
            output.AppendLine("        }");
            output.AppendLine("        public override void Write(global::ZenManaged.Settings.SettingsTable t, global::ZenManaged.UserSettingsSection value, bool includeDefaults)");
            output.AppendLine("        {");
            output.AppendLine($"            var v = ({full})value;");
            output.AppendLine($"            var d = new {full}();");
            foreach (FieldModel f in fields)
            {
                output.AppendLine($"            {WriteStatement(f, "includeDefaults")}");
            }
            output.AppendLine("        }");
            output.AppendLine("        public override string? Validate(global::ZenManaged.UserSettingsSection value)");
            output.AppendLine("        {");
            output.AppendLine($"            var v = ({full})value;");
            output.AppendLine($"            return {ValidateExpression(fields)};");
            output.AppendLine("        }");
            output.Append(_helpers);
            _helpers.Clear();
            _emittedRecords.Clear();
            output.AppendLine("    }");
        }

        // ===== 式の組み立て =====

        private const string H = "global::ZenManaged.Settings.SettingsCodecHelpers";

        private static string ReadExpression(FieldModel f, bool inline = false)
        {
            string key = Literal(f.Property.Name);
            string former = inline ? StringArray(f.FormerNames) : "F_" + f.Property.Name;
            string d = "d." + f.Property.Name;
            string type = TypeName(f.Property.Type);
            switch (f.Kind)
            {
                case Kind.Bool: return $"{H}.ReadBool(t, {key}, {former}, {d}, ctx)";
                case Kind.Int: return $"(int){H}.ReadInteger(t, {key}, {former}, {d}, {Bound(f.Min, "int.MinValue")}, {Bound(f.Max, "int.MaxValue")}, ctx)";
                case Kind.UInt: return $"(uint){H}.ReadInteger(t, {key}, {former}, {d}, {Bound(f.Min, "0L")}, {Bound(f.Max, "uint.MaxValue")}, ctx)";
                case Kind.Long: return $"{H}.ReadInteger(t, {key}, {former}, {d}, {Bound(f.Min, "long.MinValue")}, {Bound(f.Max, "long.MaxValue")}, ctx)";
                case Kind.Float: return $"(float){H}.ReadNumber(t, {key}, {former}, {d}, {BoundD(f.Min, "-float.MaxValue")}, {BoundD(f.Max, "float.MaxValue")}, ctx)";
                case Kind.Double: return $"{H}.ReadNumber(t, {key}, {former}, {d}, {BoundD(f.Min, "-double.MaxValue")}, {BoundD(f.Max, "double.MaxValue")}, ctx)";
                case Kind.String: return $"{H}.ReadString(t, {key}, {former}, {d} ?? \"\", ctx)";
                case Kind.Enum: return $"{H}.ReadEnum<{type}>(t, {key}, {former}, {d}, ctx)";
                case Kind.Vector2: return $"{H}.ReadVector2(t, {key}, {former}, {d}, ctx)";
                case Kind.Vector3: return $"{H}.ReadVector3(t, {key}, {former}, {d}, ctx)";
                case Kind.Color: return $"{H}.ReadColor(t, {key}, {former}, {d}, ctx)";
                case Kind.TimeSpan: return $"{H}.ReadTimeSpan(t, {key}, {former}, {d}, {BoundD(f.Min, "-922337203685.0")}, {BoundD(f.Max, "922337203685.0")}, ctx)";
                case Kind.Record:
                {
                    string record = TypeName(f.Property.Type);
                    return $"{H}.ReadRecord(t, {key}, {former}, {d} ?? new {record}(), Read_{Sanitize(f.Property.Type.ToDisplayString())}, ctx)";
                }
                case Kind.Array:
                {
                    string element = TypeName(f.ElementType!);
                    return $"{H}.ReadArray<{element}>(t, {key}, {former}, {d}.IsDefault ? global::System.Collections.Immutable.ImmutableArray<{element}>.Empty : {d}, {ElementReader(f)}, ctx)";
                }
            }
            return d;
        }

        private static string ElementReader(FieldModel f)
        {
            string element = TypeName(f.ElementType!);
            return f.ElementKind switch
            {
                Kind.Bool => $"static (raw, c) => {H}.ElementBool(raw, c)",
                Kind.Int => $"static (raw, c) => {{ var (ok, x) = {H}.ElementInteger(raw, c); return (ok && x >= int.MinValue && x <= int.MaxValue, (int)x); }}",
                Kind.UInt => $"static (raw, c) => {{ var (ok, x) = {H}.ElementInteger(raw, c); return (ok && x >= 0 && x <= uint.MaxValue, (uint)x); }}",
                Kind.Long => $"static (raw, c) => {H}.ElementInteger(raw, c)",
                Kind.Float => $"static (raw, c) => {{ var (ok, x) = {H}.ElementNumber(raw, c); return (ok && !double.IsNaN(x) && !double.IsInfinity(x), (float)x); }}",
                Kind.Double => $"static (raw, c) => {{ var (ok, x) = {H}.ElementNumber(raw, c); return (ok && !double.IsNaN(x) && !double.IsInfinity(x), x); }}",
                Kind.String => $"static (raw, c) => {H}.ElementString(raw, c)",
                Kind.Enum => $"static (raw, c) => {H}.ElementEnum<{element}>(raw, c)",
                Kind.Record => $"static (raw, c) => {H}.ElementRecord(raw, c, new {element}(), Read_{Sanitize(f.ElementType!.ToDisplayString())})",
                _ => "null!",
            };
        }

        private static string WriteStatement(FieldModel f, string includeDefaults, bool inline = false)
        {
            string key = Literal(f.Property.Name);
            string former = inline ? StringArray(f.FormerNames) : "F_" + f.Property.Name;
            string v = "v." + f.Property.Name;
            string d = "d." + f.Property.Name;
            string raw;
            string isDefault = $"global::System.Collections.Generic.EqualityComparer<{TypeName(f.Property.Type)}>.Default.Equals({v}, {d})";
            switch (f.Kind)
            {
                case Kind.Enum: raw = $"{H}.ToRawEnum({v})"; break;
                case Kind.Int:
                case Kind.UInt: raw = $"{H}.ToRaw((long){v})"; break;
                case Kind.Float: raw = $"{H}.ToRaw((double){v})"; break;
                case Kind.String: raw = $"{H}.ToRaw({v} ?? \"\")"; break;
                case Kind.Record:
                {
                    string record = TypeName(f.Property.Type);
                    string name = Sanitize(f.Property.Type.ToDisplayString());
                    raw = $"{H}.ToRawRecord({v} ?? new {record}(), {d} ?? new {record}(), Write_{name})";
                    break;
                }
                case Kind.Array:
                {
                    raw = $"{H}.ToRawArray({v}, {ElementWriter(f)})";
                    isDefault = $"{H}.SameArray({v}, {d})";
                    break;
                }
                default: raw = $"{H}.ToRaw({v})"; break;
            }
            return $"{H}.Put(t, {key}, {former}, {raw}, {isDefault}, {includeDefaults});";
        }

        private static string ElementWriter(FieldModel f)
        {
            string element = TypeName(f.ElementType!);
            return f.ElementKind switch
            {
                Kind.Enum => $"static e => (object?){H}.ToRawEnum(e)",
                Kind.Int or Kind.UInt => $"static e => (object?){H}.ToRaw((long)e)",
                Kind.Float => $"static e => (object?){H}.ToRaw((double)e)",
                Kind.String => $"static e => (object?){H}.ToRaw(e ?? \"\")",
                Kind.Record => $"static e => (object?){H}.ToRawRecord(e, new {element}(), Write_{Sanitize(f.ElementType!.ToDisplayString())})",
                _ => $"static e => (object?){H}.ToRaw(e)",
            };
        }

        private static string ValidateExpression(List<FieldModel> fields)
        {
            var parts = new List<string>();
            foreach (FieldModel f in fields)
            {
                string key = Literal(f.Property.Name);
                string v = "v." + f.Property.Name;
                switch (f.Kind)
                {
                    case Kind.Int:
                    case Kind.UInt:
                    case Kind.Long:
                        if (f.Min != null && f.Max != null)
                        {
                            parts.Add($"{H}.CheckRange({key}, {v}, {D(f.Min.Value)}, {D(f.Max.Value)})");
                        }
                        break;
                    case Kind.Float:
                    case Kind.Double:
                        parts.Add($"{H}.CheckRange({key}, {v}, {BoundD(f.Min, "-double.MaxValue")}, {BoundD(f.Max, "double.MaxValue")})");
                        break;
                    case Kind.String:
                        parts.Add($"{H}.CheckNotNull({key}, {v})");
                        break;
                    case Kind.Enum:
                        parts.Add($"{H}.CheckEnum({key}, {v})");
                        break;
                    case Kind.Record:
                        parts.Add($"({H}.CheckNotNull({key}, {v}) ?? Validate_{Sanitize(f.Property.Type.ToDisplayString())}({v}!))");
                        break;
                    case Kind.Array:
                    {
                        string element = f.ElementKind switch
                        {
                            Kind.Enum => $"static e => {H}.CheckEnum(\"要素\", e)",
                            Kind.String => $"static e => {H}.CheckNotNull(\"要素\", e)",
                            Kind.Float or Kind.Double => $"static e => {H}.CheckRange(\"要素\", e, -double.MaxValue, double.MaxValue)",
                            Kind.Record => $"static e => {H}.CheckNotNull(\"要素\", e) ?? Validate_{Sanitize(f.ElementType!.ToDisplayString())}(e!)",
                            _ => "static e => null",
                        };
                        parts.Add($"{H}.CheckArray({key}, {v}, {element})");
                        break;
                    }
                }
            }
            return parts.Count == 0 ? "null" : string.Join("\n                ?? ", parts);
        }

        // ===== 小物 =====

        private static string SectionName(string typeName, bool isEngine)
        {
            string name = typeName.EndsWith("Settings", StringComparison.Ordinal) && typeName.Length > "Settings".Length
                ? typeName.Substring(0, typeName.Length - "Settings".Length)
                : typeName;
            return isEngine ? name : "Game." + name;
        }

        private static string? RangeText(FieldModel f)
        {
            if (f.Min != null && f.Max != null)
            {
                return $"{Fmt(f.Min.Value)} 〜 {Fmt(f.Max.Value)}";
            }
            if (f.Kind == Kind.Enum && f.Property.Type is INamedTypeSymbol enumType)
            {
                return string.Join(" / ", enumType.GetMembers().OfType<IFieldSymbol>().Where(static m => m.HasConstantValue).Select(static m => m.Name));
            }
            if (f.Kind == Kind.Bool)
            {
                return "true / false";
            }
            return null;
        }

        private static string? ReadDescription(IPropertySymbol property)
        {
            foreach (SyntaxReference reference in property.DeclaringSyntaxReferences)
            {
                var lines = new List<string>();
                foreach (SyntaxTrivia trivia in reference.GetSyntax().GetLeadingTrivia())
                {
                    if (trivia.IsKind(SyntaxKind.SingleLineDocumentationCommentTrivia) || trivia.IsKind(SyntaxKind.SingleLineCommentTrivia))
                    {
                        foreach (string raw in trivia.ToFullString().Split('\n'))
                        {
                            string line = raw.Trim();
                            if (line.StartsWith("///", StringComparison.Ordinal))
                            {
                                line = line.Substring(3);
                            }
                            else if (line.StartsWith("//", StringComparison.Ordinal))
                            {
                                continue; // 普通のコメントは説明にしない
                            }
                            line = System.Text.RegularExpressions.Regex.Replace(line, "<[^>]+>", "").Trim();
                            if (line.Length > 0)
                            {
                                lines.Add(line);
                            }
                        }
                    }
                }
                if (lines.Count > 0)
                {
                    return string.Join("\n", lines);
                }
            }
            return null;
        }

        private static double? ToDouble(object? value) => value switch
        {
            int i => i,
            double d => d,
            long l => l,
            float f => f,
            _ => null,
        };

        private static string Bound(double? value, string fallback) => value is { } v ? ((long)v).ToString(CultureInfo.InvariantCulture) + "L" : fallback;

        private static string BoundD(double? value, string fallback) => value is { } v ? D(v) : fallback;

        private static string D(double v) => v.ToString("R", CultureInfo.InvariantCulture) + "d";

        private static string Fmt(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);

        private static string StringArray(IEnumerable<string> values)
        {
            var list = values.ToList();
            return list.Count == 0 ? "global::System.Array.Empty<string>()" : "new string[] { " + string.Join(", ", list.Select(Literal)) + " }";
        }

        private static string TypeName(ITypeSymbol type) => type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);

        private static string Literal(string? value)
            => value == null ? "null" : SymbolDisplay.FormatLiteral(value, quote: true);

        private static string Sanitize(string name)
        {
            var builder = new StringBuilder();
            foreach (char c in name)
            {
                builder.Append(char.IsLetterOrDigit(c) ? c : '_');
            }
            return builder.ToString();
        }
    }
}
