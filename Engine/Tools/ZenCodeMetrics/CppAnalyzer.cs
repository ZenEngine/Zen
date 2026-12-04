using System.Text;

namespace ZenCodeMetrics;

internal sealed record FunctionInfo(string Name, int StartLine, int EndLine)
{
    public int Lines => EndLine - StartLine + 1;
}

/// <summary>Type = 名前より前のトークン(`zen` `::` `ConsoleCommand` など)。登録用の型を数えない設定に使う。</summary>
internal sealed record GlobalInfo(string Name, int Line, IReadOnlyList<string> Type);

/// <summary>1 ファイルの計測結果。Parsed が false のとき Functions / Globals は空(波括弧の対応が取れなかった)。</summary>
internal sealed class FileMetrics
{
    public int Lines;
    public int Includes;
    public bool Parsed = true;
    public string? ParseError;
    public List<FunctionInfo> Functions = [];
    public List<GlobalInfo> Globals = [];

    public FunctionInfo? LongestFunction => Functions.Count == 0 ? null : Functions.MaxBy(f => f.Lines);
}

/// <summary>
/// C++ ソースを構文解析なしで計測する。コメント・文字列・プリプロセッサ行を空白にしてから波括弧を数え、
/// 名前空間 / 型のスコープに現れる「関数本体」と「書き換えられる変数の定義」を拾う。
/// 完全ではない(括弧を隠すマクロには弱い)。対応が取れなかったファイルは Parsed = false で返し、数値を出さない。
/// </summary>
internal static class CppAnalyzer
{
    public static FileMetrics Analyze(byte[] bytes)
    {
        var m = new FileMetrics { Lines = CountLines(bytes) };
        // BOM を残すと 1 行目の `#include` がプリプロセッサ行に見えなくなる。
        ReadOnlySpan<byte> body = bytes.AsSpan().StartsWith(Encoding.UTF8.Preamble) ? bytes.AsSpan(3) : bytes;
        string text = Encoding.UTF8.GetString(body);
        m.Includes = CountIncludes(text);

        char[] code;
        try
        {
            code = Blank(text);
        }
        catch (FormatException e)
        {
            m.Parsed = false;
            m.ParseError = e.Message;
            return m;
        }

        string? error = ScanScopes(code, m);
        if (error is not null)
        {
            m.Parsed = false;
            m.ParseError = error;
            m.Functions.Clear();
            m.Globals.Clear();
        }
        return m;
    }

    // 改行 (LF) の数 + 末尾が改行で終わらない場合の最終行。空ファイルは 0 行。
    public static int CountLines(ReadOnlySpan<byte> bytes)
    {
        if (bytes.IsEmpty) return 0;
        int lines = bytes.Count((byte)'\n');
        return bytes[^1] == (byte)'\n' ? lines : lines + 1;
    }

    private static int CountIncludes(string text)
    {
        // コメントを先に空白にする(コメントの中の `#include` の例を数えない・`/* 説明 */ #include` を数え落とさない)。
        text = BlankComments(text);
        int count = 0;
        foreach (ReadOnlySpan<char> raw in text.AsSpan().EnumerateLines())
        {
            ReadOnlySpan<char> line = raw.TrimStart();
            if (line.IsEmpty || line[0] != '#') continue;
            line = line[1..].TrimStart();
            if (line.StartsWith("include") && (line.Length == 7 || !IsIdentChar(line[7]))) count++;
        }
        return count;
    }

    // `//` と `/* */` のコメントを空白にする(改行は保つ)。文字列・文字リテラルの中の `//` はコメントではない。
    private static string BlankComments(string text)
    {
        char[] a = text.ToCharArray();
        int i = 0;
        while (i < a.Length)
        {
            char c = a[i];
            if (c == '/' && i + 1 < a.Length && a[i + 1] == '/')
            {
                while (i < a.Length && a[i] != '\n') a[i++] = ' ';
            }
            else if (c == '/' && i + 1 < a.Length && a[i + 1] == '*')
            {
                a[i++] = ' ';
                a[i++] = ' ';
                while (i < a.Length && !(a[i] == '*' && i + 1 < a.Length && a[i + 1] == '/'))
                {
                    if (a[i] != '\n') a[i] = ' ';
                    i++;
                }
                if (i < a.Length) { a[i++] = ' '; a[i++] = ' '; }
            }
            else if (c == '"' || c == '\'')
            {
                // 行をまたがない(閉じていなければ行末まで。生文字列の中身は厳密には追わない)。
                i++;
                while (i < a.Length && a[i] != c && a[i] != '\n')
                {
                    if (a[i] == '\\' && i + 1 < a.Length && a[i + 1] != '\n') i++;
                    i++;
                }
                if (i < a.Length && a[i] == c) i++;
            }
            else
            {
                i++;
            }
        }
        return new string(a);
    }

