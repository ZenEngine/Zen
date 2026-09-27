using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;
using Microsoft.CodeAnalysis.Text;

namespace ZenManaged.SourceGen;

/// <summary>
/// [Component] 付き Component 派生型(public・非抽象・非ネスト)を検出し、
/// <c>ZenManaged.Generated.ComponentRegistration</c> を生成する:
///  - CreateDescriptors(): 型ごとの ComponentDescriptor(生成 Create/Apply/schema writer/Updates)
///  - Apply_*: ZTBS bag → メンバ適用(reflection 版 ReflectionScriptSupport.TryConvert と同一意味論)
///  - WriteRecord_*: schema JSON v1 の record(既定値は new T() から読む)+参照 enum/ユーザー struct
///  - [Update] メソッドの静的呼び出し(private は partial クラスへのサンク生成で解決)
/// コンポーネントが 0 件でも空の登録を生成する(ScriptHost の well-known lookup がフォールバックに落ちない)。
/// 意味論の凍結: 変換規則を変えるときは ReflectionScriptSupport(フォールバック)と両方直すこと。
/// </summary>
[Generator]
public sealed class ScriptRegistrationGenerator : IIncrementalGenerator
{
    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        // スクリプトアセンブリは小さい(数十型)ので、コンパイル全体からの走査で十分。
        context.RegisterSourceOutput(context.CompilationProvider, static (productionContext, compilation) =>
        {
            try
            {
                (string registration, string? thunks) = Emitter.Emit(compilation, productionContext.ReportDiagnostic);
                productionContext.AddSource("ZenComponentRegistration.g.cs", SourceText.From(registration, Encoding.UTF8));
                if (thunks != null)
                {
                    productionContext.AddSource("ZenComponentUpdateThunks.g.cs", SourceText.From(thunks, Encoding.UTF8));
                }
            }
            catch (Exception e)
            {
                productionContext.ReportDiagnostic(Diagnostic.Create(
                    new DiagnosticDescriptor("ZENSG001", "Component registration generation failed",
                        "ZenManaged.SourceGen failed: {0}", "ZenManaged", DiagnosticSeverity.Warning, true),
                    Location.None, e.Message));
            }
        });

        // System.Random の使用を警告する(Docs/Design/Random.md §5-4・GameVerificationLoop.md §6.2)。
        // ゲームコードは再現できる ZnRandom を使う。テストアセンブリ(名前が Tests で終わる)は対象外。
        IncrementalValuesProvider<Location> systemRandomUses = context.SyntaxProvider.CreateSyntaxProvider(
            static (node, _) => node is ObjectCreationExpressionSyntax or ImplicitObjectCreationExpressionSyntax or MemberAccessExpressionSyntax,
            static (syntaxContext, cancellationToken) =>
            {
                ITypeSymbol? type = syntaxContext.Node switch
                {
                    BaseObjectCreationExpressionSyntax creation => syntaxContext.SemanticModel.GetTypeInfo(creation, cancellationToken).Type,
                    MemberAccessExpressionSyntax access => syntaxContext.SemanticModel.GetSymbolInfo(access, cancellationToken).Symbol?.ContainingType,
                    _ => null,
                };
                return type is { Name: "Random", ContainingNamespace: { Name: "System", ContainingNamespace.IsGlobalNamespace: true } }
                    ? syntaxContext.Node.GetLocation()
                    : null;
            }).Where(static location => location != null)!;
        context.RegisterSourceOutput(systemRandomUses.Combine(context.CompilationProvider), static (productionContext, pair) =>
        {
            (Location location, Compilation compilation) = pair;
            if (compilation.AssemblyName?.EndsWith("Tests", System.StringComparison.Ordinal) == true)
            {
                return;
            }
            productionContext.ReportDiagnostic(Diagnostic.Create(Emitter.SystemRandomUsage, location));
        });
    }
}

internal static class Emitter
{
    // ===== モデル =====

    private enum Kind
    {
        Bool, Int, Long, Float, Double, String, Vector3, Quaternion, Color, ResourceRef, Enum, UserStruct,
        EntityRef,    // ZenManaged.Entity(C++ の EntityHandle)
        ComponentRef, // Component の具象派生(C++ の TComponentHandle<T>)。FullName = schema の型制約 / CodeName = C# の型
        TypeRef,      // SubclassOf<T>(型への参照)。FullName = schema の基底型名(baseType)/ CodeName = T の global:: 付き名
        ScriptDataRef, // ScriptDataRef<T>(ScriptData 資産の参照)。FullName = T の完全名(scriptDataType)/ CodeName = T の global:: 付き名
    }

    private sealed class TypeRef
    {
        public Kind Kind;
        public string FullName = "";           // Enum/UserStruct のとき(schema の type 参照名。C# コードは CodeName)
        public string CodeName = "";           // global:: 付き完全名(Enum/UserStruct)
        public uint ResourceTypeId;            // ResourceRef のとき(T.Kind 由来。0 = 型なし=schema 非表示)
        public string? AssetMarkerCodeName;    // ResourceId<T> のとき: T の global:: 付き名(null = 型なし ResourceRef)
        public bool IsHard;                    // 無印のアセット型(ResCurveFloat 等)= hard 参照(自動ロード + ピン)
    }

    private sealed class Member
    {
        public string Name = "";
        public TypeRef? Element; // 非 null = 配列/List(Type は要素)
        public TypeRef Type = new();
        public bool IsArray;     // Element != null のとき: T[](false なら List<T>)
        public bool IsProperty;
        public bool InlineEditConditionToggle; // [InlineEditConditionToggle](bool のみ)
        public string? EditCondition;          // [EditCondition("member")]
        public string DeclaringFullName = "";   // 宣言した型の完全名(schema は宣言した型の record に載せる=継承は super で表す)
    }

    /// <summary>[Update] メソッド 1 個(Direct=生成コードから直接呼べる。false=partial サンク経由)。</summary>
    private sealed class UpdateModel
    {
        public string MethodName = "";
        public byte Phase;
        public bool Direct;
    }

    /** C# 文字列リテラルへ埋め込むためのエスケープ(生成コードの中の "…")。 */
    private static string Escape(string text) => text.Replace("\\", "\\\\").Replace("\"", "\\\"");

    private sealed class Record
    {
        public string FullName = "";
        public string CodeName = "";
        public string SimpleName = "";      // サンク partial 用(ネスト型は対象外なので単純名で足りる)
        public string? NamespaceName;       // null = グローバル名前空間
        public List<Member> Members = new();
        public List<UpdateModel> Updates = new();
        // [RequireComponent<T>] の T(基底集約済み)。CodeName=完全修飾(typeof/循環検出用)、
        // SchemaName=schema の "requires" に出す名前(native ラッパー=C++ 型名/managed=FullName)。
        public List<(string CodeName, string SchemaName)> RequiredComponents = new();
        public string? AddComponentMenu; // [AddComponentMenu("…")]: 追加メニューに出す(opt-in)
        public string SuperName = "EntityComponent"; // class record の schema "super"(実際の基底。Component 直下は EntityComponent)
        public bool IsHierarchyRoot;  // 型参照の階層の根([SubclassRoot] を付けた型)= super を持たない class record("isClass")
        public List<string> FormerNames = new(); // [FormerName("…")] の旧名
        public string? CreateMenu;               // [CreateMenu("…")]: ScriptData の作成メニューに出す(opt-in)
        public bool Constructible = true;
    }

    private sealed class EnumModel
    {
        public string FullName = "";
        public List<(string Name, long Value)> Values = new();
    }

    // ===== 走査 =====

