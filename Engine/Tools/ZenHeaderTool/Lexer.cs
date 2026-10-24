using System.Text;

namespace Zen.Tools.ZenHeaderTool;

internal enum TokenKind
{
    Identifier,
    Number,
    Symbol,     // 1文字の記号
    String,     // "..." の中身(引用符なし・\" と \\ だけ解釈)。ZNCLASS(AddComponentMenu = "…") 等の属性値用
    EndOfFile,
}

internal readonly record struct Token(TokenKind Kind, string Text, int Line)
{
    public bool Is(string text) => Text == text;
    public bool IsSymbol(char c) => Kind == TokenKind.Symbol && Text.Length == 1 && Text[0] == c;
}

/**
 * C++ヘッダ用の字句解析器。
 * コメント・文字列リテラル(raw文字列含む)・プリプロセッサ行(継続込み)はここで消費し、
 * パーサにはコードのトークンだけを渡す。
 */
internal sealed class Lexer
{
    private readonly string _filePath;
    private readonly string _text;
    private int _pos;
    private int _line = 1;

    public Lexer(string filePath, string text)
    {
        _filePath = filePath;
        _text = text;
    }

    public List<Token> Tokenize()
    {
        var tokens = new List<Token>(1024);
        bool atLineStart = true;

        while (_pos < _text.Length)
        {
            char c = _text[_pos];

            if (c == '\n')
            {
                ++_line;
                ++_pos;
                atLineStart = true;
                continue;
            }
            if (char.IsWhiteSpace(c))
            {
                ++_pos;
                continue;
            }

            // プリプロセッサ行(バックスラッシュ継続込み)を丸ごと読み飛ばす。
            if (c == '#' && atLineStart)
            {
                SkipPreprocessorLine();
                atLineStart = true;
                continue;
            }
            atLineStart = false;

            char next = _pos + 1 < _text.Length ? _text[_pos + 1] : '\0';

            if (c == '/' && next == '/')
            {
                while (_pos < _text.Length && _text[_pos] != '\n') { ++_pos; }
                continue;
            }
            if (c == '/' && next == '*')
            {
                _pos += 2;
                while (_pos + 1 < _text.Length && !(_text[_pos] == '*' && _text[_pos + 1] == '/'))
                {
                    if (_text[_pos] == '\n') { ++_line; }
                    ++_pos;
                }
                _pos = Math.Min(_pos + 2, _text.Length);
                continue;
            }

            // raw文字列 R"delim( ... )delim"
            if (c == 'R' && next == '"')
            {
                SkipRawString();
                continue;
            }
            // 文字列リテラルはトークンにする(属性の値に使う。エンコーディングプレフィックスは識別子として読まれた後に来る)。
            // 文字リテラルは従来どおり捨てる。
            if (c == '"')
            {
                int line = _line;
                tokens.Add(new Token(TokenKind.String, ReadQuoted(), line));
                continue;
            }
            if (c == '\'')
            {
                SkipQuoted(c);
                continue;
            }

            if (char.IsLetter(c) || c == '_')
            {
                int start = _pos;
                while (_pos < _text.Length && (char.IsLetterOrDigit(_text[_pos]) || _text[_pos] == '_')) { ++_pos; }
                tokens.Add(new Token(TokenKind.Identifier, _text[start.._pos], _line));
                continue;
            }

            if (char.IsDigit(c))
            {
                // 数値リテラル(サフィックス・小数・16進等は塊として消費。中身は使わない)。
                int start = _pos;
                while (_pos < _text.Length && (char.IsLetterOrDigit(_text[_pos]) || _text[_pos] == '.' || _text[_pos] == '\'')) { ++_pos; }
                tokens.Add(new Token(TokenKind.Number, _text[start.._pos], _line));
                continue;
            }

            tokens.Add(new Token(TokenKind.Symbol, c.ToString(), _line));
            ++_pos;
        }

        tokens.Add(new Token(TokenKind.EndOfFile, "", _line));
        return tokens;
    }

    private void SkipPreprocessorLine()
    {
        while (_pos < _text.Length)
        {
            char c = _text[_pos];
            if (c == '\n')
            {
                // 直前の非空白がバックスラッシュなら継続。
                int back = _pos - 1;
                while (back >= 0 && (_text[back] == ' ' || _text[back] == '\t' || _text[back] == '\r')) { --back; }
                ++_line;
                ++_pos;
                if (back >= 0 && _text[back] == '\\')
                {
                    continue;
                }
                return;
            }
            ++_pos;
        }
    }

    /** "..." を読み、中身(\" と \\ を解釈)を返す。 */
    private string ReadQuoted()
    {
        ++_pos; // 開始引用符
        var text = new StringBuilder();
        while (_pos < _text.Length && _text[_pos] != '"')
        {
            if (_text[_pos] == '\\' && _pos + 1 < _text.Length)
            {
                char escaped = _text[_pos + 1];
                text.Append(escaped == '"' || escaped == '\\' ? escaped.ToString() : "\\" + escaped);
                _pos += 2;
                continue;
            }
            if (_text[_pos] == '\n') { ++_line; }
            text.Append(_text[_pos]);
            ++_pos;
        }
        if (_pos < _text.Length) { ++_pos; } // 終了引用符
        return text.ToString();
    }

    private void SkipQuoted(char quote)
    {
        ++_pos; // 開始引用符
        while (_pos < _text.Length && _text[_pos] != quote)
        {
            if (_text[_pos] == '\\' && _pos + 1 < _text.Length)
            {
                _pos += 2;
                continue;
            }
            if (_text[_pos] == '\n') { ++_line; } // 不正だが行カウントは維持する。
            ++_pos;
        }
        if (_pos < _text.Length) { ++_pos; } // 終了引用符
    }

    private void SkipRawString()
    {
        // R"delim( ... )delim"
        int startLine = _line;
        _pos += 2; // R"
        var delimiter = new StringBuilder();
        while (_pos < _text.Length && _text[_pos] != '(')
        {
            delimiter.Append(_text[_pos]);
            ++_pos;
        }
        if (_pos >= _text.Length)
        {
            throw new ParseException(_filePath, startLine, "raw文字列の'('が見つかりません");
        }
        ++_pos; // '('

        string terminator = ")" + delimiter + "\"";
        int end = _text.IndexOf(terminator, _pos, StringComparison.Ordinal);
        if (end < 0)
        {
            throw new ParseException(_filePath, startLine, "raw文字列が閉じていません");
        }
        for (int i = _pos; i < end; ++i)
        {
            if (_text[i] == '\n') { ++_line; }
        }
        _pos = end + terminator.Length;
    }
}