    private static bool IsIdentStart(char c) => char.IsAsciiLetter(c) || c == '_';
    private static bool IsIdentChar(char c) => char.IsAsciiLetterOrDigit(c) || c == '_';

    // ---- 1) コメント・文字列・文字リテラル・プリプロセッサ行を空白にする(改行は保つ = 行番号が変わらない)----

    private sealed class Conditional
    {
        public bool ParentSkipping; // 外側が読み飛ばし中(この #if の枝はすべて読み飛ばす)
        public bool AnyTaken;       // どれかの枝を採用済み
        public bool Active;         // 今の枝を読むか
    }

    private static char[] Blank(string text)
    {
        char[] o = text.ToCharArray();
        int n = o.Length;
        var conditionals = new Stack<Conditional>();
        bool skipping = false;   // #else / #elif の枝(最初の枝だけを数える)
        bool lineStart = true;   // 行頭から空白しか出ていない
        int i = 0;

        void Erase(int from, int to)
        {
            for (int k = from; k < to; k++)
                if (o[k] != '\n') o[k] = ' ';
        }

        while (i < n)
        {
            char c = o[i];
            if (c == '\n') { lineStart = true; i++; continue; }
            if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }

            if (lineStart && c == '#')
            {
                int end = i;
                while (end < n)
                {
                    if (o[end] == '\n')
                    {
                        int back = end - 1;
                        if (back >= i && o[back] == '\r') back--;
                        if (back >= i && o[back] == '\\') { end++; continue; } // 行継続
                        break;
                    }
                    end++;
                }
                HandleDirective(text.AsSpan(i + 1, end - i - 1), conditionals);
                skipping = conditionals.Count > 0 && !conditionals.Peek().Active;
                Erase(i, end);
                i = end;
                continue;
            }
            lineStart = false;

            if (c == '/' && i + 1 < n && o[i + 1] == '/')
            {
                int end = i;
                while (end < n && o[end] != '\n') end++;
                Erase(i, end);
                i = end;
                continue;
            }
            if (c == '/' && i + 1 < n && o[i + 1] == '*')
            {
                int end = text.IndexOf("*/", i + 2, StringComparison.Ordinal);
                end = end < 0 ? n : end + 2;
                Erase(i, end);
                i = end;
                continue;
            }
            if (skipping)
            {
                o[i++] = ' ';
                continue;
            }
            if (c == '"')
            {
                int end = IsRawStringPrefix(text, i) ? SkipRawString(text, i) : SkipQuoted(text, i, '"');
                Erase(i, end);
                i = end;
                continue;
            }
            if (c == '\'')
            {
                if (IsDigitSeparator(text, i)) { i++; continue; }
                int end = SkipQuoted(text, i, '\'');
                Erase(i, end);
                i = end;
                continue;
            }
            i++;
        }

