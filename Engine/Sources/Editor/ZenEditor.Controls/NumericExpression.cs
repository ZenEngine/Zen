using System;
using System.Globalization;

namespace ZenEditor.Controls
{
    /// <summary>数値の欄の直接編集で受ける式(+ - * / と括弧、小数)の簡易評価器。</summary>
    public static class NumericExpression
    {
        /// <summary>入力文字列を評価する(評価不能なら null)。</summary>
        public static double? Evaluate(string? text)
        {
            if (string.IsNullOrWhiteSpace(text))
            {
                return null;
            }
            int pos = 0;
            try
            {
                double v = ParseExpr(text, ref pos);
                SkipWs(text, ref pos);
                return pos == text.Length ? v : (double?)null;
            }
            catch
            {
                return null;
            }
        }

        private static double ParseExpr(string s, ref int pos)
        {
            double v = ParseTerm(s, ref pos);
            while (true)
            {
                SkipWs(s, ref pos);
                if (pos < s.Length && (s[pos] == '+' || s[pos] == '-'))
                {
                    char op = s[pos++];
                    double r = ParseTerm(s, ref pos);
                    v = op == '+' ? v + r : v - r;
                }
                else
                {
                    return v;
                }
            }
        }

        private static double ParseTerm(string s, ref int pos)
        {
            double v = ParseFactor(s, ref pos);
            while (true)
            {
                SkipWs(s, ref pos);
                if (pos < s.Length && (s[pos] == '*' || s[pos] == '/'))
                {
                    char op = s[pos++];
                    double r = ParseFactor(s, ref pos);
                    v = op == '*' ? v * r : v / r;
                }
                else
                {
                    return v;
                }
            }
        }

        private static double ParseFactor(string s, ref int pos)
        {
            SkipWs(s, ref pos);
            if (pos >= s.Length)
            {
                throw new FormatException();
            }
            char c = s[pos];
            if (c == '+') { pos++; return ParseFactor(s, ref pos); }
            if (c == '-') { pos++; return -ParseFactor(s, ref pos); }
            if (c == '(')
            {
                pos++;
                double v = ParseExpr(s, ref pos);
                SkipWs(s, ref pos);
                if (pos >= s.Length || s[pos] != ')')
                {
                    throw new FormatException();
                }
                pos++;
                return v;
            }
            int start = pos;
            while (pos < s.Length && (char.IsDigit(s[pos]) || s[pos] == '.'))
            {
                pos++;
            }
            if (pos == start)
            {
                throw new FormatException();
            }
            return double.Parse(s.AsSpan(start, pos - start), CultureInfo.InvariantCulture);
        }

        private static void SkipWs(string s, ref int pos)
        {
            while (pos < s.Length && char.IsWhiteSpace(s[pos]))
            {
                pos++;
            }
        }
    }
}
