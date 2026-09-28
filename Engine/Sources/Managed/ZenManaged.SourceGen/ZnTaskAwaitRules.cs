using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp;
using Microsoft.CodeAnalysis.CSharp.Syntax;

namespace ZenManaged.SourceGen;

/// <summary>
/// ZnTask の await 規則(Docs/Design/ZnTask.md §5)。`async ZnTask` / `async ZnTask&lt;T&gt;` のメソッド・ラムダの中で:
///  - ZENSG009: ZnTask 系以外の awaitable(Task / ValueTask / 任意の GetAwaiter)を await しない
///    (継続がスレッドプールや別の同期文脈で再開し、スコープの寿命の外へ出るため)。
///  - ZENSG010: finally / catch の中で await しない(キャンセルされたタスクは同期の後始末だけで終わる契約)。
/// ZnTask 系 = awaiter 型が ZenManaged 名前空間にあるもの(ZnTaskAwaiter・Phase/Delay/WaitUntil の Awaiter・ZLoadRequest など)。
/// </summary>
[Generator]
public sealed class ZnTaskAwaitRulesGenerator : IIncrementalGenerator
{
    public static readonly DiagnosticDescriptor ForeignAwait = new(
        "ZENSG009", "ZnTask の中で ZnTask 以外を await できません",
        "ZnTask のメソッドの中で {0} を await しています。ZnTask 系(ZnTask・NextFrame・Delay・WaitUntil など)だけを await してください"
        + "(それ以外は寿命のスコープで止められない。Docs/Design/ZnTask.md §5)",
        "ZenManaged", DiagnosticSeverity.Error, true);

    public static readonly DiagnosticDescriptor AwaitInCleanup = new(
        "ZENSG010", "ZnTask の finally / catch の中で await できません",
        "ZnTask のメソッドの {0} の中で await しています。キャンセルされたタスクは同期の後始末だけで終わる契約です(Docs/Design/ZnTask.md §4.2・§5)",
        "ZenManaged", DiagnosticSeverity.Error, true);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        IncrementalValuesProvider<Diagnostic> diagnostics = context.SyntaxProvider.CreateSyntaxProvider(
            static (node, _) => node is AwaitExpressionSyntax,
            static (syntaxContext, cancellationToken) => Check((AwaitExpressionSyntax)syntaxContext.Node, syntaxContext.SemanticModel, cancellationToken))
            .Where(static d => d != null)!;
        context.RegisterSourceOutput(diagnostics, static (productionContext, diagnostic) => productionContext.ReportDiagnostic(diagnostic));
    }

    private static Diagnostic? Check(AwaitExpressionSyntax awaitExpression, SemanticModel model, CancellationToken cancellationToken)
    {
        if (!IsInZnTaskFunction(awaitExpression, model, cancellationToken))
        {
            return null;
        }
        // finally / catch の中か(await を囲む最も内側の関数の中で見る)。
        for (SyntaxNode? node = awaitExpression.Parent; node != null; node = node.Parent)
        {
            if (node is AnonymousFunctionExpressionSyntax or LocalFunctionStatementSyntax or MethodDeclarationSyntax)
            {
                break;
            }
            if (node is FinallyClauseSyntax)
            {
                return Diagnostic.Create(AwaitInCleanup, awaitExpression.GetLocation(), "finally");
            }
            if (node is CatchClauseSyntax catchClause && !IsInsideCatchFilter(awaitExpression, catchClause))
            {
                return Diagnostic.Create(AwaitInCleanup, awaitExpression.GetLocation(), "catch");
            }
        }
        AwaitExpressionInfo info = model.GetAwaitExpressionInfo(awaitExpression);
        ITypeSymbol? awaiterType = info.GetAwaiterMethod?.ReturnType;
        if (awaiterType == null || IsZenNamespace(awaiterType.ContainingNamespace))
        {
            return null;
        }
        ITypeSymbol? awaited = model.GetTypeInfo(awaitExpression.Expression, cancellationToken).Type;
        return Diagnostic.Create(ForeignAwait, awaitExpression.GetLocation(), awaited?.ToDisplayString() ?? "?");
    }

    private static bool IsInsideCatchFilter(SyntaxNode node, CatchClauseSyntax catchClause)
        => catchClause.Filter != null && catchClause.Filter.Span.Contains(node.Span);

    /// <summary>await を囲む最も内側の関数が `async ZnTask` / `async ZnTask&lt;T&gt;` を返すか。</summary>
    private static bool IsInZnTaskFunction(SyntaxNode node, SemanticModel model, CancellationToken cancellationToken)
    {
        for (SyntaxNode? current = node.Parent; current != null; current = current.Parent)
        {
            ITypeSymbol? returnType = current switch
            {
                MethodDeclarationSyntax method => (model.GetDeclaredSymbol(method, cancellationToken) as IMethodSymbol)?.ReturnType,
                LocalFunctionStatementSyntax local => (model.GetDeclaredSymbol(local, cancellationToken) as IMethodSymbol)?.ReturnType,
                AnonymousFunctionExpressionSyntax lambda => (model.GetSymbolInfo(lambda, cancellationToken).Symbol as IMethodSymbol)?.ReturnType,
                _ => null,
            };
            if (current is MethodDeclarationSyntax or LocalFunctionStatementSyntax or AnonymousFunctionExpressionSyntax)
            {
                return returnType is INamedTypeSymbol { Name: "ZnTask" } named && IsZenNamespace(named.ContainingNamespace);
            }
        }
        return false;
    }

    private static bool IsZenNamespace(INamespaceSymbol? ns)
    {
        // ZenManaged(とその下位)。
        for (INamespaceSymbol? current = ns; current != null && !current.IsGlobalNamespace; current = current.ContainingNamespace)
        {
            if (current.ContainingNamespace is { IsGlobalNamespace: true } && current.Name == "ZenManaged")
            {
                return true;
            }
        }
        return false;
    }
}