    public static (string Registration, string? Thunks) Emit(Compilation compilation, Action<Diagnostic> report)
    {
        INamedTypeSymbol? componentBase = compilation.GetTypeByMetadataName("ZenManaged.Component");
        var scripts = new List<Record>();
        var structs = new SortedDictionary<string, Record>(StringComparer.Ordinal);
        var enums = new SortedDictionary<string, EnumModel>(StringComparer.Ordinal);
        var referencedByScript = new List<List<string>>();

        // ResourceId<T> の resourceTypeId 解決用: ResourceKind のメンバ名→定数値(マーカー名は ResourceKind と一致させる規約)。
        var assetKinds = new Dictionary<string, uint>(StringComparer.Ordinal);
        INamedTypeSymbol? assetKindEnum = compilation.GetTypeByMetadataName("ZenManaged.ResourceKind");
        if (assetKindEnum != null)
        {
            foreach (ISymbol member in assetKindEnum.GetMembers())
            {
                if (member is IFieldSymbol { HasConstantValue: true } field)
                {
                    assetKinds[field.Name] = System.Convert.ToUInt32(field.ConstantValue);
                }
            }
        }

        var bases = new SortedDictionary<string, Record>(StringComparer.Ordinal);
        if (componentBase != null)
        {
            var scriptSymbols = new List<INamedTypeSymbol>();
            CollectComponentTypes(compilation.Assembly.GlobalNamespace, componentBase, scriptSymbols, report);
            scriptSymbols.Sort((a, b) => string.CompareOrdinal(a.ToDisplayString(), b.ToDisplayString()));
            var registered = new HashSet<string>(scriptSymbols.Select(static t => t.ToDisplayString()), StringComparer.Ordinal);
            foreach (INamedTypeSymbol symbol in scriptSymbols)
            {
                var referenced = new List<string>();
                var record = new Record
                {
                    FullName = symbol.ToDisplayString(),
                    CodeName = symbol.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                    SimpleName = symbol.Name,
                    NamespaceName = symbol.ContainingNamespace.IsGlobalNamespace
                        ? null : symbol.ContainingNamespace.ToDisplayString(),
                };
                CollectMembers(symbol, componentBase, record.Members, structs, enums, referenced, assetKinds);
                record.SuperName = SuperNameOf(symbol, componentBase, "EntityComponent");
                CollectBaseRecords(symbol, componentBase, "EntityComponent", record, registered, bases, referenced);
                CollectUpdates(symbol, componentBase, record, report);
                CollectRequiredComponents(symbol, componentBase, record);
                foreach (AttributeData attribute in symbol.GetAttributes())
                {
                    if (attribute.AttributeClass?.ToDisplayString() == "ZenManaged.AddComponentMenuAttribute"
                        && attribute.ConstructorArguments.Length == 1 && attribute.ConstructorArguments[0].Value is string menuPath)
                    {
                        record.AddComponentMenu = menuPath;
                    }
                }
                record.FormerNames.AddRange(FormerNamesOf(symbol));
                scripts.Add(record);
                referencedByScript.Add(referenced);
            }
            // managed 間の [RequireComponent<T>] 循環はコンパイル時エラーにする(C++ 側の HeaderTool 検証と対)。
            // .NET はアセンブリ循環参照が不可能なため、managed の循環は必ず本コンパイル内に閉じる=ここで全辺が見える。
            ReportRequireComponentCycles(scripts, scriptSymbols, report);
        }

        // 型参照(SubclassOf<T>)の候補階層: [SubclassRoot] を付けた根と、その public・非ネストの派生(このコンパイル内)。
        var hierarchy = new List<Record>();
        var referencedByHierarchy = new List<List<string>>();
        var hierarchySymbols = new List<(INamedTypeSymbol Type, INamedTypeSymbol Root)>();
        CollectSubclassHierarchy(compilation.Assembly.GlobalNamespace, hierarchySymbols);
        hierarchySymbols.Sort((a, b) => string.CompareOrdinal(a.Type.ToDisplayString(), b.Type.ToDisplayString()));
        foreach ((INamedTypeSymbol type, INamedTypeSymbol root) in hierarchySymbols)
        {
            var referenced = new List<string>();
            bool isRoot = SymbolEqualityComparer.Default.Equals(type, root);
            var record = new Record
            {
                FullName = type.ToDisplayString(),
                CodeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                SimpleName = type.Name,
                IsHierarchyRoot = isRoot,
                SuperName = isRoot ? "" : type.BaseType!.ToDisplayString(),
                Constructible = !type.IsAbstract && HasPublicParameterlessConstructor(type),
            };
            CollectMembers(type, root.BaseType, record.Members, structs, enums, referenced, assetKinds);
            record.FormerNames.AddRange(FormerNamesOf(type));
            foreach (AttributeData attribute in type.GetAttributes())
            {
                if (attribute.AttributeClass?.ToDisplayString() == "ZenManaged.CreateMenuAttribute"
                    && attribute.ConstructorArguments.Length == 1 && attribute.ConstructorArguments[0].Value is string menuPath)
                {
                    record.CreateMenu = menuPath;
                }
            }
            // ScriptData はアセットに入る: Entity / コンポーネント参照は保存先の World が無いので持てない。
            if (DerivesFromName(type, "ZenManaged.ScriptData"))
            {
                foreach (Member member in record.Members)
                {
                    TypeRef memberType = member.Element ?? member.Type;
                    if (memberType.Kind is Kind.EntityRef or Kind.ComponentRef)
                    {
                        report(Diagnostic.Create(Rules.ScriptDataObjectReference, type.Locations.FirstOrDefault(), type.Name, member.Name));
                    }
                }
            }
            hierarchy.Add(record);
            referencedByHierarchy.Add(referenced);
        }

        return (EmitSource(scripts, referencedByScript, structs, enums, bases, hierarchy, referencedByHierarchy), EmitThunks(scripts));
    }

    /// <summary>
    /// 型参照の候補階層を集める。型ごとに、自分から基底へたどって最初に [SubclassRoot] を宣言している型を根とする
    /// (属性は継承しない=根に 1 回だけ。根が別アセンブリでも派生はこのコンパイルで登録される)。public・非ネストのクラスだけ。
    /// </summary>
    private static void CollectSubclassHierarchy(INamespaceSymbol ns, List<(INamedTypeSymbol Type, INamedTypeSymbol Root)> into)
    {
        foreach (INamespaceOrTypeSymbol member in ns.GetMembers())
        {
            if (member is INamespaceSymbol nested)
            {
                CollectSubclassHierarchy(nested, into);
            }
            else if (member is INamedTypeSymbol { TypeKind: TypeKind.Class, DeclaredAccessibility: Accessibility.Public, ContainingType: null } type)
            {
                for (INamedTypeSymbol? current = type; current != null; current = current.BaseType)
                {
                    if (HasAttribute(current, "ZenManaged.SubclassRootAttribute"))
                    {
                        into.Add((type, current));
                        break;
                    }
                }
            }
        }
    }

    /** [FormerName("…")](複数可・継承しない)の旧名。 */
    private static IEnumerable<string> FormerNamesOf(INamedTypeSymbol type)
    {
        foreach (AttributeData attribute in type.GetAttributes())
        {
            if (attribute.AttributeClass?.ToDisplayString() == "ZenManaged.FormerNameAttribute"
                && attribute.ConstructorArguments.Length == 1 && attribute.ConstructorArguments[0].Value is string name)
            {
                yield return name;
            }
        }
    }

