namespace Zen.Tools.ZenHeaderTool;

internal sealed class ParseException : Exception
{
    public ParseException(string filePath, int line, string message)
        : base($"{filePath}({line}): error: {message}")
    {
    }
}

internal sealed record ReflectedProperty(
    string Name, List<string> Attributes, int? FieldId, string TypeText, List<string> Aliases,
    /**
     * このフィールドへの「正しい書き込み口」= setter。規約(`Set` + フィールド名)で自動的に
     * 紐づき、ZNPROPERTY(Setter = 別名) で明示指定、ZNPROPERTY(NoSetter) で除外できる。
     * null = setter 無し(直書きのみ)。
     */
    string? SetterName = null,
    bool NoSetter = false,
    /**
     * ZNPROPERTY(EditCondition = 同じ型の bool フィールド名)。エディタがその bool でこのフィールドの編集可否を切り替える
     * (UE の meta=(EditCondition) 相当)。参照先が InlineEditConditionToggle なら、その bool は自分の行を持たず
     * このフィールドの値の左にチェックボックスとして埋め込まれる。null = 条件なし。
     */
    string? EditCondition = null,
    int Line = 0,
    /**
     * `bool name : 1` のビットフィールド。offsetof もアドレスも取れないので、生成コードは
     * ZEN_REFLECT_FIELD ではなく ZEN_REFLECT_BITFIELD(位置を実測して登録)を出す。
     */
    bool IsBitField = false,
    /**
     * エディタ向けの属性(ZNPROPERTY(Key = Value) のうち EditorMetaKeys にあるもの)。ランタイムは参照しない
     * (TypeInfo → SchemaDump の "meta" → エディタの Property.Meta)。例: ColorGradingMode = Gain(詳細パネルがカラーホイールを出す)。
     */
    List<KeyValuePair<string, string>>? EditorMeta = null);

/** クラス本体で見つけたメンバ関数のシグネチャ(setter 規約の照合に使う)。 */
internal sealed record MemberFunctionSignature(
    string Name, string ReturnText, List<string> ParameterTypes, int Line);
internal sealed record ReflectedEnumEntry(string Name, long Value);

internal enum ReflectedTypeKind
{
    Struct,
    Class,
    Enum,
}

internal sealed class ReflectedType
{
    public required string HeaderPath { get; init; }
    public required string Name { get; init; }
    public required ReflectedTypeKind Kind { get; init; }
    public required List<string> NamespaceStack { get; init; }
    public required List<ReflectedProperty> Properties { get; init; }
    public List<ReflectedEnumEntry> EnumEntries { get; } = new();
    public List<string> Functions { get; } = new();
    /** 最初の基底クラス名(なければ空)。単一継承のみリフレクション対象。 */
    public string BaseName { get; set; } = "";
    public bool HasReflectBody { get; set; }

    /**
     * ZNSTRUCT(Product) — product blob の wire 宣言(AssetSystemV2 §5)。
     * 純 POD(宣言 = レイアウトの単一真実)。reflection 登録はされず、レイアウト計算 →
     * products.generated.h(ProductTraits+static_assert)と schema.json("products")へ出る。
     */
    public bool IsProduct { get; set; }
    public bool HasCsWriter { get; set; } // ZNSTRUCT(Product, CsWriter) — C# 生成 writer の対象
    public bool HasCsReader { get; set; } // ZNSTRUCT(Product, CsReader) — C# 生成 reader の対象(C++ が書く blob)

    /** ZNCLASS(RequireComponent = X) の X(複数可)。コンポーネント追加時の自動追加対象。 */
    public List<string> RequiredComponents { get; } = new();

    /** ZNCLASS(DisallowMultiple): 同じ Entity にこの型(派生を含む)を 2 個以上付けられない。 */
    public bool DisallowMultiple { get; set; }

    /**
     * ZNCLASS(AddComponentMenu = "カテゴリ/…/表示名"): エディタの「コンポーネントを追加」に出す(opt-in)。
     * 付いていない型(基底・内部用)はメニューに出ない。Unity の [AddComponentMenu] と同じ意味。null = 出さない。
     */
    public string? AddComponentMenu { get; set; }
}

/**
 * 制限付きヘッダパーサ(トークン列に対する再帰下降)。
 * 対応する文法(これ以外は file(line): error で停止):
 *
 *   ZNCLASS() / ZNSTRUCT()
 *   struct|class Name [final] [: 基底リスト]
 *   {
 *       ZEN_REFLECT_BODY();
 *
 *       ZNPROPERTY([Attr, ...])
 *       <型トークン列> fieldName [{...}|= ...];
 *   };
 *
 * 方針: 型は解釈しない。フィールドは「名前」だけ抽出し、型の正しさは
 * 生成コードのコンパイル(offsetof/decltype)がコンパイラで検証する。
 */
internal sealed class HeaderParser
{
    private static readonly HashSet<string> KnownAttributes = new() { "Transient", "Keyable", "NoSetter", "InlineEditConditionToggle", "FullMipResidency", "FixedSlots" };

