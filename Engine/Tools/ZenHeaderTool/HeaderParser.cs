namespace Zen.Tools.ZenHeaderTool;

internal sealed class ParseException : Exception
{
    public ParseException(string filePath, int line, string message)
        : base($"{filePath}({line}): error: {message}")
    {
    }
}

internal sealed record ReflectedProperty(string Name, List<string> Attributes);

internal sealed class ReflectedType
{
    public required string HeaderPath { get; init; }
    public required string Name { get; init; }
    public required List<string> NamespaceStack { get; init; }
    public required List<ReflectedProperty> Properties { get; init; }
    public List<string> Functions { get; } = new();
    /** 最初の基底クラス名(なければ空)。単一継承のみリフレクション対象。 */
    public string BaseName { get; set; } = "";
    public bool HasReflectBody { get; set; }
}

/**
 * 制限付きヘッダパーサ(トークン列に対する再帰下降)。
 * 対応する文法(これ以外は file(line): error で停止):
 *
 *   ZEN_CLASS()
 *   struct|class Name [final] [: 基底リスト]
 *   {
 *       ZEN_REFLECT_BODY();
 *
 *       ZEN_PROPERTY([Attr, ...])
 *       <型トークン列> fieldName [{...}|= ...];
 *   };
 *
 * 方針: 型は解釈しない。フィールドは「名前」だけ抽出し、型の正しさは
 * 生成コードのコンパイル(offsetof/decltype)がコンパイラで検証する。
 */
internal sealed class HeaderParser
{
    private static readonly HashSet<string> KnownAttributes = new() { "Transient" };

    private readonly string _filePath;
    private readonly List<Token> _tokens;
    private int _index;

    public HeaderParser(string filePath, string rawText)
    {
        _filePath = filePath;
        _tokens = new Lexer(filePath, rawText).Tokenize();
    }

    public List<ReflectedType> Parse()
    {
        var results = new List<ReflectedType>();
        var namespaceStack = new List<(string Name, int Depth)>();
        int braceDepth = 0;

        while (!Peek().Equals(default(Token)) && Peek().Kind != TokenKind.EndOfFile)
        {
            Token token = Next();

            if (token.IsSymbol('{'))
            {
                ++braceDepth;
                continue;
            }
            if (token.IsSymbol('}'))
            {
                --braceDepth;
                while (namespaceStack.Count > 0 && braceDepth < namespaceStack[^1].Depth)
                {
                    namespaceStack.RemoveAt(namespaceStack.Count - 1);
                }
                continue;
            }

            if (token.Kind != TokenKind.Identifier)
            {
                continue;
            }

            if (token.Is("namespace"))
            {
                ParseNamespace(namespaceStack, ref braceDepth);
                continue;
            }

            if (token.Is("ZEN_CLASS"))
            {
                if (namespaceStack.Any(n => n.Name.Length == 0))
                {
                    throw Error(token, "無名名前空間内の型はリフレクションできません(.generated.cppから定義できないため)");
                }
                results.Add(ParseReflectedClass(token, namespaceStack.Select(n => n.Name).ToList(), ref braceDepth));
            }
        }

        return results;
    }

    //------------------------------------------------------------------
    // 文法要素
    //------------------------------------------------------------------

    private void ParseNamespace(List<(string Name, int Depth)> namespaceStack, ref int braceDepth)
    {
        // namespace A::B::C { ... } / namespace { ... } (無名) / namespace A = B; (エイリアス、無視)
        var parts = new List<string>();
        while (Peek().Kind == TokenKind.Identifier)
        {
            parts.Add(Next().Text);
            if (PeekSymbol(':') && PeekSymbol(':', 1))
            {
                Next();
                Next();
                continue;
            }
            break;
        }

        if (PeekSymbol('='))
        {
            return; // エイリアス。
        }
        if (!PeekSymbol('{'))
        {
            return;
        }
        Next(); // '{'
        ++braceDepth;

        if (parts.Count == 0)
        {
            parts.Add(""); // 無名名前空間。
        }
        foreach (string part in parts)
        {
            namespaceStack.Add((part, braceDepth));
        }
    }

