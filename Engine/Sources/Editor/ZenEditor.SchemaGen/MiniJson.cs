using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace ZenEditor.SchemaGen;

/// <summary>
/// schema.json 用の最小 JSON リーダ。
/// ソースジェネレータ(netstandard2.0)には System.Text.Json を同梱配布できないため自前で持つ。
/// 対象は ZenHeaderTool.SchemaGenerator が書く既知形のみ(コメント/末尾カンマ等の拡張なし)。
/// </summary>
internal static class MiniJson
{
    /// <summary>object → Dictionary&lt;string, object?&gt;, array → List&lt;object?&gt;, number → long or double。</summary>
    public static object? Parse(string text)
    {
        int pos = 0;
        object? value = ParseValue(text, ref pos);
        SkipWhitespace(text, ref pos);
        if (pos != text.Length)
        {
            throw new FormatException($"trailing content at offset {pos}");
        }
        return value;
    }

    private static object? ParseValue(string text, ref int pos)
    {
        SkipWhitespace(text, ref pos);
        if (pos >= text.Length)
        {
            throw new FormatException("unexpected end of input");
        }
        char c = text[pos];
        switch (c)
        {
            case '{': return ParseObject(text, ref pos);
            case '[': return ParseArray(text, ref pos);
            case '"': return ParseString(text, ref pos);
            case 't': Expect(text, ref pos, "true"); return true;
            case 'f': Expect(text, ref pos, "false"); return false;
            case 'n': Expect(text, ref pos, "null"); return null;
            default: return ParseNumber(text, ref pos);
        }
    }

    private static Dictionary<string, object?> ParseObject(string text, ref int pos)
    {
        var result = new Dictionary<string, object?>(StringComparer.Ordinal);
        ++pos; // '{'
        SkipWhitespace(text, ref pos);
        if (Peek(text, pos) == '}')
        {
            ++pos;
            return result;
        }
        while (true)
        {
            SkipWhitespace(text, ref pos);
            string key = ParseString(text, ref pos);
            SkipWhitespace(text, ref pos);
            if (Peek(text, pos) != ':')
            {
                throw new FormatException($"expected ':' at offset {pos}");
            }
            ++pos;
            result[key] = ParseValue(text, ref pos);
            SkipWhitespace(text, ref pos);
            char next = Peek(text, pos);
            ++pos;
            if (next == '}')
            {
                return result;
            }
            if (next != ',')
            {
                throw new FormatException($"expected ',' or '}}' at offset {pos - 1}");
            }
        }
    }

    private static List<object?> ParseArray(string text, ref int pos)
    {
        var result = new List<object?>();
        ++pos; // '['
        SkipWhitespace(text, ref pos);
        if (Peek(text, pos) == ']')
        {
            ++pos;
            return result;
        }
        while (true)
        {
            result.Add(ParseValue(text, ref pos));
            SkipWhitespace(text, ref pos);
            char next = Peek(text, pos);
            ++pos;
            if (next == ']')
            {
                return result;
            }
            if (next != ',')
            {
                throw new FormatException($"expected ',' or ']' at offset {pos - 1}");
            }
        }
    }

    private static string ParseString(string text, ref int pos)
    {
        if (Peek(text, pos) != '"')
        {
            throw new FormatException($"expected string at offset {pos}");
        }
        ++pos;
        var builder = new StringBuilder();
        while (true)
        {
            if (pos >= text.Length)
            {
                throw new FormatException("unterminated string");
            }
            char c = text[pos++];
            if (c == '"')
            {
                return builder.ToString();
            }
            if (c != '\\')
            {
                builder.Append(c);
                continue;
            }
            char escape = text[pos++];
            switch (escape)
            {
                case '"': builder.Append('"'); break;
                case '\\': builder.Append('\\'); break;
                case '/': builder.Append('/'); break;
                case 'b': builder.Append('\b'); break;
                case 'f': builder.Append('\f'); break;
                case 'n': builder.Append('\n'); break;
                case 'r': builder.Append('\r'); break;
                case 't': builder.Append('\t'); break;
                case 'u':
                    builder.Append((char)ushort.Parse(text.Substring(pos, 4), NumberStyles.HexNumber, CultureInfo.InvariantCulture));
                    pos += 4;
                    break;
                default: throw new FormatException($"invalid escape '\\{escape}' at offset {pos - 1}");
            }
        }
    }

    private static object ParseNumber(string text, ref int pos)
    {
        int start = pos;
        while (pos < text.Length && (char.IsDigit(text[pos]) || "+-.eE".IndexOf(text[pos]) >= 0))
        {
            ++pos;
        }
        string token = text.Substring(start, pos - start);
        if (long.TryParse(token, NumberStyles.Integer, CultureInfo.InvariantCulture, out long integer))
        {
            return integer;
        }
        if (double.TryParse(token, NumberStyles.Float, CultureInfo.InvariantCulture, out double real))
        {
            return real;
        }
        throw new FormatException($"invalid number '{token}' at offset {start}");
    }

    private static void Expect(string text, ref int pos, string literal)
    {
        if (pos + literal.Length > text.Length || string.CompareOrdinal(text, pos, literal, 0, literal.Length) != 0)
        {
            throw new FormatException($"expected '{literal}' at offset {pos}");
        }
        pos += literal.Length;
    }

    private static char Peek(string text, int pos)
        => pos < text.Length ? text[pos] : throw new FormatException("unexpected end of input");

    private static void SkipWhitespace(string text, ref int pos)
    {
        while (pos < text.Length && char.IsWhiteSpace(text[pos]))
        {
            ++pos;
        }
    }
}