    /**
     * エディタ向けの値付き属性(キー → 許す値。値はエディタへそのまま渡り、ランタイムは参照しない)。
     * - ColorGradingMode: カラーグレーディングのホイール(Vector4f = rgb + master)。詳細パネルがカラーホイールを出し、
     *   値で中立(Gain = 1、他 = 0)と操作の幅を決める(Docs/Design/ColorGrading.md §6)。
     */
    private static readonly Dictionary<string, string[]> EditorMetaKeys = new()
    {
        ["ColorGradingMode"] = new[] { "Lift", "Gamma", "Gain", "Offset" },
    };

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

            if (IsTypeMarker(token))
            {
                if (namespaceStack.Any(n => n.Name.Length == 0))
                {
                    throw Error(token, "無名名前空間内の型はリフレクションできません(.generated.cppから定義できないため)");
                }
                if (token.Is("ZNENUM"))
                {
                    results.Add(ParseReflectedEnum(token, namespaceStack.Select(n => n.Name).ToList(), ref braceDepth));
                }
                else
                {
                    results.Add(ParseReflectedClass(token, namespaceStack.Select(n => n.Name).ToList(), ref braceDepth));
                }
            }
        }

        return results;
    }

    private static bool IsTypeMarker(Token token)
        => token.Is("ZNCLASS") || token.Is("ZNSTRUCT") || token.Is("ZNENUM")
        ;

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
        // ZNCLASS(...) / ZNSTRUCT(...) — 型属性は ZNSTRUCT(Product[, CsWriter]) のみ(AssetSystemV2 §5)。
        // CsWriter = C# 生成 writer(<Module>.Products.g.cs)の生成対象(書き手が C# の product だけに付ける。
        // 旧: 全 product に writer を生成し MeshCook/TextureCook 分が丸ごとデッドコードだった)。
        List<string> classAttributes = ParseAttributeList(marker);
        bool isProduct = false;
        bool hasCsWriter = false;
        bool hasCsReader = false;
        bool disallowMultiple = false;
        string? addComponentMenu = null;
        var requiredComponents = new List<string>();
        foreach (string attribute in classAttributes)
        {
            if (attribute == "Product" && marker.Is("ZNSTRUCT"))
            {
                isProduct = true;
                continue;
            }
            if (attribute == "CsWriter" && marker.Is("ZNSTRUCT"))
            {
                hasCsWriter = true;
                continue;
            }
            // CsReader = C# 生成 reader の対象(書き手が C++・読み手が C# の blob。IPC のランタイム→エディタ便)。
            if (attribute == "CsReader" && marker.Is("ZNSTRUCT"))
            {
                hasCsReader = true;
                continue;
            }
            // DisallowMultiple(ZNCLASS のみ): 同じ Entity にこの型(派生を含む)を 2 個以上付けられない。
            // 既定は複数可(同じ Entity に同型のコンポーネントを複数持てる)= 2 個あると成り立たない型だけが名乗る。
            if (marker.Is("ZNCLASS") && attribute == "DisallowMultiple")
            {
                disallowMultiple = true;
                continue;
            }
            // AddComponentMenu = "パス"(ZNCLASS のみ): エディタの追加メニューに出す(opt-in)。
            if (marker.Is("ZNCLASS") && attribute.StartsWith("AddComponentMenu=", StringComparison.Ordinal))
            {
                string menuPath = attribute["AddComponentMenu=".Length..];
                if (menuPath.Length == 0 || menuPath.StartsWith('/') || menuPath.EndsWith('/') || menuPath.Contains("//"))
                {
                    throw Error(marker, $"AddComponentMenu の値 '{menuPath}' が不正です(\"カテゴリ/表示名\" の形。空・先頭/末尾の '/'・連続 '/' は不可)");
                }
                if (addComponentMenu != null)
                {
                    throw Error(marker, "AddComponentMenu が重複しています");
                }
                addComponentMenu = menuPath;
                continue;
            }
            // RequireComponent = TypeName(ZNCLASS のみ・複数可)。コンポーネント追加時に
            // 不足していれば自動追加される(Entity の追加入口が TypeInfo 経由で解決)。
            if (marker.Is("ZNCLASS") && attribute.StartsWith("RequireComponent=", StringComparison.Ordinal))
            {
                string requiredName = attribute["RequireComponent=".Length..];
                if (requiredName.Length == 0 || !requiredName.All(c => char.IsLetterOrDigit(c) || c == '_'))
                {
                    throw Error(marker, $"RequireComponent の値 '{requiredName}' は型名(識別子)ではありません。");
                }
                requiredComponents.Add(requiredName);
                continue;
            }
            throw Error(marker, $"type marker attribute '{attribute}' is not supported.");
        }
        if (hasCsWriter && !isProduct)
        {
            throw Error(marker, "CsWriter は ZNSTRUCT(Product, CsWriter) の形でのみ使えます(Product 必須)。");
        }
        if (hasCsReader && !isProduct)
        {
            throw Error(marker, "CsReader は ZNSTRUCT(Product, CsReader) の形でのみ使えます(Product 必須)。");
        }
        if (hasCsReader && hasCsWriter)
        {
            throw Error(marker, "CsWriter と CsReader は同時に付けられません(blob の書き手は一方の言語だけ)。");
        }

        Token keyword = Next();
        if (!keyword.Is("struct") && !keyword.Is("class"))
        {
            throw Error(keyword, "ZNCLASS()/ZNSTRUCT() must be followed by a struct or class declaration.");
        }

        ReflectedTypeKind kind = marker.Is("ZNCLASS")
            ? ReflectedTypeKind.Class
            : marker.Is("ZNSTRUCT")
                ? ReflectedTypeKind.Struct
                : keyword.Is("class") ? ReflectedTypeKind.Class : ReflectedTypeKind.Struct;

        Token nameToken = Next();
        // DLL export 注釈(class ZNENGINE_API Foo の "ZN*_API"。UE の UHT が MODULE_API を読み飛ばすのと同じ)。
        // 実際の型名は次のトークン。
        if (nameToken.Kind == TokenKind.Identifier && nameToken.Text.EndsWith("_API", StringComparison.Ordinal))
        {
            nameToken = Next();
        }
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
                throw Error(token, $"'{nameToken.Text}' has a reflection marker on a forward declaration. Put it on the definition.");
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
            Kind = kind,
            NamespaceStack = new List<string>(namespaceStack),
            Properties = new List<ReflectedProperty>(),
            BaseName = baseName,
            IsProduct = isProduct,
            HasCsWriter = hasCsWriter,
            HasCsReader = hasCsReader,
        };
        result.RequiredComponents.AddRange(requiredComponents);
        result.DisallowMultiple = disallowMultiple;
        result.AddComponentMenu = addComponentMenu;
        if (isProduct && baseName.Length > 0)
        {
            throw Error(marker, $"product struct '{nameToken.Text}' に基底は持てません(純 POD 宣言 = レイアウトの単一真実)");
        }

        // クラス本体。
        // メンバ関数のシグネチャ表(setter 規約の自動紐づけ用)。宣言の先頭からのトークンを
        // declPrefix に溜め、識別子の直後が '(' のときそこまでを戻り値型として確定させる。
        var memberFunctions = new List<MemberFunctionSignature>();
        var declPrefix = new List<string>();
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
                declPrefix.Clear();
                continue;
            }
            if (token.IsSymbol('}'))
            {
                --braceDepth;
                declPrefix.Clear();
                if (braceDepth < bodyDepth)
                {
                    break; // クラス終了。
                }
                continue;
            }

            if (braceDepth != bodyDepth)
            {
                continue;
            }
            if (token.Kind != TokenKind.Identifier)
            {
                // 宣言の区切り(';' とアクセス指定子の ':')でバッファを畳む。
                if (token.IsSymbol(';') || token.IsSymbol(':'))
                {
                    declPrefix.Clear();
                }
                else
                {
                    declPrefix.Add(token.Text);
                }
                continue;
            }

            // 多相クラス用(virtual あり)/ 値型用(virtual なし)のどちらでもよい。
            if (token.Is("ZEN_REFLECT_BODY") || token.Is("ZEN_REFLECT_BODY_VALUE"))
            {
                result.HasReflectBody = true;
                continue;
            }
            if (IsTypeMarker(token))
            {
                throw Error(token, "Nested reflection type markers are not supported. Move the type to top level.");
            }
            if (token.Is("ZNPROPERTY"))
            {
                List<string> rawAttributes = ParseAttributeList(token);
                // key=value 属性(Field = N = 永続 FieldId。AssetSystemV2 §3 / Alias = 旧名 = リネーム移行窓)と
                // bare フラグ(Transient 等)を分離する。Field/Alias は wire/schema 契約なので
                // C++ 生成コードのフラグ(ReflectedFieldFlags)には流さない。
                var attributes = new List<string>();
                var aliases = new List<string>();
                int? fieldId = null;
                string? explicitSetter = null;
                bool noSetter = false;
                string? editCondition = null;
                var editorMeta = new List<KeyValuePair<string, string>>();
                foreach (string attribute in rawAttributes)
                {
                    int equalsIndex = attribute.IndexOf('=');
                    if (equalsIndex < 0)
                    {
                        if (!KnownAttributes.Contains(attribute))
                        {
                            throw Error(token, $"未知の属性 '{attribute}' です(既知: {string.Join(", ", KnownAttributes)}, Field=N, Alias=旧名, Setter=関数名)");
                        }
                        // NoSetter は setter 規約の除外宣言(C++ のフラグには流さない)。
                        if (attribute == "NoSetter")
                        {
                            noSetter = true;
                            continue;
                        }
                        attributes.Add(attribute);
                        continue;
                    }

                    string key = attribute[..equalsIndex];
                    string value = attribute[(equalsIndex + 1)..];
                    if (key == "Alias")
                    {
                        // 旧フィールド名は元メンバ名なので識別子で書ける(文字列リテラル不要 = lexer は文字列を捨てる)。
                        if (value.Length == 0 || !(char.IsLetter(value[0]) || value[0] == '_')
                            || !value.All(c => char.IsLetterOrDigit(c) || c == '_'))
                        {
                            throw Error(token, $"Alias= の値 '{value}' が識別子ではありません(旧フィールド名を引用符なしで書きます)");
                        }
                        if (aliases.Contains(value))
                        {
                            throw Error(token, $"Alias={value} が重複しています");
                        }
                        aliases.Add(value);
                        continue;
                    }
                    if (key == "Setter")
                    {
                        // 規約(Set + フィールド名)から外れた setter の明示指定。
                        if (value.Length == 0 || !(char.IsLetter(value[0]) || value[0] == '_')
                            || !value.All(c => char.IsLetterOrDigit(c) || c == '_'))
                        {
                            throw Error(token, $"Setter= の値 '{value}' が識別子ではありません(メンバ関数名を引用符なしで書きます)");
                        }
                        if (explicitSetter != null)
                        {
                            throw Error(token, "Setter= が重複しています");
                        }
                        explicitSetter = value;
                        continue;
                    }
                    if (key == "EditCondition")
                    {
                        // 同じ型の bool フィールド名(識別子)。存在と型は型全体を読み終えてから照合する(宣言順に依存させない)。
                        if (value.Length == 0 || !(char.IsLetter(value[0]) || value[0] == '_')
                            || !value.All(c => char.IsLetterOrDigit(c) || c == '_'))
                        {
                            throw Error(token, $"EditCondition= の値 '{value}' が識別子ではありません(同じ型の bool フィールド名を引用符なしで書きます)");
                        }
                        if (editCondition != null)
                        {
                            throw Error(token, "EditCondition= が重複しています");
                        }
                        editCondition = value;
                        continue;
                    }
                    if (EditorMetaKeys.TryGetValue(key, out string[]? allowed))
                    {
                        if (!allowed.Contains(value))
                        {
                            throw Error(token, $"{key}= の値 '{value}' は使えません(既知: {string.Join(", ", allowed)})");
                        }
                        if (editorMeta.Any(m => m.Key == key))
                        {
                            throw Error(token, $"{key}= が重複しています");
                        }
                        editorMeta.Add(new KeyValuePair<string, string>(key, value));
                        continue;
                    }
                    if (key != "Field")
                    {
                        throw Error(token, $"未知の属性 '{key}=' です(値付き属性の既知: Field=N, Alias=旧名, Setter=関数名, EditCondition=bool フィールド名, "
                            + $"{string.Join(", ", EditorMetaKeys.Keys.Select(k => k + "=値"))})");
                    }
                    if (fieldId != null)
                    {
                        throw Error(token, "Field= が重複しています");
                    }
                    if (!TryParseInteger(value, out long parsed) || parsed <= 0 || parsed > int.MaxValue)
                    {
                        throw Error(token, $"Field= の値 '{value}' が正の整数リテラルではありません");
                    }
                    fieldId = (int)parsed;
                }

                if (noSetter && explicitSetter != null)
                {
                    throw Error(token, "NoSetter と Setter= は同時に付けられません");
                }
                (string fieldName, string typeText, bool isBitField) = ParseFieldDeclaration(token);
                if (isBitField && result.IsProduct)
                {
                    throw Error(token, "ZNSTRUCT(Product) にビットフィールドは置けません(wire レイアウトが処理系依存になります)");
                }
                if (attributes.Contains("InlineEditConditionToggle") && typeText != "bool")
                {
                    throw Error(token, $"InlineEditConditionToggle は bool フィールドにだけ付けられます('{fieldName}' は '{typeText}')");
                }
                if (attributes.Contains("FullMipResidency") && !typeText.Contains("TResourcePtr<", StringComparison.Ordinal))
                {
                    throw Error(token, $"FullMipResidency はリソース参照(TResourcePtr)にだけ付けられます('{fieldName}' は '{typeText}')");
                }
                if (attributes.Contains("FixedSlots")
                    && !typeText.StartsWith("TArray<", StringComparison.Ordinal)
                    && !typeText.StartsWith("std::vector<", StringComparison.Ordinal))
                {
                    throw Error(token, $"FixedSlots は動的配列(TArray / std::vector)にだけ付けられます('{fieldName}' は '{typeText}')");
                }
                if (editCondition == fieldName)
                {
                    throw Error(token, $"EditCondition が自分自身('{fieldName}')を指しています");
                }
                if (editorMeta.Any(m => m.Key == "ColorGradingMode") && typeText != "Vector4f")
                {
                    throw Error(token, $"ColorGradingMode は Vector4f(rgb + master)にだけ付けられます('{fieldName}' は '{typeText}')");
                }
                result.Properties.Add(new ReflectedProperty(
                    fieldName, attributes, fieldId, typeText, aliases, explicitSetter, noSetter, editCondition, token.Line, isBitField,
                    editorMeta.Count > 0 ? editorMeta : null));
                continue;
            }
            if (token.Is("ZNFUNCTION"))
            {
                List<string> attributes = ParseAttributeList(token);
                if (attributes.Count > 0)
                {
                    throw Error(token, $"ZNFUNCTION attribute '{attributes[0]}' is not supported.");
                }

                (string functionName, int depthDelta, MemberFunctionSignature signature) = ParseFunctionDeclaration(token);
                braceDepth += depthDelta; // 関数本体をこの場で消費した場合の深さ補正(常に0になるはずだが防御)。
                result.Functions.Add(functionName);
                memberFunctions.Add(signature); // ZNFUNCTION 付きの関数も setter 候補になり得る。
                declPrefix.Clear();
                continue;
            }

            // 通常のメンバ関数宣言(マーカー無し)。名前の直後が '(' のものだけを候補にする。
            // 引数リストだけ消費して抜ける —— 本体 '{' は次の反復で braceDepth が吸収する。
            if (PeekSymbol('('))
            {
                Next(); // '('
                List<string> parameterTypes = ParseParameterTypes(token);
                memberFunctions.Add(new MemberFunctionSignature(
                    token.Text, NormalizeTypeText(string.Concat(declPrefix)), parameterTypes, token.Line));
                declPrefix.Clear();
                continue;
            }
            declPrefix.Add(token.Text);
        }

        ResolveFieldSetters(result, memberFunctions);
        ValidateEditConditions(result);

        if (!result.HasReflectBody && !isProduct)
        {
            throw Error(marker, $"'{nameToken.Text}'にZEN_REFLECT_BODY();(値型は ZEN_REFLECT_BODY_VALUE();)がありません");
        }
        if (isProduct)
        {
            if (result.HasReflectBody)
            {
                throw Error(marker, $"product struct '{nameToken.Text}' に ZEN_REFLECT_BODY は不要です(reflection 対象ではない)");
            }
            // product は全フィールドに Field=N 必須(レイアウト契約の識別。tombstone 規約は型内一意性で担保)。
            foreach (ReflectedProperty property in result.Properties)
            {
                if (property.FieldId == null)
                {
                    throw Error(marker, $"product struct '{nameToken.Text}.{property.Name}' に Field=N がありません(product は必須)");
                }
            }
        }

        // Alias の型内衝突検証(fail-loud): 現行フィールド名との衝突・別フィールドの alias との衝突は
        // 読み手(エディタ)の解決が曖昧になるため生成時に落とす。
        var aliasOwners = new Dictionary<string, string>();
        var propertyNames = new HashSet<string>(result.Properties.Select(p => p.Name));
        foreach (ReflectedProperty property in result.Properties)
        {
            foreach (string alias in property.Aliases)
            {
                if (propertyNames.Contains(alias))
                {
                    throw Error(marker, $"'{nameToken.Text}.{property.Name}' の Alias={alias} が現行フィールド名と衝突しています");
                }
                if (aliasOwners.TryGetValue(alias, out string? owner))
                {
                    throw Error(marker, $"'{nameToken.Text}' で Alias={alias} が重複しています({owner} と {property.Name})");
                }
                aliasOwners[alias] = property.Name;
            }
        }

        // FieldId の型内一意性(tombstone 規約の機械検証。schema.json = 言語境界契約の前提)。
        var seenFieldIds = new Dictionary<int, string>();
        foreach (ReflectedProperty property in result.Properties)
        {
            if (property.FieldId is not { } id)
            {
                continue;
            }
            if (seenFieldIds.TryGetValue(id, out string? existing))
            {
                throw Error(marker, $"'{nameToken.Text}' で Field={id} が重複しています({existing} と {property.Name})");
            }
            seenFieldIds[id] = property.Name;
        }

        return result;
    }

    /** ZNENUM() の付いた enum 定義からエントリ名を拾う。値は生成C++側で評価する。 */
    private ReflectedType ParseReflectedEnum(Token marker, List<string> namespaceStack, ref int braceDepth)
    {
        List<string> attributes = ParseAttributeList(marker);
        if (attributes.Count > 0)
        {
            throw Error(marker, $"ZNENUM attribute '{attributes[0]}' is not supported.");
        }

        Token enumToken = Next();
        if (!enumToken.Is("enum"))
        {
            throw Error(enumToken, "ZNENUM() must be followed by an enum declaration.");
        }
        if (Peek().Is("class") || Peek().Is("struct"))
        {
            Next();
        }

        Token nameToken = Next();
        if (nameToken.Kind != TokenKind.Identifier)
        {
            throw Error(nameToken, "enum name could not be parsed.");
        }

        while (!PeekSymbol('{'))
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile || token.IsSymbol(';'))
            {
                throw Error(token, $"ZNENUM() attached to '{nameToken.Text}' must be placed on the enum definition.");
            }
        }
        Next();
        ++braceDepth;
        int bodyDepth = braceDepth;

        var result = new ReflectedType
        {
            HeaderPath = _filePath,
            Name = nameToken.Text,
            Kind = ReflectedTypeKind.Enum,
            NamespaceStack = new List<string>(namespaceStack),
            Properties = new List<ReflectedProperty>(),
        };

        // エントリ値も評価する(schema.json = 言語境界契約に数値が要る)。明示値は整数リテラル
        // (10進 / 0x16進 / 単項マイナス)のみ許可し、式(1 << 4 等)は制限文法どおりエラーにする。
        bool expectEntryName = true;
        long nextImpliedValue = 0;
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, $"'{nameToken.Text}' enum body is not closed.");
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
                    break;
                }
                continue;
            }
            if (braceDepth != bodyDepth)
            {
                continue;
            }
            if (token.IsSymbol(','))
            {
                expectEntryName = true;
                continue;
            }
            if (expectEntryName && token.Kind == TokenKind.Identifier)
            {
                long value = nextImpliedValue;
                if (PeekSymbol('='))
                {
                    Next(); // '='
                    bool negative = false;
                    if (PeekSymbol('-'))
                    {
                        Next();
                        negative = true;
                    }
                    Token valueToken = Next();
                    if (valueToken.Kind != TokenKind.Number || !TryParseInteger(valueToken.Text, out long literal))
                    {
                        throw Error(valueToken,
                            $"enum '{nameToken.Text}::{token.Text}' の値は整数リテラルのみ対応です(式は不可)");
                    }
                    value = negative ? -literal : literal;
                }
                result.EnumEntries.Add(new ReflectedEnumEntry(token.Text, value));
                nextImpliedValue = value + 1;
                expectEntryName = false;
            }
        }

        return result;
    }

    /** 整数リテラル(10進 / 0x16進。C++ サフィックスは u/U/l/L を許容)をパースする。 */
    private static bool TryParseInteger(string text, out long value)
    {
        string trimmed = text.TrimEnd('u', 'U', 'l', 'L');
        if (trimmed.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
        {
            return long.TryParse(trimmed[2..], System.Globalization.NumberStyles.HexNumber, null, out value);
        }
        return long.TryParse(trimmed, out value);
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
     * ZNPROPERTY(...)の直後のメンバ宣言からフィールド名と型テキストを取り出す。
     * フィールド名 = 初期化子('{' '=' '[')または';'の直前の識別子。型テキスト = その前の
     * トークン連結(例: "uint32_t" / "ProductSpan<MaterialProductTexture>")— product のレイアウト
     * 計算(ProductLayout)が既知型表と照合する。
     * テンプレート引数内のカンマと区別するため山括弧の深さを追跡し、
     * トップレベルのカンマ(int a, b;)は複数宣言子としてエラーにする。
     * ビットフィールドは `bool name : 1` だけ対応(':' が '::' でなければビットフィールドの幅指定)。
     */
    private (string Name, string TypeText, bool IsBitField) ParseFieldDeclaration(Token marker)
    {
        string lastIdentifier = "";
        string fieldName = "";
        bool isBitField = false;
        int braceDepth = 0;
        int parenDepth = 0;
        int angleDepth = 0;
        var declTokens = new List<string>(); // フィールド名確定までの生トークン(型再構成用)

        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "ZNPROPERTYの次の宣言が';'で終わっていません");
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
                    throw Error(marker, "ZNPROPERTYの次の宣言からフィールド名が読み取れません");
                }
                string typeText = BuildTypeText(declTokens, fieldName);
                if (isBitField && typeText != "bool")
                {
                    throw Error(marker, $"ビットフィールド '{fieldName}' の型が '{typeText}' です。ZNPROPERTY を付けられるビットフィールドは bool : 1 だけです");
                }
                return (fieldName, typeText, isBitField);
            }

            if (token.IsSymbol(',') && atTopLevel)
            {
                throw Error(token, "1つのZNPROPERTYに複数の宣言子(int a, b; の形)は付けられません。1フィールドずつ宣言してください");
            }

            if (token.IsSymbol(':') && atTopLevel && fieldName.Length == 0)
            {
                if (PeekSymbol(':'))
                {
                    // '::'(名前空間修飾)。2 文字ぶんを型テキストへ積んで先へ進む。
                    declTokens.Add(":");
                    declTokens.Add(":");
                    Next();
                    continue;
                }
                // ビットフィールドの幅指定。直前の識別子がフィールド名で、幅は 1 だけ許す。
                fieldName = lastIdentifier;
                isBitField = true;
                Token width = Next();
                if (width.Kind != TokenKind.Number || width.Text != "1")
                {
                    throw Error(width, $"ビットフィールド '{fieldName}' の幅が '{width.Text}' です。ZNPROPERTY を付けられるビットフィールドは bool : 1 だけです");
                }
                continue;
            }

            if ((token.IsSymbol('{') || token.IsSymbol('=') || token.IsSymbol('[')) && atTopLevel && fieldName.Length == 0)
            {
                fieldName = lastIdentifier; // 初期化子の開始。直前の識別子がフィールド名。
            }

            if (token.IsSymbol('(') && atTopLevel && fieldName.Length == 0)
            {
                throw Error(token, "ZNPROPERTYは関数・丸括弧初期化には付けられません(初期化は{}を使い、関数型フィールドはリフレクション非対応です)");
            }

            if (fieldName.Length == 0)
            {
                declTokens.Add(token.Text);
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

    /** 宣言トークン列からフィールド名(末尾)を除いた連結 = 型テキスト。 */
    private static string BuildTypeText(List<string> declTokens, string fieldName)
    {
        int nameIndex = declTokens.LastIndexOf(fieldName);
        IEnumerable<string> typeTokens = nameIndex >= 0 ? declTokens.Take(nameIndex) : declTokens;
        return string.Concat(typeTokens);
    }

    /**
     * ZNFUNCTION(...)の直後のメンバ関数宣言から関数名を取り出す。
     * 関数名 = 最初の'('の直前の識別子。宣言(;)と定義({...})の両方に対応する。
     * 戻り値の深さ補正は、本体を消費した場合も結果的に0になる(開きと閉じを両方消費するため)。
     */
    private (string Name, int DepthDelta, MemberFunctionSignature Signature) ParseFunctionDeclaration(Token marker)
    {
        string lastIdentifier = "";
        int angleDepth = 0;
        var returnTokens = new List<string>(); // 名前より前 = 戻り値型(setter 規約の照合に使う)

        // 名前の特定: 最初のトップレベル'('の直前の識別子。
        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "ZNFUNCTIONの次の関数宣言が読み取れません");
            }
            if (token.IsSymbol(';') || token.IsSymbol('{'))
            {
                throw Error(marker, "ZNFUNCTIONの次の宣言が関数ではありません(フィールドにはZNPROPERTYを使ってください)");
            }
            if (token.IsSymbol('<')) { ++angleDepth; continue; }
            if (token.IsSymbol('>') && angleDepth > 0) { --angleDepth; continue; }
            if (token.IsSymbol('(') && angleDepth == 0)
            {
                break;
            }
            if (token.Kind == TokenKind.Identifier)
            {
                if (lastIdentifier.Length > 0)
                {
                    returnTokens.Add(lastIdentifier);
                }
                lastIdentifier = token.Text;
            }
        }
        if (lastIdentifier.Length == 0)
        {
            throw Error(marker, "ZNFUNCTIONの関数名が読み取れません");
        }
        if (lastIdentifier == "operator")
        {
            throw Error(marker, "演算子オーバーロードはリフレクション非対応です");
        }

        // 引数リスト('(' は上のループが消費済み)。
        List<string> parameterTypes = ParseParameterTypes(marker);
        var signature = new MemberFunctionSignature(
            lastIdentifier, NormalizeTypeText(string.Concat(returnTokens)), parameterTypes, marker.Line);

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
                return (lastIdentifier, 0, signature);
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
                return (lastIdentifier, 0, signature);
            }
            // const / noexcept / override / 末尾戻り値型などは読み飛ばす。
        }
    }

    //------------------------------------------------------------------
    // setter 規約(フィールド → 書き込み口の自動紐づけ)
    //------------------------------------------------------------------

    /**
     * '(' の直後から対応する ')' までを消費し、トップレベルのカンマで区切った各引数の
     * 「型テキスト」を返す(引数名と既定値は落とす)。
     */
    private List<string> ParseParameterTypes(Token marker)
    {
        var parameters = new List<string>();
        var current = new List<Token>();
        int parenDepth = 1;
        int angleDepth = 0;
        int braceDepth = 0;

        while (true)
        {
            Token token = Next();
            if (token.Kind == TokenKind.EndOfFile)
            {
                throw Error(marker, "引数リストが閉じていません");
            }
            if (token.IsSymbol(')'))
            {
                --parenDepth;
                if (parenDepth == 0)
                {
                    Flush();
                    break;
                }
            }
            else if (token.IsSymbol('(')) { ++parenDepth; }
            else if (token.IsSymbol('<')) { ++angleDepth; }
            else if (token.IsSymbol('>') && angleDepth > 0) { --angleDepth; }
            else if (token.IsSymbol('{')) { ++braceDepth; }
            else if (token.IsSymbol('}') && braceDepth > 0) { --braceDepth; }
            else if (token.IsSymbol(',') && parenDepth == 1 && angleDepth == 0 && braceDepth == 0)
            {
                Flush();
                continue;
            }
            current.Add(token);
        }
        return parameters;

        void Flush()
        {
            if (current.Count > 0)
            {
                parameters.Add(BuildParameterTypeText(current));
                current.Clear();
            }
        }
    }

    /** 引数のトークン列 → 照合用の型テキスト(既定値と引数名を落として正規化)。 */
    private static string BuildParameterTypeText(List<Token> tokens)
    {
        int equalsIndex = tokens.FindIndex(t => t.IsSymbol('='));
        List<Token> declaration = equalsIndex >= 0 ? tokens.GetRange(0, equalsIndex) : tokens;
        // 末尾の識別子は引数名(省略可能)。落とすと空になる場合は型そのものなので残す。
        if (declaration.Count > 1 && declaration[^1].Kind == TokenKind.Identifier)
        {
            declaration = declaration.GetRange(0, declaration.Count - 1);
        }
        return NormalizeTypeText(string.Concat(declaration.Select(t => t.Text)));
    }

    /**
     * 型テキストの照合用正規化。const と参照を落とす = 値渡し `void SetX(T)` と
     * const 参照渡し `void SetX(const T&)` を同一視する(呼び出し側から見て等価なため)。
     */
    private static string NormalizeTypeText(string text)
    {
        string normalized = text.Replace(" ", "").Replace("	", "").Replace("&", "");
        while (normalized.StartsWith("const", StringComparison.Ordinal))
        {
            normalized = normalized["const".Length..];
        }
        return normalized;
    }

    /** フィールド名 → 規約上の setter 名(`_intensity` → `SetIntensity`)。 */
    private static string DeriveSetterName(string fieldName)
    {
        string bare = fieldName.TrimStart('_');
        return bare.Length == 0 ? "" : "Set" + char.ToUpperInvariant(bare[0]) + bare[1..];
    }

    /**
     * 各フィールドへ「正しい書き込み口」(setter)を紐づける。
     *
     * 型消去の書き手(シーケンサー・スクリプト・エディタの適用側)は fieldId と生バイトしか持たないため、
     * setter の存在を人間の注意で伝えることができない —— ここで宣言と同じヘッダから機械的に拾い、
     * ReflectedField のメタデータとして運ぶ。**通すかどうかを決めるのは呼び出し側**(ライブ編集は通す /
     * ロードは直書き+PostLoad)であって、紐づけ自体は副作用を持たない。
     *
     * 名前が規約に一致したのにシグネチャが合わない場合は**黙って直書きへ落とさずエラー**にする。
     * UE が実行時 FindFunction("Set"+名前) で探して見つからなければ直書き、という設計で
     * 「エディタでは効くが実行時に効かない」を量産した失敗の再発防止。
     * 逃げ道は ZNPROPERTY(Setter = 別名) と ZNPROPERTY(NoSetter)。
     */
    /** EditCondition の参照先が同じ型の ZNPROPERTY bool であることを照合する(基底のフィールドは対象外 = 同じ型に限る)。 */
    private void ValidateEditConditions(ReflectedType type)
    {
        foreach (ReflectedProperty property in type.Properties)
        {
            if (property.EditCondition == null)
            {
                continue;
            }
            ReflectedProperty? condition = type.Properties.FirstOrDefault(p => p.Name == property.EditCondition);
            if (condition == null)
            {
                throw new ParseException(type.HeaderPath, property.Line,
                    $"'{property.Name}' の EditCondition='{property.EditCondition}' に対応する ZNPROPERTY が型 '{type.Name}' にありません");
            }
            if (condition.TypeText != "bool")
            {
                throw new ParseException(type.HeaderPath, property.Line,
                    $"'{property.Name}' の EditCondition='{property.EditCondition}' は bool ではありません('{condition.TypeText}')");
            }
        }
    }

    private void ResolveFieldSetters(ReflectedType type, List<MemberFunctionSignature> memberFunctions)
    {
        if (type.IsProduct)
        {
            return; // product は純 POD 宣言(メンバ関数を持たない)。
        }

        for (int i = 0; i < type.Properties.Count; ++i)
        {
            ReflectedProperty property = type.Properties[i];
            if (property.NoSetter)
            {
                continue;
            }

            bool isExplicit = property.SetterName != null;
            string setterName = property.SetterName ?? DeriveSetterName(property.Name);
            if (setterName.Length == 0)
            {
                continue;
            }

            List<MemberFunctionSignature> candidates =
                memberFunctions.Where(f => f.Name == setterName).ToList();
            if (candidates.Count == 0)
            {
                if (isExplicit)
                {
                    throw new ParseException(_filePath, property.Line,
                        $"Setter = {setterName} がクラス '{type.Name}' に見つかりません");
                }
                continue; // 規約由来: setter を持たないフィールドは直書きのまま(大多数)。
            }

            if (isExplicit)
            {
                // 明示指定は作者の言明として信頼する(規約から外れた形 —— String フィールドに対する
                // SetText(StringView) のような広い引数型 —— を通すための逃げ道)。呼べるかどうかは
                // 生成された ZEN_REFLECT_FIELD_SETTER のサンクがコンパイラで検証する。
                type.Properties[i] = property with { SetterName = setterName };
                continue;
            }

            // 一致の条件は「引数が 1 つ」だけ。引数の**型**は照合しない —— 生成される
            // ZEN_REFLECT_FIELD_SETTER のサンクがフィールドの実型で呼ぶので、呼べるかどうかは
            // コンパイラが必ず検証する。ここで型テキストまで一致を求めると、String フィールドに対する
            // SetText(StringView) のような**正しいビュー型の setter**を弾いてしまい、
            // 規約で済ませるはずの場所に注釈を生やすことになる(UE の UPROPERTY(Setter) と同じ轍)。
            MemberFunctionSignature? matched = candidates.FirstOrDefault(f => f.ParameterTypes.Count == 1);
            if (matched == null)
            {
                MemberFunctionSignature first = candidates[0];
                string actual = first.ParameterTypes.Count == 0
                    ? "(引数なし)"
                    : string.Join(", ", first.ParameterTypes);
                throw new ParseException(_filePath, property.Line,
                    $"'{type.Name}.{property.Name}' に対して規約名 '{setterName}' が見つかりましたが、" +
                    $"引数が 1 つではありません(引数 {actual})。型消去の書き込み(シーケンサー等)が" +
                    "黙って直書きへ落ちるのを防ぐため、1 引数の setter にするか、" +
                    "ZNPROPERTY(Setter = 別名) / ZNPROPERTY(NoSetter) を付けてください");
            }

            type.Properties[i] = property with { SetterName = matched.Name };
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