    private static string FormerNamesArray(Record record)
        => $"new string[] {{ {string.Join(", ", record.FormerNames.Select(static n => $"\"{Escape(n)}\""))} }}";

    private static bool DerivesFromName(INamedTypeSymbol type, string baseName)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (current.ToDisplayString() == baseName)
            {
                return true;
            }
        }
        return false;
    }

    private static bool HasPublicParameterlessConstructor(INamedTypeSymbol type)
        => type.InstanceConstructors.Any(static c => c.Parameters.Length == 0 && c.DeclaredAccessibility == Accessibility.Public);

    /// <summary>
    /// schema の "super" = 実際の基底クラスの完全名。階層の根(<paramref name="root"/>)の直下は <paramref name="rootSuperName"/>
    /// (Component の直下 = C++ 側の基底 "EntityComponent")。
    /// </summary>
    private static string SuperNameOf(INamedTypeSymbol type, INamedTypeSymbol root, string rootSuperName)
        => type.BaseType is { } baseType && !SymbolEqualityComparer.Default.Equals(baseType, root)
            ? baseType.ToDisplayString()
            : rootSuperName;

    /// <summary>
    /// 登録型と根の間にある中間の基底クラス(抽象・未登録)を、作れない(constructible:false)record として集める。
    /// フィールドはその基底が宣言したものだけ(= 派生の record には載らない)。エディタは super をたどって合成する。
    /// 同じアセンブリで登録されている基底はそれ自身の record を持つので作らない(別アセンブリの登録型との重複は
    /// SchemaWriter が登録側を優先して畳む)。
    /// </summary>
    private static void CollectBaseRecords(
        INamedTypeSymbol type, INamedTypeSymbol root, string rootSuperName, Record derived,
        HashSet<string> registered, SortedDictionary<string, Record> bases, List<string> referenced)
    {
        for (INamedTypeSymbol? current = type.BaseType;
            current != null && !SymbolEqualityComparer.Default.Equals(current, root);
            current = current.BaseType)
        {
            string fullName = current.ToDisplayString();
            if (registered.Contains(fullName))
            {
                continue;
            }
            if (!bases.ContainsKey(fullName))
            {
                var record = new Record
                {
                    FullName = fullName,
                    CodeName = current.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                    SimpleName = current.Name,
                    SuperName = SuperNameOf(current, root, rootSuperName),
                };
                record.Members.AddRange(derived.Members.Where(m => m.DeclaringFullName == fullName));
                bases[fullName] = record;
            }
            referenced.Add(fullName);
        }
    }

    /**
     * managed コンポーネント間の要求グラフ(native ラッパー宛の辺は終端=環を閉じ得ない)で
     * DFS 循環検出し、見つけたら ZENSG006 を出す。宣言は生成に含めたまま(実行時は attach の
     * upsert で停止する)——ビルドを赤くして直させるのが目的。
     */
    private static void ReportRequireComponentCycles(
        List<Record> scripts, List<INamedTypeSymbol> scriptSymbols, Action<Diagnostic> report)
    {
        var indexByCodeName = new Dictionary<string, int>(StringComparer.Ordinal);
        for (int i = 0; i < scripts.Count; i++)
        {
            indexByCodeName[scripts[i].CodeName] = i;
        }

        var state = new int[scripts.Count]; // 0=未訪問 1=探索中 2=完了
        var path = new List<int>();

        bool Visit(int index)
        {
            if (state[index] == 2)
            {
                return true;
            }
            if (state[index] == 1)
            {
                int start = path.IndexOf(index);
                string cycle = string.Join(" → ",
                    path.Skip(start).Append(index).Select(i => scripts[i].SimpleName));
                report(Diagnostic.Create(Rules.RequireComponentCycle,
                    scriptSymbols[index].Locations.FirstOrDefault(), cycle));
                return false;
            }
            state[index] = 1;
            path.Add(index);
            foreach ((string codeName, _) in scripts[index].RequiredComponents)
            {
                // managed 宛の辺のみ辿る(native ラッパー/未知型は終端)。
                if (indexByCodeName.TryGetValue(codeName, out int target) && !Visit(target))
                {
                    return false;
                }
            }
            path.RemoveAt(path.Count - 1);
            state[index] = 2;
            return true;
        }

        for (int i = 0; i < scripts.Count; i++)
        {
            if (!Visit(i))
            {
                return; // 最初の循環だけ報告(連鎖報告はノイズ)
            }
        }
    }

    private static void CollectComponentTypes(
        INamespaceSymbol ns, INamedTypeSymbol componentBase, List<INamedTypeSymbol> into, Action<Diagnostic> report)
    {
        foreach (INamespaceOrTypeSymbol member in ns.GetMembers())
        {
            if (member is INamespaceSymbol nested)
            {
                CollectComponentTypes(nested, componentBase, into, report);
            }
            else if (member is INamedTypeSymbol type && type.TypeKind == TypeKind.Class)
            {
                bool derives = DerivesFrom(type, componentBase);
                bool marked = HasAttribute(type, "ZenManaged.ComponentAttribute");
                // native ラッパー(ZenComponentGen 生成)はスクリプト登録の対象外(backend は registry 側)。
                if (derives && HasAttribute(type, "ZenManaged.GeneratedNativeComponentAttribute"))
                {
                    continue;
                }
                bool eligible = !type.IsAbstract
                    && type.DeclaredAccessibility == Accessibility.Public
                    && type.ContainingType == null; // ネスト型は identity(FullName の '+')が別規約のため非対応
                if (derives && marked && eligible)
                {
                    into.Add(type);
                }
                else if (derives && !marked && eligible)
                {
                    report(Diagnostic.Create(Rules.MissingComponentAttribute,
                        type.Locations.FirstOrDefault(), type.Name));
                }
                else if (marked && (!derives || !eligible))
                {
                    report(Diagnostic.Create(Rules.InvalidComponentType,
                        type.Locations.FirstOrDefault(), type.Name,
                        !derives ? "ZenManaged.Component を継承していません" : "public・非抽象・非ネストが必要です"));
                }
            }
        }
    }

    private static bool HasAttribute(ISymbol symbol, string attributeFullName)
    {
        foreach (AttributeData attribute in symbol.GetAttributes())
        {
            if (attribute.AttributeClass?.ToDisplayString() == attributeFullName)
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>
    /// [RequireComponent&lt;T&gt;] を基底チェーン(Component の手前まで)から集約する。
    /// 型引数の完全修飾名を保持し、重複(同じ T の再宣言)は 1 つに畳む。
    /// </summary>
    private static void CollectRequiredComponents(
        INamedTypeSymbol type, INamedTypeSymbol componentBase, Record record)
    {
        var seen = new HashSet<string>();
        for (INamedTypeSymbol? current = type;
            current != null && !SymbolEqualityComparer.Default.Equals(current, componentBase);
            current = current.BaseType)
        {
            foreach (AttributeData attribute in current.GetAttributes())
            {
                INamedTypeSymbol? attributeClass = attribute.AttributeClass;
                if (attributeClass is not { IsGenericType: true, Name: "RequireComponentAttribute" }
                    || attributeClass.ContainingNamespace.ToDisplayString() != "ZenManaged"
                    || attributeClass.TypeArguments.Length != 1)
                {
                    continue;
                }
                ITypeSymbol target = attributeClass.TypeArguments[0];
                string codeName = target.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
                if (seen.Add(codeName))
                {
                    // schema 名: native ラッパーは C++ 型名(=単純名)、managed スクリプトは FullName。
                    string schemaName = HasAttribute(target, "ZenManaged.GeneratedNativeComponentAttribute")
                        ? target.Name
                        : target.ToDisplayString();
                    record.RequiredComponents.Add((codeName, schemaName));
                }
            }
        }
    }

    /// <summary>
    /// [Update] メソッドの収集(派生→基底の順に Component 手前まで。位相ごとに最大 1 つ=派生が勝つ)。
    /// アクセス可否で呼び出し形を決める: public/internal は直呼び、private/protected は partial クラスへの
    /// サンク生成(partial でなければ診断して登録しない)。
    /// </summary>
    private static void CollectUpdates(
        INamedTypeSymbol type, INamedTypeSymbol componentBase, Record record, Action<Diagnostic> report)
    {
        var seenPhases = new HashSet<byte>();
        bool? isPartial = null; // 遅延判定(必要になったときだけ syntax を見る)
        for (INamedTypeSymbol? current = type;
            current != null && !SymbolEqualityComparer.Default.Equals(current, componentBase);
            current = current.BaseType)
        {
            foreach (ISymbol member in current.GetMembers())
            {
                if (member is not IMethodSymbol method
                    || method.MethodKind != MethodKind.Ordinary
                    || !TryGetUpdatePhase(method, out byte phase))
                {
                    continue;
                }
                if (method.IsStatic || method.IsGenericMethod || !method.ReturnsVoid
                    || method.Parameters.Length != 1
                    || method.Parameters[0].Type.ToDisplayString() != "ZenManaged.TickContext"
                    || method.Parameters[0].RefKind is not (RefKind.None or RefKind.In))
                {
                    report(Diagnostic.Create(Rules.InvalidUpdateSignature,
                        method.Locations.FirstOrDefault(), $"{current.Name}.{method.Name}"));
                    continue;
                }
                if (!seenPhases.Add(phase))
                {
                    continue; // 派生側が既に同位相を登録済み(派生が勝つ)。同一クラス内の重複も先勝ち。
                }
                bool direct = method.DeclaredAccessibility is
                    Accessibility.Public or Accessibility.Internal or Accessibility.ProtectedOrInternal;
                if (!direct)
                {
                    // 基底の private はサンク(派生 partial)からも呼べない=登録不可。
                    bool callableFromThunk = method.DeclaredAccessibility != Accessibility.Private
                        || SymbolEqualityComparer.Default.Equals(current, type);
                    isPartial ??= type.DeclaringSyntaxReferences.Any(static r =>
                        r.GetSyntax() is ClassDeclarationSyntax declaration
                        && declaration.Modifiers.Any(SyntaxKind.PartialKeyword));
                    if (!callableFromThunk || isPartial != true)
                    {
                        report(Diagnostic.Create(Rules.InaccessibleUpdateMethod,
                            method.Locations.FirstOrDefault(), $"{current.Name}.{method.Name}", type.Name));
                        continue;
                    }
                }
                record.Updates.Add(new UpdateModel { MethodName = method.Name, Phase = phase, Direct = direct });
            }
        }
        record.Updates.Sort((a, b) => a.Phase.CompareTo(b.Phase)); // 決定論的出力
    }

    private static bool TryGetUpdatePhase(IMethodSymbol method, out byte phase)
    {
        phase = 0;
        foreach (AttributeData attribute in method.GetAttributes())
        {
            if (attribute.AttributeClass?.ToDisplayString() != "ZenManaged.UpdateAttribute")
            {
                continue;
            }
            if (attribute.ConstructorArguments.Length > 0 && attribute.ConstructorArguments[0].Value is { } value)
            {
                phase = System.Convert.ToByte(value);
            }
            return true;
        }
        return false;
    }

    /// <summary>System.Random の使用(生成器の入口から参照するので Rules の外に置く)。</summary>
    public static readonly DiagnosticDescriptor SystemRandomUsage = new(
        "ZENSG008", "ゲームコードで System.Random は使えません",
        "System.Random は再現できません。ZnRandom(Gameplay/Visual の根から Derive)を使ってください(Docs/Design/Random.md)",
        "ZenManaged", DiagnosticSeverity.Warning, true);

    private static class Rules
    {
        public static readonly DiagnosticDescriptor MissingComponentAttribute = new(
            "ZENSG002", "Component 派生に [Component] がありません",
            "{0} は ZenManaged.Component 派生ですが [Component] が無いため登録されません(意図的なら基底クラスは abstract にしてください)",
            "ZenManaged", DiagnosticSeverity.Warning, true);

        public static readonly DiagnosticDescriptor InvalidComponentType = new(
            "ZENSG003", "[Component] 型が登録要件を満たしません",
            "{0} は登録されません: {1}",
            "ZenManaged", DiagnosticSeverity.Warning, true);

        public static readonly DiagnosticDescriptor RequireComponentCycle = new(
            "ZENSG006", "[RequireComponent] が循環しています",
            "RequireComponent の宣言が循環しています: {0}(要求グラフは非循環であること)",
            "ZenManaged", DiagnosticSeverity.Error, true);

        public static readonly DiagnosticDescriptor ScriptDataObjectReference = new(
            "ZENSG007", "ScriptData に Entity / コンポーネント参照は持てません",
            "{0}.{1}: ScriptData はアセットに保存されるため、Entity / コンポーネント参照のフィールドは持てません",
            "ZenManaged", DiagnosticSeverity.Error, true);

        public static readonly DiagnosticDescriptor InvalidUpdateSignature = new(
            "ZENSG004", "[Update] のシグネチャが不正です",
            "{0} は void メソッド名(in TickContext) ではないため登録されません",
            "ZenManaged", DiagnosticSeverity.Warning, true);

        public static readonly DiagnosticDescriptor InaccessibleUpdateMethod = new(
            "ZENSG005", "[Update] メソッドへ生成コードから到達できません",
            "{0} は private/protected です。クラス {1} を partial にする(サンク生成)か、メソッドを internal にしてください",
            "ZenManaged", DiagnosticSeverity.Warning, true);
    }

    private static bool DerivesFrom(INamedTypeSymbol type, INamedTypeSymbol baseType)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (SymbolEqualityComparer.Default.Equals(current, baseType))
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>
    /// メンバ(フィールド→プロパティの順、派生→基底、Component 手前まで)を収集する。
    /// スクリプト(stopBefore != null)は <see cref="ZnPropertyAttribute"/> 付きの public メンバだけ
    /// (strict opt-in・reflection 版と 1:1)。ユーザー struct(stopBefore == null)は全 public。
    /// </summary>
    private static void CollectMembers(
        INamedTypeSymbol type, INamedTypeSymbol? stopBefore, List<Member> into,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        bool requireAttribute = stopBefore != null;
        var chain = new List<INamedTypeSymbol>();
        for (INamedTypeSymbol? current = type;
            current != null && (stopBefore == null || !SymbolEqualityComparer.Default.Equals(current, stopBefore));
            current = current.BaseType)
        {
            if (current.SpecialType == SpecialType.System_Object || current.SpecialType == SpecialType.System_ValueType)
            {
                break;
            }
            chain.Add(current);
        }

        foreach (INamedTypeSymbol link in chain)
        {
            foreach (ISymbol member in link.GetMembers())
            {
                if (member is IFieldSymbol { DeclaredAccessibility: Accessibility.Public, IsStatic: false,
                        IsConst: false, IsReadOnly: false, IsImplicitlyDeclared: false } field
                    && (!requireAttribute || HasZnProperty(field)))
                {
                    AddMember(field.Name, field.Type, field, isProperty: false, link, into, structs, enums, referenced, assetKinds);
                }
            }
        }
        foreach (INamedTypeSymbol link in chain)
        {
            foreach (ISymbol member in link.GetMembers())
            {
                if (member is IPropertySymbol { DeclaredAccessibility: Accessibility.Public, IsStatic: false,
                        IsIndexer: false } property
                    && property.GetMethod is { DeclaredAccessibility: Accessibility.Public }
                    && property.SetMethod is { DeclaredAccessibility: Accessibility.Public }
                    && (!requireAttribute || HasZnProperty(property)))
                {
                    AddMember(property.Name, property.Type, property, isProperty: true, link, into, structs, enums, referenced, assetKinds);
                }
            }
        }
    }

    private static bool HasZnProperty(ISymbol symbol)
    {
        foreach (AttributeData attribute in symbol.GetAttributes())
        {
            if (attribute.AttributeClass?.ToDisplayString() == "ZenManaged.ZnPropertyAttribute")
            {
                return true;
            }
        }
        return false;
    }

    private static void AddMember(
        string name, ITypeSymbol memberType, ISymbol declaring, bool isProperty, INamedTypeSymbol declaringType, List<Member> into,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        (ITypeSymbol effective, bool isVector, bool isArray) = Unwrap(memberType);
        TypeRef? typeRef = Classify(effective, declaring, structs, enums, referenced, assetKinds);
        if (typeRef == null)
        {
            return; // 未対応型(uint/参照型クラス等)は schema/apply とも出さない(reflection 版と同じ既定維持)
        }
        var member = new Member { Name = name, IsProperty = isProperty, DeclaringFullName = declaringType.ToDisplayString() };
        foreach (AttributeData attribute in declaring.GetAttributes())
        {
            string? attributeName = attribute.AttributeClass?.ToDisplayString();
            if (attributeName == "ZenManaged.InlineEditConditionToggleAttribute")
            {
                member.InlineEditConditionToggle = true;
            }
            else if (attributeName == "ZenManaged.EditConditionAttribute"
                && attribute.ConstructorArguments.Length == 1 && attribute.ConstructorArguments[0].Value is string condition)
            {
                member.EditCondition = condition;
            }
        }
        if (isVector)
        {
            member.Element = typeRef;
            member.IsArray = isArray;
        }
        else
        {
            member.Type = typeRef;
        }
        into.Add(member);
    }

    private static (ITypeSymbol Effective, bool IsVector, bool IsArray) Unwrap(ITypeSymbol type)
    {
        if (type is IArrayTypeSymbol { Rank: 1 } array)
        {
            return (array.ElementType, true, true);
        }
        if (type is INamedTypeSymbol { IsGenericType: true } named
            && named.ConstructedFrom.ToDisplayString() == "System.Collections.Generic.List<T>")
        {
            return (named.TypeArguments[0], true, false);
        }
        return (type, false, false);
    }

    private static TypeRef? Classify(
        ITypeSymbol type, ISymbol declaring,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        switch (type.SpecialType)
        {
            case SpecialType.System_Boolean: return new TypeRef { Kind = Kind.Bool };
            case SpecialType.System_Int32: return new TypeRef { Kind = Kind.Int };
            case SpecialType.System_Int64: return new TypeRef { Kind = Kind.Long };
            case SpecialType.System_Single: return new TypeRef { Kind = Kind.Float };
            case SpecialType.System_Double: return new TypeRef { Kind = Kind.Double };
            case SpecialType.System_String: return new TypeRef { Kind = Kind.String };
        }
        // 型参照 SubclassOf<T>: 値は型の正典名の文字列。schema の型制約 = T の schema 名(native ラッパーは C++ の型名、
        // Component そのものは C++ 側の基底 EntityComponent)。
        if (type is INamedTypeSymbol { IsGenericType: true } subclassOf
            && subclassOf.ConstructedFrom.ToDisplayString() == "ZenManaged.SubclassOf<T>")
        {
            ITypeSymbol baseType = subclassOf.TypeArguments[0];
            string baseName = baseType.ToDisplayString() == "ZenManaged.Component" ? "EntityComponent"
                : HasAttribute(baseType, "ZenManaged.GeneratedNativeComponentAttribute") ? baseType.Name
                : baseType.ToDisplayString();
            return new TypeRef
            {
                Kind = Kind.TypeRef,
                FullName = baseName,
                CodeName = baseType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
            };
        }
        // ScriptData 資産の参照 ScriptDataRef<T>: wire はアセット参照(Guid)。schema は ResourceRef(Zen.ScriptData)+ クラスの型制約。
        if (type is INamedTypeSymbol { IsGenericType: true } scriptDataRef
            && scriptDataRef.ConstructedFrom.ToDisplayString() == "ZenManaged.ScriptDataRef<T>")
        {
            ITypeSymbol dataType = scriptDataRef.TypeArguments[0];
            assetKinds.TryGetValue("ResScriptData", out uint scriptDataKind);
            return new TypeRef
            {
                Kind = Kind.ScriptDataRef,
                FullName = dataType.ToDisplayString(),
                CodeName = dataType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                ResourceTypeId = scriptDataKind,
            };
        }
        // 型付き ResourceId<T>: T.Kind(= ResourceKind のマーカー名)から resourceTypeId を解決。
        if (type is INamedTypeSymbol { IsGenericType: true } generic
            && generic.ConstructedFrom.ToDisplayString() == "ZenManaged.ResourceId<T>")
        {
            ITypeSymbol marker = generic.TypeArguments[0];
            assetKinds.TryGetValue(marker.Name, out uint resourceTypeId);
            return new TypeRef
            {
                Kind = Kind.ResourceRef,
                ResourceTypeId = resourceTypeId,
                AssetMarkerCodeName = marker.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
            };
        }
        // hard 参照: 無印のアセット型(IResourceRef<TSelf> を実装する struct)。wire / schema は soft と同じ。
        if (type is INamedTypeSymbol { IsGenericType: false, TypeKind: TypeKind.Struct } hardType
            && hardType.AllInterfaces.Any(static i => i.IsGenericType && i.ConstructedFrom.ToDisplayString() == "ZenManaged.IResourceRef<TSelf>"))
        {
            assetKinds.TryGetValue(hardType.Name, out uint hardTypeId);
            return new TypeRef
            {
                Kind = Kind.ResourceRef,
                ResourceTypeId = hardTypeId,
                AssetMarkerCodeName = hardType.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                IsHard = true,
            };
        }
        string fullName = type.ToDisplayString();
        switch (fullName)
        {
            case "System.Numerics.Vector3": return new TypeRef { Kind = Kind.Vector3 };
            case "System.Numerics.Quaternion": return new TypeRef { Kind = Kind.Quaternion };
            case "ZenManaged.Color": return new TypeRef { Kind = Kind.Color };
            // 型なし ResourceRef: 低レベル専用(schema 非露出=ResourceTypeId 0)。apply は型なしで通す。
            case "ZenManaged.ResourceRef":
                return new TypeRef { Kind = Kind.ResourceRef };
            case "ZenManaged.Entity":
                return new TypeRef { Kind = Kind.EntityRef };
        }
        // コンポーネント参照: Component の具象派生(基底そのものは型で引けないので対象外)。
        // 型制約の名前 = native の生成ラッパーは C++ の型名(= クラス名)、スクリプトは完全名(SchemaExport と同じ規則)。
        if (type.TypeKind == TypeKind.Class && type is INamedTypeSymbol componentType && DerivesFromComponent(componentType))
        {
            bool native = componentType.GetAttributes().Any(static a =>
                a.AttributeClass?.ToDisplayString() == "ZenManaged.GeneratedNativeComponentAttribute");
            return new TypeRef
            {
                Kind = Kind.ComponentRef,
                FullName = native ? componentType.Name : fullName,
                CodeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
            };
        }
        string codeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        if (type.TypeKind == TypeKind.Enum && type is INamedTypeSymbol enumType)
        {
            if (!enums.ContainsKey(fullName))
            {
                var model = new EnumModel { FullName = fullName };
                foreach (ISymbol member in enumType.GetMembers())
                {
                    if (member is IFieldSymbol { HasConstantValue: true } field)
                    {
                        model.Values.Add((field.Name, ToInt64(field.ConstantValue!)));
                    }
                }
                // Enum.GetValues と同じ並び(基底整数の符号なし2進値の昇順)。
                model.Values.Sort((a, b) => unchecked((ulong)a.Value).CompareTo(unchecked((ulong)b.Value)));
                enums[fullName] = model;
            }
            referenced.Add(fullName);
            return new TypeRef { Kind = Kind.Enum, FullName = fullName, CodeName = codeName };
        }
        if (IsUserStruct(type))
        {
            if (!structs.ContainsKey(fullName))
            {
                var record = new Record { FullName = fullName, CodeName = codeName };
                structs[fullName] = record; // 先に登録(自己参照/相互参照の無限再帰防止)
                CollectMembers((INamedTypeSymbol)type, stopBefore: null, record.Members, structs, enums, referenced, assetKinds);
            }
            referenced.Add(fullName);
            return new TypeRef { Kind = Kind.UserStruct, FullName = fullName, CodeName = codeName };
        }
        return null;
    }

    private static bool DerivesFromComponent(INamedTypeSymbol type)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (current.ToDisplayString() == "ZenManaged.Component")
            {
                return true;
            }
        }
        return false;
    }

    private static bool IsUserStruct(ITypeSymbol type)
        => type.TypeKind == TypeKind.Struct && !type.IsRefLikeType
            && !(type is INamedTypeSymbol { IsGenericType: true } g
                && g.ConstructedFrom.ToDisplayString() is "ZenManaged.ResourceId<T>" or "ZenManaged.SubclassOf<T>" or "ZenManaged.ScriptDataRef<T>")
            && type.AllInterfaces.All(static i => i.ToDisplayString() != "ZenManaged.IResourceType") // マーカー型を除外
            && type.ToDisplayString() != "ZenManaged.Entity" // Entity は参照(EntityRef)であってユーザー struct ではない
            && type.ContainingNamespace?.ToDisplayString().StartsWith("System", StringComparison.Ordinal) != true;

    private static long ToInt64(object value) => System.Convert.ToInt64(value);

    /// <summary>SchemaExport.Fnv1a32 と同一(char 単位)。schema の型 id。</summary>
    private static uint Fnv1a32(string text)
    {
        uint hash = 2166136261u;
        foreach (char c in text)
        {
            hash = (hash ^ c) * 16777619u;
        }
        return hash;
    }

    private static string Mangle(string fullName)
    {
        var sb = new StringBuilder(fullName.Length);
        foreach (char c in fullName)
        {
            sb.Append(char.IsLetterOrDigit(c) ? c : '_');
        }
        return sb.ToString();
    }

    // ===== 出力 =====

    private static string EmitSource(
        List<Record> scripts, List<List<string>> referencedByScript,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums,
        SortedDictionary<string, Record> bases, List<Record> hierarchy, List<List<string>> referencedByHierarchy)
    {
        var sb = new StringBuilder(16 * 1024);
        sb.AppendLine("// <auto-generated>");
        sb.AppendLine("// ZenManaged.SourceGen: [Component] 型の登録/プロパティ適用/schema 出力/Update 登録(reflection-free)。");
        sb.AppendLine("// </auto-generated>");
        sb.AppendLine("#nullable enable");
        sb.AppendLine("namespace ZenManaged.Generated;");
        sb.AppendLine();
        sb.AppendLine("public static class ComponentRegistration");
        sb.AppendLine("{");
        sb.AppendLine("    public static global::ZenManaged.ComponentDescriptor[] CreateDescriptors() => new global::ZenManaged.ComponentDescriptor[]");
        sb.AppendLine("    {");
        for (int i = 0; i < scripts.Count; i++)
        {
            Record script = scripts[i];
            sb.AppendLine("        new global::ZenManaged.ComponentDescriptor");
            sb.AppendLine("        {");
            sb.AppendLine($"            TypeName = \"{script.FullName}\",");
            sb.AppendLine($"            Create = static () => new {script.CodeName}(),");
            sb.AppendLine($"            Apply = static (component, bag) => Apply_{i}(({script.CodeName})component, bag),");
            sb.AppendLine($"            Rebind = static (component, bag, target) => Rebind_{i}(({script.CodeName})component, bag, target),");
            if (RecordContainsHardRef(script, structs, new HashSet<string>()))
            {
                sb.AppendLine($"            CollectHardRefs = static (component, refs) => CollectHardRefs_{i}(({script.CodeName})component, refs),");
            }
            sb.AppendLine($"            WriteSchemaRecord = WriteRecord_{i},");
            sb.AppendLine($"            SchemaReferencedTypes = s_referenced{i},");
            if (script.Updates.Count > 0)
            {
                sb.AppendLine("            Updates = new global::ZenManaged.ComponentUpdate[]");
                sb.AppendLine("            {");
                foreach (UpdateModel update in script.Updates)
                {
                    string invoke = update.Direct
                        ? $"static (component, context) => (({script.CodeName})component).{update.MethodName}(context)"
                        : $"{script.CodeName}.__ZenUpdate_{update.MethodName}";
                    sb.AppendLine("                new()");
                    sb.AppendLine("                {");
                    sb.AppendLine($"                    Phase = (global::ZenManaged.UpdatePhase){update.Phase},");
                    sb.AppendLine($"                    Invoke = {invoke},");
                    sb.AppendLine("                },");
                }
                sb.AppendLine("            },");
            }
            if (script.RequiredComponents.Count > 0)
            {
                string types = string.Join(", ", script.RequiredComponents.Select(t => $"typeof({t.CodeName})"));
                sb.AppendLine($"            RequiredComponents = new global::System.Type[] {{ {types} }},");
            }
            if (script.FormerNames.Count > 0)
            {
                sb.AppendLine($"            FormerNames = {FormerNamesArray(script)},");
            }
            sb.AppendLine("        },");
        }
        sb.AppendLine("    };");
        sb.AppendLine();

        // 型参照の解決表(コンポーネント = 名前 → 型だけ / 候補階層 = 生成と schema も持つ)。
        sb.AppendLine("    public static global::ZenManaged.ScriptTypeEntry[] CreateTypeEntries() => new global::ZenManaged.ScriptTypeEntry[]");
        sb.AppendLine("    {");
        foreach (Record script in scripts)
        {
            sb.AppendLine($"        new global::ZenManaged.ScriptTypeEntry {{ TypeName = \"{script.FullName}\", Type = typeof({script.CodeName}), FormerNames = {FormerNamesArray(script)} }},");
        }
        for (int i = 0; i < hierarchy.Count; i++)
        {
            Record type = hierarchy[i];
            string create = type.Constructible ? $"static () => new {type.CodeName}()" : "null";
            string apply = type.Constructible ? $"static (o, bag) => ApplyH_{i}(({type.CodeName})o, bag)" : "null";
            sb.AppendLine($"        new global::ZenManaged.ScriptTypeEntry {{ TypeName = \"{type.FullName}\", Type = typeof({type.CodeName}), Create = {create}, Apply = {apply}, WriteSchemaRecord = WriteHierarchy_{i}, SchemaReferencedTypes = s_hierarchyReferenced{i}, FormerNames = {FormerNamesArray(type)} }},");
        }
        sb.AppendLine("    };");
        sb.AppendLine();
        for (int i = 0; i < hierarchy.Count; i++)
        {
            EmitReferencedList(sb, $"s_hierarchyReferenced{i}", referencedByHierarchy[i]);
        }

        for (int i = 0; i < scripts.Count; i++)
        {
            var unique = new List<string>();
            foreach (string name in referencedByScript[i])
            {
                if (!unique.Contains(name))
                {
                    unique.Add(name);
                }
            }
            sb.AppendLine($"    private static readonly global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[] s_referenced{i} = new global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[]");
            sb.AppendLine("    {");
            foreach (string name in unique)
            {
                sb.AppendLine($"        new(\"{name}\", WriteReferenced_{Mangle(name)}),");
            }
            sb.AppendLine("    };");
        }
        sb.AppendLine();

        for (int i = 0; i < scripts.Count; i++)
        {
            EmitApplyMethod(sb, $"Apply_{i}", scripts[i]);
            EmitRebindMethod(sb, $"Rebind_{i}", scripts[i], isStruct: false, structs);
            if (RecordContainsHardRef(scripts[i], structs, new HashSet<string>()))
            {
                EmitCollectHardRefsMethod(sb, $"CollectHardRefs_{i}", scripts[i], isStruct: false, structs);
            }
            EmitRecordWriter(sb, $"WriteRecord_{i}", scripts[i], scripts[i].SuperName, structs, constructible: true);
        }
        foreach (Record baseRecord in bases.Values)
        {
            EmitRecordWriter(sb, $"WriteReferenced_{Mangle(baseRecord.FullName)}", baseRecord, baseRecord.SuperName, structs, constructible: false);
        }
        for (int i = 0; i < hierarchy.Count; i++)
        {
            Record type = hierarchy[i];
            EmitRecordWriter(sb, $"WriteHierarchy_{i}", type, type.IsHierarchyRoot ? null : type.SuperName, structs,
                type.Constructible, isClass: true);
            if (type.Constructible)
            {
                EmitApplyMethod(sb, $"ApplyH_{i}", type);
            }
        }
        foreach (Record structRecord in structs.Values)
        {
            EmitStructReader(sb, structRecord);
            if (RecordContainsComponentRef(structRecord, structs, new HashSet<string>()))
            {
                EmitRebindMethod(sb, $"RebindStruct_{Mangle(structRecord.FullName)}", structRecord, isStruct: true, structs);
            }
            if (RecordContainsHardRef(structRecord, structs, new HashSet<string>()))
            {
                EmitCollectHardRefsMethod(sb, $"CollectHardRefsStruct_{Mangle(structRecord.FullName)}", structRecord, isStruct: true, structs);
            }
            EmitRecordWriter(sb, $"WriteReferenced_{Mangle(structRecord.FullName)}", structRecord, superName: null, structs, constructible: true);
        }
        foreach (EnumModel enumModel in enums.Values)
        {
            EmitEnumWriter(sb, enumModel);
        }

        sb.AppendLine("}");
        return sb.ToString();
    }

    private static void EmitReferencedList(StringBuilder sb, string fieldName, List<string> names)
    {
        var unique = new List<string>();
        foreach (string name in names)
        {
            if (!unique.Contains(name))
            {
                unique.Add(name);
            }
        }
        sb.AppendLine($"    private static readonly global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[] {fieldName} = new global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[]");
        sb.AppendLine("    {");
        foreach (string name in unique)
        {
            sb.AppendLine($"        new(\"{name}\", WriteReferenced_{Mangle(name)}),");
        }
        sb.AppendLine("    };");
    }

    /// <summary>
    /// private/protected な [Update] メソッドの呼び出しサンク(ユーザー型の partial 宣言へ生成)。
    /// file-scoped namespace の登録ファイルとは別ファイルにする(ブロック namespace が必要なため)。
    /// </summary>
    private static string? EmitThunks(List<Record> scripts)
    {
        if (!scripts.Any(static s => s.Updates.Any(static u => !u.Direct)))
        {
            return null;
        }
        var sb = new StringBuilder(4 * 1024);
        sb.AppendLine("// <auto-generated>");
        sb.AppendLine("// ZenManaged.SourceGen: private [Update] メソッドの呼び出しサンク(partial クラスへ注入)。");
        sb.AppendLine("// </auto-generated>");
        sb.AppendLine("#nullable enable");
        foreach (Record script in scripts)
        {
            if (!script.Updates.Any(static u => !u.Direct))
            {
                continue;
            }
            sb.AppendLine();
            string indent = "";
            if (script.NamespaceName != null)
            {
                sb.AppendLine($"namespace {script.NamespaceName}");
                sb.AppendLine("{");
                indent = "    ";
            }
            sb.AppendLine($"{indent}partial class {script.SimpleName}");
            sb.AppendLine($"{indent}{{");
            foreach (UpdateModel update in script.Updates)
            {
                if (update.Direct)
                {
                    continue;
                }
                sb.AppendLine($"{indent}    internal static void __ZenUpdate_{update.MethodName}(");
                sb.AppendLine($"{indent}        global::ZenManaged.Component component, global::ZenManaged.TickContext context)");
                sb.AppendLine($"{indent}        => (({script.SimpleName})component).{update.MethodName}(context);");
            }
            sb.AppendLine($"{indent}}}");
            if (script.NamespaceName != null)
            {
                sb.AppendLine("}");
            }
        }
        return sb.ToString();
    }

    // ----- Apply(bag → メンバ。変換不能は既定のまま=reflection 版と同一意味論) -----

    private static void EmitApplyMethod(StringBuilder sb, string methodName, Record record)
    {
        sb.AppendLine($"    private static void {methodName}({record.CodeName} s, global::System.Collections.Generic.Dictionary<string, object?> bag)");
        sb.AppendLine("    {");
        int local = 0;
        foreach (Member member in record.Members)
        {
            EmitMemberApply(sb, member, ref local);
        }
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    private static void EmitMemberApply(StringBuilder sb, Member member, ref int local)
    {
        string v = $"v{local}";
        string t = $"t{local}";
        local++;
        if (member.Element is { } element)
        {
            string elementCs = ElementCsType(element);
            sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.AsList({v}) is {{ }} {t})");
            sb.AppendLine("        {");
            if (member.IsArray)
            {
                sb.AppendLine($"            var r{local} = new {elementCs}[{t}.Count];");
                sb.AppendLine($"            for (int i{local} = 0; i{local} < {t}.Count; i{local}++) {{ r{local}[i{local}] = {ElementConvertExpr(element, $"{t}[i{local}]")}; }}");
            }
            else
            {
                sb.AppendLine($"            var r{local} = new global::System.Collections.Generic.List<{elementCs}>({t}.Count);");
                sb.AppendLine($"            foreach (object? e{local} in {t}) {{ r{local}.Add({ElementConvertExpr(element, $"e{local}")}); }}");
            }
            sb.AppendLine($"            s.{member.Name} = r{local}!;"); // `!` = 要素の null 許容注釈の違い(List<T?>)で警告を出さない
            sb.AppendLine("        }");
            local++;
            return;
        }
        switch (member.Type.Kind)
        {
            case Kind.Bool:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetBool({v}, out bool {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Int:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetInt({v}, out int {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Long:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetLong({v}, out long {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Float:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetFloat({v}, out float {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Double:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetDouble({v}, out double {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.String:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && {v} is string {t}) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Vector3:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetVector3({v}, out global::System.Numerics.Vector3 {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Quaternion:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetQuaternion({v}, out global::System.Numerics.Quaternion {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Color:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetColor({v}, out global::ZenManaged.Color {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.ResourceRef:
                if (member.Type.IsHard)
                {
                    string hard = member.Type.AssetMarkerCodeName!;
                    sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetResource<{hard}>({v}, out {hard} {t})) {{ s.{member.Name} = {t}; }}");
                }
                else if (member.Type.AssetMarkerCodeName is { } marker)
                {
                    sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetResourceId<{marker}>({v}, out global::ZenManaged.ResourceId<{marker}> {t})) {{ s.{member.Name} = {t}; }}");
                }
                else
                {
                    sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetResourceRef({v}, out global::ZenManaged.ResourceRef {t})) {{ s.{member.Name} = {t}; }}");
                }
                break;
            case Kind.Enum:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetLong({v}, out long {t})) {{ s.{member.Name} = ({member.Type.CodeName}){t}; }}");
                break;
            case Kind.EntityRef:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetEntity({v}, out global::ZenManaged.Entity {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.ComponentRef:
                // 相手が居ない / 型が合わない場合は null を代入する(TryGetComponent が true を返す = 前の値を引きずらない)。
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetComponent<{member.Type.CodeName}>({v}, out {member.Type.CodeName}? {t})) {{ s.{member.Name} = {t}!; }}");
                break;
            case Kind.UserStruct:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.AsBag({v}) is {{ }} {t}) {{ s.{member.Name} = ReadStruct_{Mangle(member.Type.FullName)}({t}); }}");
                break;
            case Kind.TypeRef:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && {v} is string {t}) {{ s.{member.Name} = new global::ZenManaged.SubclassOf<{member.Type.CodeName}>({t}); }}");
                break;
            case Kind.ScriptDataRef:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetResourceRef({v}, out global::ZenManaged.ResourceRef {t})) {{ s.{member.Name} = new global::ZenManaged.ScriptDataRef<{member.Type.CodeName}>({t}.Low, {t}.High); }}");
                break;
        }
    }

    // ----- hard 参照の収集(ReflectionScriptSupport.CollectHardRefsValue と同一意味論) -----

    private static bool RecordContainsHardRef(Record record, SortedDictionary<string, Record> structs, HashSet<string> visiting)
    {
        if (!visiting.Add(record.FullName))
        {
            return false;
        }
        bool found = record.Members.Any(m => TypeContainsHardRef(m.Element ?? m.Type, structs, visiting));
        visiting.Remove(record.FullName);
        return found;
    }

    private static bool TypeContainsHardRef(TypeRef type, SortedDictionary<string, Record> structs, HashSet<string> visiting)
        => (type.Kind == Kind.ResourceRef && type.IsHard)
            || (type.Kind == Kind.UserStruct && structs.TryGetValue(type.FullName, out Record? record)
                && RecordContainsHardRef(record, structs, visiting));

    /// <summary>スクリプト(class)= <c>CollectHardRefs_N(T s, refs)</c> / 構造体 = <c>CollectHardRefsStruct_X(in T s, refs)</c>。</summary>
    private static void EmitCollectHardRefsMethod(
        StringBuilder sb, string methodName, Record record, bool isStruct, SortedDictionary<string, Record> structs)
    {
        const string listType = "global::System.Collections.Generic.List<global::ZenManaged.ResourceRef>";
        sb.AppendLine($"    private static void {methodName}({(isStruct ? "in " : "")}{record.CodeName} s, {listType} refs)");
        sb.AppendLine("    {");
        int local = 0;
        foreach (Member member in record.Members)
        {
            if (isStruct && member.IsProperty)
            {
                continue; // struct はフィールドのみ(EmitStructReader と同じ)
            }
            TypeRef type = member.Element ?? member.Type;
            if (!TypeContainsHardRef(type, structs, new HashSet<string>()))
            {
                continue;
            }
            string one = type.Kind == Kind.ResourceRef
                ? $"global::ZenManaged.TaggedConvert.AddHardRef(refs, {{0}});"
                : $"CollectHardRefsStruct_{Mangle(type.FullName)}({{0}}, refs);";
            if (member.Element == null)
            {
                sb.AppendLine($"        {string.Format(one, $"s.{member.Name}")}");
            }
            else
            {
                int n = local++;
                sb.AppendLine($"        if (s.{member.Name} is {{ }} a{n}) {{ foreach (var e{n} in a{n}) {{ {string.Format(one, $"e{n}")} }} }}");
            }
        }
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    // ----- Rebind(参照スロットだけの引き直し。ReflectionScriptSupport.RebindBag と同一意味論) -----

    private static bool RecordContainsComponentRef(Record record, SortedDictionary<string, Record> structs, HashSet<string> visiting)
    {
        if (!visiting.Add(record.FullName))
        {
            return false;
        }
        bool found = false;
        foreach (Member member in record.Members)
        {
            if (!member.IsProperty && TypeContainsComponentRef(member.Element ?? member.Type, structs, visiting))
            {
                found = true;
                break;
            }
        }
        visiting.Remove(record.FullName);
        return found;
    }

    private static bool TypeContainsComponentRef(TypeRef type, SortedDictionary<string, Record> structs, HashSet<string> visiting)
        => type.Kind == Kind.ComponentRef
            || (type.Kind == Kind.UserStruct && structs.TryGetValue(type.FullName, out Record? record)
                && RecordContainsComponentRef(record, structs, visiting));

    /// <summary>
    /// スクリプト(class)= <c>Rebind_N(T s, bag, target)</c> / 構造体 = <c>RebindStruct_X(ref T s, bag, target)</c>。
    /// 戻り値 = 何かを引き直したか(構造体は値型なので、呼び出し側が書き戻すかどうかの判断に使う)。
    /// </summary>
    private static void EmitRebindMethod(
        StringBuilder sb, string methodName, Record record, bool isStruct, SortedDictionary<string, Record> structs)
    {
        const string bagType = "global::System.Collections.Generic.Dictionary<string, object?>";
        sb.AppendLine($"    private static bool {methodName}({(isStruct ? "ref " : "")}{record.CodeName} s, {bagType} bag, ulong target)");
        sb.AppendLine("    {");
        sb.AppendLine("        bool changed = false;");
        int local = 0;
        foreach (Member member in record.Members)
        {
            if (isStruct && member.IsProperty)
            {
                continue; // struct の適用はフィールドのみ(EmitStructReader と同じ)
            }
            TypeRef type = member.Element ?? member.Type;
            if (!TypeContainsComponentRef(type, structs, new HashSet<string>()))
            {
                continue;
            }
            int n = local++;
            string rebindOne = type.Kind == Kind.ComponentRef
                ? $"global::ZenManaged.TaggedConvert.RebindComponent<{type.CodeName}>({{0}}, target, ref c{n})"
                : $"global::ZenManaged.TaggedConvert.AsBag({{0}}) is {{{{ }}}} b{n} && RebindStruct_{Mangle(type.FullName)}(ref c{n}, b{n}, target)";
            string slotType = type.Kind == Kind.ComponentRef ? $"{type.CodeName}?" : type.CodeName;
            if (member.Element == null)
            {
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? v{n}))");
                sb.AppendLine("        {");
                sb.AppendLine($"            {slotType} c{n} = s.{member.Name};");
                sb.AppendLine($"            if ({string.Format(rebindOne, $"v{n}")}) {{ s.{member.Name} = c{n}!; changed = true; }}");
                sb.AppendLine("        }");
            }
            else
            {
                // 要素数が blob と同じときだけ、同じ位置のスロットを対象にする(中身はその場で直す)。
                string count = member.IsArray ? "Length" : "Count";
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? v{n}) && global::ZenManaged.TaggedConvert.AsList(v{n}) is {{ }} l{n}");
                sb.AppendLine($"            && s.{member.Name} is {{ }} a{n} && a{n}.{count} == l{n}.Count)");
                sb.AppendLine("        {");
                sb.AppendLine($"            for (int i{n} = 0; i{n} < l{n}.Count; i{n}++)");
                sb.AppendLine("            {");
                sb.AppendLine($"                {slotType} c{n} = a{n}[i{n}];");
                sb.AppendLine($"                if ({string.Format(rebindOne, $"l{n}[i{n}]")}) {{ a{n}[i{n}] = c{n}!; changed = true; }}");
                sb.AppendLine("            }");
                sb.AppendLine("        }");
            }
        }
        sb.AppendLine("        return changed;");
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    private static string ElementCsType(TypeRef element) => element.Kind switch
    {
        Kind.Bool => "bool",
        Kind.Int => "int",
        Kind.Long => "long",
        Kind.Float => "float",
        Kind.Double => "double",
        Kind.String => "string",
        Kind.Vector3 => "global::System.Numerics.Vector3",
        Kind.Quaternion => "global::System.Numerics.Quaternion",
        Kind.Color => "global::ZenManaged.Color",
        Kind.ResourceRef => element.IsHard ? element.AssetMarkerCodeName!
            : element.AssetMarkerCodeName is { } m ? $"global::ZenManaged.ResourceId<{m}>" : "global::ZenManaged.ResourceRef",
        Kind.Enum or Kind.UserStruct or Kind.ComponentRef => element.CodeName,
        Kind.EntityRef => "global::ZenManaged.Entity",
        Kind.TypeRef => $"global::ZenManaged.SubclassOf<{element.CodeName}>",
        Kind.ScriptDataRef => $"global::ZenManaged.ScriptDataRef<{element.CodeName}>",
        _ => "object",
    };

    /// <summary>要素変換式(変換不能は既定値=位置保持。ConvertElement と同一意味論)。</summary>
    private static string ElementConvertExpr(TypeRef element, string expr) => element.Kind switch
    {
        Kind.Bool => $"global::ZenManaged.TaggedConvert.TryGetBool({expr}, out bool ev) ? ev : default",
        Kind.Int => $"global::ZenManaged.TaggedConvert.TryGetInt({expr}, out int ev) ? ev : default",
        Kind.Long => $"global::ZenManaged.TaggedConvert.TryGetLong({expr}, out long ev) ? ev : default",
        Kind.Float => $"global::ZenManaged.TaggedConvert.TryGetFloat({expr}, out float ev) ? ev : default",
        Kind.Double => $"global::ZenManaged.TaggedConvert.TryGetDouble({expr}, out double ev) ? ev : default",
        Kind.String => $"{expr} is string ev ? ev : string.Empty",
        Kind.Vector3 => $"global::ZenManaged.TaggedConvert.TryGetVector3({expr}, out global::System.Numerics.Vector3 ev) ? ev : default",
        Kind.Quaternion => $"global::ZenManaged.TaggedConvert.TryGetQuaternion({expr}, out global::System.Numerics.Quaternion ev) ? ev : global::System.Numerics.Quaternion.Identity",
        Kind.Color => $"global::ZenManaged.TaggedConvert.TryGetColor({expr}, out global::ZenManaged.Color ev) ? ev : default",
        Kind.ResourceRef => element.IsHard
            ? $"global::ZenManaged.TaggedConvert.TryGetResource<{element.AssetMarkerCodeName}>({expr}, out {element.AssetMarkerCodeName} ev) ? ev : default"
            : element.AssetMarkerCodeName is { } m
            ? $"global::ZenManaged.TaggedConvert.TryGetResourceId<{m}>({expr}, out global::ZenManaged.ResourceId<{m}> ev) ? ev : default"
            : $"global::ZenManaged.TaggedConvert.TryGetResourceRef({expr}, out global::ZenManaged.ResourceRef ev) ? ev : default",
        Kind.Enum => $"global::ZenManaged.TaggedConvert.TryGetLong({expr}, out long ev) ? ({element.CodeName})ev : default",
        Kind.EntityRef => $"global::ZenManaged.TaggedConvert.TryGetEntity({expr}, out global::ZenManaged.Entity ev) ? ev : default",
        Kind.ComponentRef => $"global::ZenManaged.TaggedConvert.TryGetComponent<{element.CodeName}>({expr}, out {element.CodeName}? ev) ? ev! : null!",
        Kind.UserStruct => $"global::ZenManaged.TaggedConvert.AsBag({expr}) is {{ }} eb ? ReadStruct_{Mangle(element.FullName)}(eb) : new {element.CodeName}()",
        Kind.TypeRef => $"new global::ZenManaged.SubclassOf<{element.CodeName}>({expr} as string)",
        Kind.ScriptDataRef => $"global::ZenManaged.TaggedConvert.TryGetResourceRef({expr}, out global::ZenManaged.ResourceRef ev) ? new global::ZenManaged.ScriptDataRef<{element.CodeName}>(ev.Low, ev.High) : default",
        _ => "default!",
    };

    private static void EmitStructReader(StringBuilder sb, Record record)
    {
        sb.AppendLine($"    private static {record.CodeName} ReadStruct_{Mangle(record.FullName)}(global::System.Collections.Generic.Dictionary<string, object?> bag)");
        sb.AppendLine("    {");
        sb.AppendLine($"        var s = new {record.CodeName}();");
        int local = 0;
        foreach (Member member in record.Members)
        {
            // reflection 版の struct 適用はフィールドのみ(プロパティは schema にだけ出る)。同じ意味論を保つ。
            if (!member.IsProperty)
            {
                EmitMemberApply(sb, member, ref local);
            }
        }
        sb.AppendLine("        return s;");
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    // ----- schema record(SchemaExport.WriteRecord/WriteField と同一の JSON) -----

    /// <summary>
    /// class record(<paramref name="superName"/> 非 null)のフィールドは**その型が宣言したものだけ**(継承分は super の record)。
    /// 継承フィールドの既定値は派生の既定構築から読んで "inheritedDefaults" に出す(C++ SchemaDump と同じ。読み手は最派生を優先)。
    /// 作れない型(<paramref name="constructible"/>=false: 抽象の中間基底)は既定値を出さない。
    /// </summary>
    private static void EmitRecordWriter(
        StringBuilder sb, string methodName, Record record, string? superName, SortedDictionary<string, Record> structs,
        bool constructible, bool? isClass = null)
    {
        bool classRecord = isClass ?? superName != null;
        List<Member> own = classRecord ? record.Members.Where(m => m.DeclaringFullName == record.FullName).ToList() : record.Members;
        List<Member> inherited = classRecord && constructible
            ? record.Members.Where(m => m.DeclaringFullName != record.FullName && HasEmittableDefault(m)).ToList()
            : new List<Member>();
        sb.AppendLine($"    private static void {methodName}(global::System.Text.Json.Utf8JsonWriter writer)");
        sb.AppendLine("    {");
        if (constructible)
        {
            sb.AppendLine($"        var d = new {record.CodeName}();");
        }
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{record.FullName}\");");
        sb.AppendLine($"        writer.WriteNumber(\"id\", {Fnv1a32(record.FullName)}u);");
        sb.AppendLine("        writer.WriteString(\"category\", \"record\");");
        if (superName != null)
        {
            sb.AppendLine($"        writer.WriteString(\"super\", \"{superName}\");");
        }
        else if (classRecord)
        {
            // super を持たない階層の根(型参照の候補階層)。派生が無くても class として読ませる。
            sb.AppendLine("        writer.WriteBoolean(\"isClass\", true);");
        }
        sb.AppendLine($"        writer.WriteBoolean(\"constructible\", {(constructible ? "true" : "false")});");
        if (record.FormerNames.Count > 0)
        {
            // [FormerName]: 旧名(エディタが保存済みの旧名を読み替える)。
            sb.AppendLine("        writer.WriteStartArray(\"formerNames\");");
            foreach (string former in record.FormerNames)
            {
                sb.AppendLine($"        writer.WriteStringValue(\"{Escape(former)}\");");
            }
            sb.AppendLine("        writer.WriteEndArray();");
        }
        if (record.CreateMenu != null)
        {
            // [CreateMenu]: ScriptData の作成メニューに出す(opt-in)。
            sb.AppendLine($"        writer.WriteString(\"createMenu\", \"{Escape(record.CreateMenu)}\");");
        }
        if (record.AddComponentMenu != null)
        {
            // [AddComponentMenu]: 追加メニューに出す(opt-in。C++ ZNCLASS(AddComponentMenu = "…") と同じ露出)。
            sb.AppendLine($"        writer.WriteString(\"addComponentMenu\", \"{Escape(record.AddComponentMenu)}\");");
        }
        if (record.RequiredComponents.Count > 0)
        {
            // C++ SchemaDump の "requires" と同じ露出(エディタが Add Component/Create Entity で自動追加)。
            sb.AppendLine("        writer.WriteStartArray(\"requires\");");
            foreach ((_, string schemaName) in record.RequiredComponents)
            {
                sb.AppendLine($"        writer.WriteStringValue(\"{schemaName}\");");
            }
            sb.AppendLine("        writer.WriteEndArray();");
        }
        sb.AppendLine("        writer.WriteStartArray(\"fields\");");
        foreach (Member member in own)
        {
            EmitFieldWrite(sb, member, structs, emitDefault: constructible);
        }
        sb.AppendLine("        writer.WriteEndArray();");
        if (inherited.Count > 0)
        {
            sb.AppendLine("        writer.WriteStartArray(\"inheritedDefaults\");");
            foreach (Member member in inherited)
            {
                EmitFieldWrite(sb, member, structs, emitDefault: true);
            }
            sb.AppendLine("        writer.WriteEndArray();");
        }
        sb.AppendLine("        writer.WriteEndObject();");
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    /** 既定値を出せるフィールドか(C++ SchemaDump の HasEmittableDefault と同じ範囲: スカラー・値の struct・enum。配列/文字列/参照は出さない)。 */
    private static bool HasEmittableDefault(Member member)
        => member.Element == null && member.Type.Kind is Kind.Bool or Kind.Int or Kind.Long or Kind.Float or Kind.Double
            or Kind.Vector3 or Kind.Quaternion or Kind.Color or Kind.Enum or Kind.UserStruct;

    private static void EmitFieldWrite(StringBuilder sb, Member member, SortedDictionary<string, Record> structs, bool emitDefault)
    {
        if (member.Element is { } element)
        {
            if (SchemaDesc(element) is not { } elementDesc)
            {
                return; // 要素が schema 非対応(ResourceRef の属性なし等)なら出さない
            }
            sb.AppendLine("        writer.WriteStartObject();");
            sb.AppendLine($"        writer.WriteString(\"name\", \"{member.Name}\");");
            sb.AppendLine("        writer.WriteString(\"kind\", \"Vector\");");
            sb.AppendLine("        writer.WriteStartObject(\"element\");");
            EmitTypeDesc(sb, elementDesc);
            sb.AppendLine("        writer.WriteEndObject();");
            EmitEditConditionWrite(sb, member);
            sb.AppendLine("        writer.WriteEndObject();");
            return;
        }
        if (SchemaDesc(member.Type) is not { } desc)
        {
            return;
        }
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{member.Name}\");");
        EmitTypeDesc(sb, desc);
        if (emitDefault)
        {
            EmitDefaultWrite(sb, member, structs);
        }
        EmitEditConditionWrite(sb, member);
        sb.AppendLine("        writer.WriteEndObject();");
    }

    /** [InlineEditConditionToggle] → flags、[EditCondition] → editCondition(reflection 版 SchemaExport と同じ露出)。 */
    private static void EmitEditConditionWrite(StringBuilder sb, Member member)
    {
        if (member.InlineEditConditionToggle)
        {
            sb.AppendLine("        writer.WriteStartArray(\"flags\");");
            sb.AppendLine("        writer.WriteStringValue(\"InlineEditConditionToggle\");");
            sb.AppendLine("        writer.WriteEndArray();");
        }
        if (member.EditCondition != null)
        {
            sb.AppendLine($"        writer.WriteString(\"editCondition\", \"{member.EditCondition}\");");
        }
    }

    private static (string Kind, string? TypeName, uint ResourceTypeId)? SchemaDesc(TypeRef type) => type.Kind switch
    {
        Kind.Bool => ("Bool", null, 0u),
        Kind.Int => ("Int32", null, 0u),
        Kind.Long => ("Int64", null, 0u),
        Kind.Float => ("Float", null, 0u),
        Kind.Double => ("Double", null, 0u),
        Kind.String => ("String", null, 0u),
        Kind.Vector3 => ("Struct", "Vector3f", 0u),
        Kind.Quaternion => ("Struct", "Quaternion", 0u),
        Kind.Color => ("Struct", "LinearColor", 0u),
        Kind.ResourceRef => type.ResourceTypeId != 0 ? ("ResourceRef", null, type.ResourceTypeId) : null,
        Kind.Enum => ("Enum", type.FullName, 0u),
        Kind.UserStruct => ("Struct", type.FullName, 0u),
        Kind.EntityRef => ("EntityRef", null, 0u),
        Kind.ComponentRef => ("ComponentRef", type.FullName, 0u),
        Kind.TypeRef => ("TypeRef", type.FullName, 0u),
        Kind.ScriptDataRef => ("ResourceRef", type.FullName, type.ResourceTypeId),
        _ => null,
    };

    private static void EmitTypeDesc(StringBuilder sb, (string Kind, string? TypeName, uint ResourceTypeId) desc)
    {
        sb.AppendLine($"        writer.WriteString(\"kind\", \"{desc.Kind}\");");
        if (desc.TypeName != null)
        {
            // ComponentRef の型制約は "componentType"、TypeRef の基底は "baseType"(SchemaExport.WriteTypeDesc / C++ SchemaDump と同じ)。
            string attribute = desc.Kind switch { "ComponentRef" => "componentType", "TypeRef" => "baseType", "ResourceRef" => "scriptDataType", _ => "type" };
            sb.AppendLine($"        writer.WriteString(\"{attribute}\", \"{desc.TypeName}\");");
        }
        if (desc.ResourceTypeId != 0)
        {
            sb.AppendLine($"        writer.WriteNumber(\"resourceTypeId\", {desc.ResourceTypeId}u);");
        }
    }

    private static void EmitDefaultWrite(StringBuilder sb, Member member, SortedDictionary<string, Record> structs)
    {
        string m = $"d.{member.Name}";
        switch (member.Type.Kind)
        {
            case Kind.Bool: sb.AppendLine($"        writer.WriteBoolean(\"default\", {m});"); break;
            case Kind.Int:
            case Kind.Long:
            case Kind.Float:
            case Kind.Double: sb.AppendLine($"        writer.WriteNumber(\"default\", {m});"); break;
            case Kind.Vector3:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_x\", {m}.X); writer.WriteNumber(\"_y\", {m}.Y); writer.WriteNumber(\"_z\", {m}.Z);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Quaternion:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_x\", {m}.X); writer.WriteNumber(\"_y\", {m}.Y);");
                sb.AppendLine($"        writer.WriteNumber(\"_z\", {m}.Z); writer.WriteNumber(\"_w\", {m}.W);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Color:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_r\", {m}.R); writer.WriteNumber(\"_g\", {m}.G);");
                sb.AppendLine($"        writer.WriteNumber(\"_b\", {m}.B); writer.WriteNumber(\"_a\", {m}.A);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Enum:
                sb.AppendLine($"        writer.WriteNumber(\"default\", (long){m});");
                break;
            case Kind.UserStruct:
                // ユーザー struct の既定はスカラーのサブフィールドだけを出す(SchemaExport.WriteDefault と同形)。
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                foreach (Member sub in StructScalarFields(member.Type, structs))
                {
                    string sm = $"{m}.{sub.Name}";
                    if (sub.Type.Kind == Kind.Bool)
                    {
                        sb.AppendLine($"        writer.WriteBoolean(\"{sub.Name}\", {sm});");
                    }
                    else
                    {
                        sb.AppendLine($"        writer.WriteNumber(\"{sub.Name}\", {sm});");
                    }
                }
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            // String/ResourceRef は default を出さない(空/None が正)。
        }
    }

    /// <summary>struct 既定値のサブフィールド列挙(EmitDefaultWrite 専用。フィールドのみ・スカラーのみ)。</summary>
    private static IEnumerable<Member> StructScalarFields(TypeRef structType, SortedDictionary<string, Record> structs)
    {
        if (structs.TryGetValue(structType.FullName, out Record? record))
        {
            foreach (Member member in record.Members)
            {
                if (!member.IsProperty && member.Element == null
                    && member.Type.Kind is Kind.Bool or Kind.Int or Kind.Long or Kind.Float or Kind.Double)
                {
                    yield return member;
                }
            }
        }
    }

    private static void EmitEnumWriter(StringBuilder sb, EnumModel model)
    {
        sb.AppendLine($"    private static void WriteReferenced_{Mangle(model.FullName)}(global::System.Text.Json.Utf8JsonWriter writer)");
        sb.AppendLine("    {");
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{model.FullName}\");");
        sb.AppendLine($"        writer.WriteNumber(\"id\", {Fnv1a32(model.FullName)}u);");
        sb.AppendLine("        writer.WriteString(\"category\", \"enum\");");
        sb.AppendLine("        writer.WriteString(\"underlying\", \"Int32\");");
        sb.AppendLine("        writer.WriteStartArray(\"values\");");
        foreach ((string name, long value) in model.Values)
        {
            sb.AppendLine("        writer.WriteStartObject();");
            sb.AppendLine($"        writer.WriteString(\"name\", \"{name}\");");
            sb.AppendLine($"        writer.WriteNumber(\"value\", {value}L);");
            sb.AppendLine("        writer.WriteEndObject();");
        }
        sb.AppendLine("        writer.WriteEndArray();");
        sb.AppendLine("        writer.WriteEndObject();");
        sb.AppendLine("    }");
        sb.AppendLine();
    }
}