        if (conditionals.Count != 0) throw new FormatException("#if と #endif の対応が取れません");
        return o;
    }

    private static void HandleDirective(ReadOnlySpan<char> body, Stack<Conditional> stack)
    {
        body = body.TrimStart();
        int len = 0;
        while (len < body.Length && char.IsAsciiLetter(body[len])) len++;
        ReadOnlySpan<char> name = body[..len];
        ReadOnlySpan<char> rest = body[len..].Trim();

        if (name is "if" or "ifdef" or "ifndef")
        {
            bool parentSkipping = stack.Count > 0 && !stack.Peek().Active;
            // `#if 0` は無効化されたコードなので読まず、#else 側を読む。
            bool taken = !parentSkipping && !(name is "if" && rest is "0");
            stack.Push(new Conditional { ParentSkipping = parentSkipping, AnyTaken = taken, Active = taken });
        }
        else if (name is "elif" or "else" or "elifdef" or "elifndef")
        {
            if (stack.Count == 0) throw new FormatException("#if の無い #else / #elif があります");
            Conditional top = stack.Peek();
            if (top.ParentSkipping || top.AnyTaken)
            {
                top.Active = false;
            }
            else
            {
                top.Active = true;
                top.AnyTaken = true;
            }
        }
        else if (name is "endif")
        {
            if (stack.Count == 0) throw new FormatException("#if の無い #endif があります");
            stack.Pop();
        }
    }

    // R"delim( ... )delim" の先頭の `"` か(直前が R で、その前が識別子の続きでない。u8R / LR などの接頭辞は許す)。
    private static bool IsRawStringPrefix(string s, int quote)
    {
        if (quote == 0 || s[quote - 1] != 'R') return false;
        int k = quote - 2;
        int prefix = 0;
        while (k >= 0 && IsIdentChar(s[k])) { k--; prefix++; }
        if (prefix == 0) return true;
        string p = s.Substring(k + 1, prefix);
        return p is "u8" or "u" or "U" or "L";
    }

    private static int SkipRawString(string s, int quote)
    {
        int open = s.IndexOf('(', quote + 1);
        if (open < 0) return s.Length;
        string terminator = ")" + s.Substring(quote + 1, open - quote - 1) + "\"";
        int end = s.IndexOf(terminator, open + 1, StringComparison.Ordinal);
        return end < 0 ? s.Length : end + terminator.Length;
    }

    private static int SkipQuoted(string s, int quote, char q)
    {
        int i = quote + 1;
        while (i < s.Length)
        {
            char c = s[i];
            if (c == '\\') { i += 2; continue; }
            if (c == q) return i + 1;
            if (c == '\n') return i; // 閉じていない(壊れた入力)。行末で打ち切る
            i++;
        }
        return s.Length;
    }

    // 1'000'000 の `'`(数値の桁区切り)か。直前までの英数字の並びが数字で始まっていれば数値の途中。
    private static bool IsDigitSeparator(string s, int quote)
    {
        if (quote == 0 || quote + 1 >= s.Length) return false;
        if (!char.IsAsciiHexDigit(s[quote - 1]) || !char.IsAsciiHexDigit(s[quote + 1])) return false;
        int k = quote - 1;
        while (k >= 0 && (IsIdentChar(s[k]) || s[k] == '\'')) k--;
        return char.IsAsciiDigit(s[k + 1]);
    }

    // ---- 2) 波括弧のスコープを追い、関数本体と変数定義を拾う ----

    private enum ScopeKind { Namespace, Type, Function, Block, Init }

    private readonly record struct Token(string Text, int Line, int Depth)
    {
        public bool IsIdent => IsIdentStart(Text[0]);
        public bool Is(string s) => Text == s;
    }

    private sealed class Scope(ScopeKind kind, int parenBase)
    {
        public readonly ScopeKind Kind = kind;
        public readonly int ParenBase = parenBase;
        public readonly List<Token> Statement = [];
        public string FunctionName = "";
        public int StartLine;

        public bool IsDeclarative => Kind is ScopeKind.Namespace or ScopeKind.Type;
    }

    private const string InitMarker = "{}";

    private static string? ScanScopes(char[] code, FileMetrics m)
    {
        var stack = new Stack<Scope>();
        stack.Push(new Scope(ScopeKind.Namespace, 0));
        int nonNamespace = 0;
        int paren = 0;
        int line = 1;
        int n = code.Length;
        int i = 0;

        while (i < n)
        {
            char c = code[i];
            if (c == '\n') { line++; i++; continue; }
            if (char.IsWhiteSpace(c)) { i++; continue; }

            Scope top = stack.Peek();
            string text;
            if (IsIdentStart(c))
            {
                int end = i + 1;
                while (end < n && IsIdentChar(code[end])) end++;
                text = new string(code, i, end - i);
                i = end;
            }
            else if (char.IsAsciiDigit(c))
            {
                int end = i + 1;
                while (end < n && (IsIdentChar(code[end]) || code[end] == '.' || code[end] == '\'')) end++;
                text = "0";
                i = end;
            }
            else if (c == ':' && i + 1 < n && code[i + 1] == ':') { text = "::"; i += 2; }
            else if (c == '-' && i + 1 < n && code[i + 1] == '>') { text = "->"; i += 2; }
            else { text = c.ToString(); i++; }

            switch (text)
            {
                case "(":
                    if (top.IsDeclarative) top.Statement.Add(new Token(text, line, paren - top.ParenBase));
                    paren++;
                    continue;
                case ")":
                    if (paren > top.ParenBase) paren--;
                    if (top.IsDeclarative) top.Statement.Add(new Token(text, line, paren - top.ParenBase));
                    continue;
                case "{":
                {
                    Scope opened = Open(top, paren, line);
                    stack.Push(opened);
                    if (opened.Kind != ScopeKind.Namespace) nonNamespace++;
                    continue;
                }
                case "}":
                {
                    if (stack.Count == 1) return $"{line} 行: 対応する `{{` の無い `}}` があります";
                    Scope closed = stack.Pop();
                    paren = closed.ParenBase;
                    if (closed.Kind != ScopeKind.Namespace) nonNamespace--;
                    if (closed.Kind == ScopeKind.Function)
                        m.Functions.Add(new FunctionInfo(closed.FunctionName, closed.StartLine, line));
                    Scope parent = stack.Peek();
                    // 初期化子の `}` の後は同じ文が続く(`int a[]{1, 2}, b;` / コンストラクタの初期化リスト)。
                    if (parent.IsDeclarative && closed.Kind != ScopeKind.Init) parent.Statement.Clear();
                    continue;
                }
                case ";":
                    if (top.IsDeclarative && paren == top.ParenBase)
                    {
                        if (nonNamespace == 0) m.Globals.AddRange(GetGlobals(top.Statement));
                        top.Statement.Clear();
                    }
                    continue;
            }

            if (top.IsDeclarative) top.Statement.Add(new Token(text, line, paren - top.ParenBase));
        }

        return stack.Count == 1 ? null : $"ファイル末尾で `{{` が {stack.Count - 1} 個閉じていません";
    }

    private static Scope Open(Scope top, int paren, int line)
    {
        if (!top.IsDeclarative) return new Scope(ScopeKind.Block, paren);

        if (paren > top.ParenBase)
        {
            // 引数の中の `{`(ラムダや波括弧初期化)。文は続く。
            top.Statement.Add(new Token(InitMarker, line, paren - top.ParenBase));
            return new Scope(ScopeKind.Init, paren);
        }

        List<Token> s = StripPrefix(top.Statement);
        ScopeKind kind = Classify(s);
        if (kind == ScopeKind.Init)
        {
            top.Statement.Add(new Token(InitMarker, line, 0));
            return new Scope(ScopeKind.Init, paren);
        }

        var scope = new Scope(kind, paren);
        if (kind == ScopeKind.Function)
        {
            scope.FunctionName = FunctionName(s);
            scope.StartLine = s[0].Line;
        }
        top.Statement.Clear();
        return scope;
    }

    private static readonly HashSet<string> TypeSpecifiers =
        ["typedef", "static", "inline", "constexpr", "const", "friend", "export", "extern", "volatile"];

    private static readonly HashSet<string> NotFunctionNames =
        ["if", "for", "while", "switch", "catch", "return", "sizeof", "do", "else"];

    // 属性 [[...]]、template<...>、アクセス指定(public: など)を文の先頭から取り除く。
    private static List<Token> StripPrefix(List<Token> s)
    {
        int i = 0;
        while (i < s.Count)
        {
            if (i + 1 < s.Count && s[i].Is("[") && s[i + 1].Is("["))
            {
                int k = i + 2;
                while (k + 1 < s.Count && !(s[k].Is("]") && s[k + 1].Is("]"))) k++;
                i = Math.Min(k + 2, s.Count);
                continue;
            }
            if (s[i].Is("template") && i + 1 < s.Count && s[i + 1].Is("<"))
            {
                int depth = 0;
                int k = i + 1;
                for (; k < s.Count; k++)
                {
                    if (s[k].Is("<")) depth++;
                    else if (s[k].Is(">") && --depth == 0) break;
                }
                i = Math.Min(k + 1, s.Count);
                continue;
            }
            if (i + 1 < s.Count && s[i + 1].Is(":") && s[i].Text is "public" or "private" or "protected")
            {
                i += 2;
                continue;
            }
            // 宣言の前に置く注釈マクロ(`ZNCLASS() class Foo`、`ZNPROPERTY(...) int32_t _a`)。後ろに宣言が続くときだけ外す
            // (`TEST_F(Suite, Name) {` のように、それ自体が関数の頭になるマクロは残す)。
            if (i + 1 < s.Count && s[i].Depth == 0 && IsMacroName(s[i].Text) && s[i + 1].Is("("))
            {
                int close = s.FindIndex(i + 1, t => t.Depth == s[i].Depth && t.Is(")"));
                if (close >= 0 && close + 1 < s.Count && (s[close + 1].IsIdent || s[close + 1].Is("[")))
                {
                    i = close + 1;
                    continue;
                }
            }
            break;
        }
        return i == 0 ? s : s.GetRange(i, s.Count - i);
    }

    private static bool IsMacroName(string name) =>
        name.Length > 1 && name.All(ch => char.IsAsciiLetterUpper(ch) || char.IsAsciiDigit(ch) || ch == '_');

    private static ScopeKind Classify(List<Token> s)
    {
        if (s.Count == 0) return ScopeKind.Block;
        if (s[0].Is("namespace") || (s.Count > 1 && s[0].Is("inline") && s[1].Is("namespace"))) return ScopeKind.Namespace;
        if (s.Count == 1 && s[0].Is("extern")) return ScopeKind.Namespace; // extern "C" {

        int first = 0;
        while (first < s.Count && TypeSpecifiers.Contains(s[first].Text)) first++;
        if (first < s.Count && s[first].Text is "class" or "struct" or "union" or "enum") return ScopeKind.Type;

        int open = s.FindIndex(t => t.Depth == 0 && t.Is("("));
        bool hasOperator = s.Exists(t => t.Depth == 0 && t.Is("operator"));
        int assign = hasOperator ? -1 : s.FindIndex(t => t.Depth == 0 && t.Is("="));
        if (assign >= 0 && (open < 0 || assign < open)) return ScopeKind.Init;

        Token last = s[^1];
        if (open >= 0)
        {
            // コンストラクタの初期化リストの `_member{...}`: 引数の `)` より後に単独の `:` があり、`{` の直前が名前。
            int close = s.FindIndex(open, t => t.Depth == 0 && t.Is(")"));
            bool inInitializerList = close >= 0 && s.FindIndex(close, t => t.Depth == 0 && t.Is(":")) >= 0;
            if (inInitializerList && (last.IsIdent || last.Is(">"))) return ScopeKind.Init;
            string name = FunctionName(s);
            // 名前の取れない `(`(`InplaceFunction<void(int)> _callback{}` の型引数など)で終わりが名前なら、変数の初期化子。
            if (name == "?" && last.IsIdent) return ScopeKind.Init;
            return NotFunctionNames.Contains(name) ? ScopeKind.Block : ScopeKind.Function;
        }

        return last.IsIdent || last.Is(">") || last.Is("]") ? ScopeKind.Init : ScopeKind.Block;
    }

    private static readonly HashSet<string> NotCallees = ["noexcept", "requires", "alignas", "decltype", "__declspec", "throw"];

    private static string FunctionName(List<Token> s)
    {
        // 初期化リストより前だけを見る(`Foo::Foo(int a) : _a(a) {` の `_a(` を名前にしない)。
        int firstOpen = s.FindIndex(t => t.Depth == 0 && t.Is("("));
        int limit = s.Count;
        if (firstOpen >= 0)
        {
            int colon = s.FindIndex(firstOpen, t => t.Depth == 0 && t.Is(":"));
            if (colon >= 0) limit = colon;
        }

        int operatorIndex = s.FindIndex(t => t.Depth == 0 && t.Is("operator"));
        if (operatorIndex >= 0 && operatorIndex < limit)
        {
            int operatorOpen = s.FindIndex(operatorIndex, t => t.Depth == 0 && t.Is("("));
            return Join(s, QualifierStart(s, operatorIndex), operatorOpen < 0 ? operatorIndex + 1 : operatorOpen);
        }

        // 山括弧の中の `(`(`InplaceFunction<void(int32_t)>` の型引数)は関数の引数ではない。
        var angle = new int[limit];
        int angleDepth = 0;
        for (int k = 0; k < limit; k++)
        {
            angle[k] = angleDepth;
            if (s[k].Depth != 0) continue;
            if (s[k].Is("<")) angleDepth++;
            else if (s[k].Is(">") && angleDepth > 0) angleDepth--;
        }

        int open = -1;
        for (int k = limit - 1; k >= 1; k--)
        {
            if (s[k].Depth != 0 || !s[k].Is("(") || angle[k] != 0) continue;
            Token before = s[k - 1];
            if (NotCallees.Contains(before.Text)) continue;
            if (before.IsIdent || before.Is(")") || before.Is(">")) { open = k; break; }
        }
        if (open < 0 || !s[open - 1].IsIdent) return "?";

        int start = QualifierStart(s, open - 1);
        string name = Join(s, start, open);
        // TEST_F(Suite, Name) のようなマクロは引数まで含めて名前にする(どのテストかが分かるように)。
        if (start == 0 && open == 1 && IsMacroName(name))
        {
            int close = s.FindIndex(open, t => t.Depth == 0 && t.Is(")"));
            if (close > open) name += "(" + string.Join(" ", s.Skip(open + 1).Take(close - open - 1).Select(t => t.Text)).Replace(" ,", ",") + ")";
        }
        return name;
    }

    // `A::B::name` の先頭を返す(index は name の位置)。
    private static int QualifierStart(List<Token> s, int index)
    {
        int start = index;
        if (start >= 1 && s[start - 1].Is("~")) start--;
        while (start >= 2 && s[start - 1].Is("::") && s[start - 2].IsIdent) start -= 2;
        return start;
    }

    private static string Join(List<Token> s, int from, int to) =>
        string.Concat(s.Skip(from).Take(to - from).Select(t => t.Text));

    private static readonly HashSet<string> NotVariableStarts =
    [
        "using", "typedef", "extern", "static_assert", "template", "friend", "class", "struct", "union", "enum",
        "namespace", "return", "operator", "public", "private", "protected", "concept",
    ];

    // 名前空間スコープの文が「書き換えられる変数の定義」なら返す。
    // 数えないもの: const / constexpr、関数宣言、前方宣言、extern 宣言、マクロ呼び出し、丸括弧で初期化した変数(関数宣言と区別できない)。
    // 1 つの宣言に複数の変数(`int32_t a{}, b{};`)があれば、その数だけ返す。
    private static List<GlobalInfo> GetGlobals(List<Token> statement)
    {
        var result = new List<GlobalInfo>();
        List<Token> s = StripPrefix(statement);
        // 宣言子を区切る `,`(丸括弧と山括弧の外)。2 つ目以降は「名前の後が初期化子 / `,` / `[` / 文末」のものだけを変数とみなす。
        var commas = new List<int>();
        int angle = 0;
        for (int k = 0; k < s.Count; k++)
        {
            if (s[k].Is("<") && k > 0 && s[k - 1].IsIdent) angle++;
            else if (s[k].Is(">") && angle > 0) angle--;
            else if (s[k].Is(",") && s[k].Depth == 0 && angle == 0) commas.Add(k);
        }
        int firstEnd = commas.Count > 0 ? commas[0] : s.Count;
        if (TryGetGlobal(s.GetRange(0, firstEnd)) is not GlobalInfo first) return result;
        result.Add(first);
        foreach (int comma in commas)
        {
            int name = comma + 1;
            while (name < s.Count && (s[name].Is("*") || s[name].Is("&"))) name++;
            if (name >= s.Count || !s[name].IsIdent) continue;
            bool declarator = name + 1 >= s.Count
                || s[name + 1].Is("=") || s[name + 1].Is(InitMarker) || s[name + 1].Is(",") || s[name + 1].Is("[");
            if (declarator) result.Add(new GlobalInfo(s[name].Text, s[name].Line, first.Type));
        }
        return result;
    }

    private static GlobalInfo? TryGetGlobal(List<Token> s)
    {
        if (s.Count < 2 || NotVariableStarts.Contains(s[0].Text)) return null;

        int end = s.FindIndex(t => t.Depth == 0 && (t.Is("=") || t.Is(InitMarker)));
        if (end < 0) end = s.Count;
        if (end < 2) return null;
        // const が変数そのものに掛かる時だけ「書き換えられない」。`const Foo* p` は参照先が const なだけで、p は書き換えられる
        // = 最後の `*` より後ろに const がある時(`Foo* const p`)と、ポインタでない時の const が対象。
        int lastStar = -1;
        for (int k = 0; k < end; k++)
        {
            if (s[k].Is("*") && s[k].Depth == 0) lastStar = k;
        }
        for (int k = 0; k < end; k++)
        {
            if (s[k].Text is "(" or "operator" or "constexpr") return null;
            if (s[k].Text is "const" && k > lastStar) return null;
        }

        int name = end - 1;
        if (s[name].Is("]"))
        {
            while (name > 0 && !s[name].Is("[")) name--;
            name--;
        }
        if (name < 1 || !s[name].IsIdent) return null;
        Token before = s[name - 1];
        if (!(before.IsIdent || before.Is(">") || before.Is("*") || before.Is("&") || before.Is("::"))) return null;
        return new GlobalInfo(s[name].Text, s[name].Line, s.Take(name).Select(t => t.Text).ToList());
    }
}
