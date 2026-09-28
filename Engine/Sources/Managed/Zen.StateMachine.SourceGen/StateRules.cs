using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.CSharp.Syntax;

namespace Zen.StateMachine.SourceGen;

/// <summary>
/// 状態の規則(Docs/Design/StateMachine.md §3.3)。
///  - ZENSM001: State&lt;TOwner&gt; の派生にインスタンスフィールド(自動実装プロパティを含む)を置かない。
///    状態オブジェクトは定義が 1 つだけ作り、全個体で共有するため、個体ごとの値が混ざる。個体の値はローカルデータ
///    (WithLocal&lt;T&gt; + s.Local&lt;T&gt;())か所有者に置く。const と static readonly は可。
/// </summary>
[Generator]
public sealed class StateRulesGenerator : IIncrementalGenerator
{
    public static readonly DiagnosticDescriptor InstanceField = new(
        "ZENSM001", "状態にインスタンスフィールドは置けません",
        "{0} は State<> の派生ですが、インスタンスの{1} {2} を持っています。状態は全個体で共有されるので、個体の値はローカルデータ"
        + "(WithLocal<T>() と s.Local<T>())か所有者に置いてください(Docs/Design/StateMachine.md §3.3)",
        "Zen.StateMachine", DiagnosticSeverity.Error, true);

    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        IncrementalValuesProvider<Diagnostic> diagnostics = context.SyntaxProvider.CreateSyntaxProvider(
            static (node, _) => node is FieldDeclarationSyntax or PropertyDeclarationSyntax,
            static (syntaxContext, cancellationToken) => Check(syntaxContext.Node, syntaxContext.SemanticModel, cancellationToken))
            .Where(static d => d != null)!;
        context.RegisterSourceOutput(diagnostics, static (productionContext, diagnostic) => productionContext.ReportDiagnostic(diagnostic));
    }

    private static Diagnostic? Check(SyntaxNode node, SemanticModel model, CancellationToken cancellationToken)
    {
        if (node.Parent is not TypeDeclarationSyntax typeSyntax
            || model.GetDeclaredSymbol(typeSyntax, cancellationToken) is not INamedTypeSymbol type
            || !DerivesFromState(type))
        {
            return null;
        }
        switch (node)
        {
            case FieldDeclarationSyntax field:
            {
                VariableDeclaratorSyntax first = field.Declaration.Variables[0];
                if (model.GetDeclaredSymbol(first, cancellationToken) is IFieldSymbol symbol && !symbol.IsStatic && !symbol.IsConst)
                {
                    return Diagnostic.Create(InstanceField, first.GetLocation(), type.Name, "フィールド", symbol.Name);
                }
                return null;
            }
            case PropertyDeclarationSyntax property:
            {
                // 自動実装プロパティ(裏にフィールドを持つ)だけが対象。計算プロパティは可。
                bool isAuto = property.AccessorList != null
                    && property.AccessorList.Accessors.All(static a => a.Body == null && a.ExpressionBody == null)
                    && property.ExpressionBody == null;
                if (isAuto && model.GetDeclaredSymbol(property, cancellationToken) is IPropertySymbol symbol && !symbol.IsStatic && !symbol.IsAbstract)
                {
                    return Diagnostic.Create(InstanceField, property.Identifier.GetLocation(), type.Name, "自動実装プロパティ", symbol.Name);
                }
                return null;
            }
        }
        return null;
    }

    private static bool DerivesFromState(INamedTypeSymbol type)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (current is { Name: "State", Arity: 1 }
                && current.ContainingNamespace?.ToDisplayString() == "Zen.StateMachine")
            {
                return true;
            }
        }
        return false;
    }
}