    private ReflectedType ParseReflectedClass(Token marker, List<string> namespaceStack, ref int braceDepth)
    {
        // ZEN_CLASS(...) — クラス属性は現状未定義なので空のみ許可。
        List<string> classAttributes = ParseAttributeList(marker);
        if (classAttributes.Count > 0)
        {
            throw Error(marker, $"ZEN_CLASSの属性 '{classAttributes[0]}' は未対応です");
        }

        Token keyword = Next();
        if (!keyword.Is("struct") && !keyword.Is("class"))
        {
            throw Error(keyword, "ZEN_CLASS()の直後はstructまたはclassの宣言である必要があります");
        }

        Token nameToken = Next();
        if (nameToken.Kind != TokenKind.Identifier)
        {
            throw Error(nameToken, "型名が読み取れません");
        }

        // '{' まで(final、基底リスト)。最初の基底名を捕捉する。前方宣言はエラー。
        string baseName = "";
        bool inBaseClause = false;
        bool baseCaptured = false;
        var baseTokens = new List<string>();
        int baseAngleDepth = 0;
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, $"'{nameToken.Text}'の本体が見つかりません");
            }
            if (token.IsSymbol(';'))
            {
                throw Error(token, $"ZEN_CLASS()の付いた'{nameToken.Text}'が前方宣言です(定義に付けてください)");
            }
            if (token.IsSymbol('{') && baseAngleDepth == 0)
            {
                break;
            }

            if (token.IsSymbol(':') && !inBaseClause && !PeekSymbol(':'))
            {
                inBaseClause = true;
                continue;
            }
            if (inBaseClause && !baseCaptured)
            {
                if (token.IsSymbol('<')) { ++baseAngleDepth; }
                if (token.IsSymbol('>') && baseAngleDepth > 0) { --baseAngleDepth; }
                if (token.IsSymbol(',') && baseAngleDepth == 0)
                {
                    baseCaptured = true; // 2つ目以降の基底はリフレクション対象外(単一継承)。
                    continue;
                }
                if (token.Is("public") || token.Is("private") || token.Is("protected") || token.Is("virtual"))
                {
                    continue;
                }
                baseTokens.Add(token.Text);
            }
        }
        if (baseTokens.Count > 0)
        {
            baseName = string.Concat(baseTokens);
        }
        ++braceDepth;
        int bodyDepth = braceDepth;

        var result = new ReflectedType
        {
            HeaderPath = _filePath,
            Name = nameToken.Text,
            NamespaceStack = new List<string>(namespaceStack),
            Properties = new List<ReflectedProperty>(),
            BaseName = baseName,
        };

        // クラス本体。
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, $"'{nameToken.Text}'の'{{'が閉じていません");
            }
            if (token.IsSymbol('{'))
            {
                ++braceDepth;
                continue;
            }
            if (token.IsSymbol('}'))
            {
                --braceDepth;
                if (braceDepth < bodyDepth)
                {
                    break; // クラス終了。
                }
                continue;
            }

            if (braceDepth != bodyDepth || token.Kind != TokenKind.Identifier)
            {
                continue;
            }

            if (token.Is("ZEN_REFLECT_BODY"))
            {
                result.HasReflectBody = true;
                continue;
            }
            if (token.Is("ZEN_CLASS"))
            {
                throw Error(token, "入れ子のZEN_CLASSは未対応です(型をトップレベルに移動してください)");
            }
            if (token.Is("ZEN_PROPERTY"))
            {
                List<string> attributes = ParseAttributeList(token);
                foreach (string attribute in attributes)
                {
                    if (!KnownAttributes.Contains(attribute))
                    {
                        throw Error(token, $"未知の属性 '{attribute}' です(既知: {string.Join(", ", KnownAttributes)})");
                    }
                }

                string fieldName = ParseFieldDeclaration(token);
                result.Properties.Add(new ReflectedProperty(fieldName, attributes));
                continue;
            }
            if (token.Is("ZEN_FUNCTION"))
            {
                List<string> attributes = ParseAttributeList(token);
                if (attributes.Count > 0)
                {
                    throw Error(token, $"ZEN_FUNCTIONの属性 '{attributes[0]}' は未対応です");
                }

                (string functionName, int depthDelta) = ParseFunctionDeclaration(token);
                braceDepth += depthDelta; // 関数本体をこの場で消費した場合の深さ補正(常に0になるはずだが防御)。
                result.Functions.Add(functionName);
            }
        }

        if (!result.HasReflectBody)
        {
            throw Error(marker, $"'{nameToken.Text}'にZEN_REFLECT_BODY();がありません");
        }

        return result;
    }

    /** マーカー識別子の直後から (Attr, Attr, ...) を読む。引数付き属性 Attr(args) は1要素として返す。 */
    private List<string> ParseAttributeList(Token marker)
    {
        if (!PeekSymbol('('))
        {
            throw Error(marker, "マーカーの後に'('がありません");
        }
        Next();

        var attributes = new List<string>();
        var current = new List<string>();
        int parenDepth = 1;
        while (parenDepth > 0)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "マーカーの'('が閉じていません");
            }
            if (token.IsSymbol('(')) { ++parenDepth; }
            if (token.IsSymbol(')'))
            {
                --parenDepth;
                if (parenDepth == 0)
                {
                    break;
                }
            }
            if (token.IsSymbol(',') && parenDepth == 1)
            {
                Flush();
                continue;
            }
            current.Add(token.Text);
        }
        Flush();
        return attributes;

        void Flush()
        {
            if (current.Count > 0)
            {
                attributes.Add(string.Concat(current));
                current.Clear();
            }
        }
    }

    /**
     * ZEN_PROPERTY(...)の直後のメンバ宣言からフィールド名を取り出す。
     * フィールド名 = 初期化子('{' '=' '[')または';'の直前の識別子。
     * テンプレート引数内のカンマと区別するため山括弧の深さを追跡し、
     * トップレベルのカンマ(int a, b;)は複数宣言子としてエラーにする。
     */
    private string ParseFieldDeclaration(Token marker)
    {
        string lastIdentifier = "";
        string fieldName = "";
        int braceDepth = 0;
        int parenDepth = 0;
        int angleDepth = 0;

        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "ZEN_PROPERTYの次の宣言が';'で終わっていません");
            }

            bool atTopLevel = braceDepth == 0 && parenDepth == 0 && angleDepth == 0;

            if (token.IsSymbol(';') && atTopLevel)
            {
                if (fieldName.Length == 0)
                {
                    fieldName = lastIdentifier;
                }
                if (fieldName.Length == 0)
                {
                    throw Error(marker, "ZEN_PROPERTYの次の宣言からフィールド名が読み取れません");
                }
                return fieldName;
            }

            if (token.IsSymbol(',') && atTopLevel)
            {
                throw Error(token, "1つのZEN_PROPERTYに複数の宣言子(int a, b; の形)は付けられません。1フィールドずつ宣言してください");
            }

            if ((token.IsSymbol('{') || token.IsSymbol('=') || token.IsSymbol('[')) && atTopLevel && fieldName.Length == 0)
            {
                fieldName = lastIdentifier; // 初期化子の開始。直前の識別子がフィールド名。
            }

            if (token.IsSymbol('(') && atTopLevel && fieldName.Length == 0)
            {
                throw Error(token, "ZEN_PROPERTYは関数・丸括弧初期化には付けられません(初期化は{}を使い、関数型フィールドはリフレクション非対応です)");
            }

            if (token.IsSymbol('{')) { ++braceDepth; continue; }
            if (token.IsSymbol('}')) { --braceDepth; continue; }
            if (token.IsSymbol('(')) { ++parenDepth; continue; }
            if (token.IsSymbol(')')) { --parenDepth; continue; }

            // 山括弧: フィールド名確定前(=型の部分)はテンプレート引数として深さを追跡する。
            // 初期化子内の比較演算子と混同しないよう、確定後は追跡しない。
            if (fieldName.Length == 0)
            {
                if (token.IsSymbol('<')) { ++angleDepth; continue; }
                if (token.IsSymbol('>') && angleDepth > 0) { --angleDepth; continue; }
            }

            if (token.Kind == TokenKind.Identifier)
            {
                lastIdentifier = token.Text;
            }
        }
    }

    /**
     * ZEN_FUNCTION(...)の直後のメンバ関数宣言から関数名を取り出す。
     * 関数名 = 最初の'('の直前の識別子。宣言(;)と定義({...})の両方に対応する。
     * 戻り値の深さ補正は、本体を消費した場合も結果的に0になる(開きと閉じを両方消費するため)。
     */
    private (string Name, int DepthDelta) ParseFunctionDeclaration(Token marker)
    {
        string lastIdentifier = "";
        int angleDepth = 0;

        // 名前の特定: 最初のトップレベル'('の直前の識別子。
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "ZEN_FUNCTIONの次の関数宣言が読み取れません");
            }
            if (token.IsSymbol(';') || token.IsSymbol('{'))
            {
                throw Error(marker, "ZEN_FUNCTIONの次の宣言が関数ではありません(フィールドにはZEN_PROPERTYを使ってください)");
            }
            if (token.IsSymbol('<')) { ++angleDepth; continue; }
            if (token.IsSymbol('>') && angleDepth > 0) { --angleDepth; continue; }
            if (token.IsSymbol('(') && angleDepth == 0)
            {
                break;
            }
            if (token.Kind == TokenKind.Identifier)
            {
                lastIdentifier = token.Text;
            }
        }
        if (lastIdentifier.Length == 0)
        {
            throw Error(marker, "ZEN_FUNCTIONの関数名が読み取れません");
        }
        if (lastIdentifier == "operator")
        {
            throw Error(marker, "演算子オーバーロードはリフレクション非対応です");
        }

        // 引数リストを閉じる。
        int parenDepth = 1;
        while (parenDepth > 0)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, $"'{lastIdentifier}'の引数リストが閉じていません");
            }
            if (token.IsSymbol('(')) { ++parenDepth; }
            if (token.IsSymbol(')')) { --parenDepth; }
        }

        // 宣言終端(';')またはインライン本体('{...}')を消費する。
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, $"'{lastIdentifier}'の宣言が終端されていません");
            }
            if (token.IsSymbol(';'))
            {
                return (lastIdentifier, 0);
            }
            if (token.IsSymbol('{'))
            {
                int bodyDepth = 1;
                while (bodyDepth > 0)
                {
                    Token bodyToken = Next();
                    if (bodyToken.Kind == TokenKind.EndOfFile)
                    {
                        throw Error(marker, $"'{lastIdentifier}'の本体が閉じていません");
                    }
                    if (bodyToken.IsSymbol('{')) { ++bodyDepth; }
                    if (bodyToken.IsSymbol('}')) { --bodyDepth; }
                }
                return (lastIdentifier, 0);
            }
            // const / noexcept / override / 末尾戻り値型などは読み飛ばす。
        }
    }

    //------------------------------------------------------------------
    // トークン操作
    //------------------------------------------------------------------

    private Token Peek(int offset = 0)
    {
        int index = _index + offset;
        return index < _tokens.Count ? _tokens[index] : _tokens[^1];
    }

    private bool PeekSymbol(char c, int offset = 0) => Peek(offset).IsSymbol(c);

    private Token Next()
    {
        Token token = Peek();
        if (_index < _tokens.Count - 1)
        {
            ++_index;
        }
        return token;
    }

    private ParseException Error(Token token, string message)
    {
        return new ParseException(_filePath, token.Line, message);
    }
}
