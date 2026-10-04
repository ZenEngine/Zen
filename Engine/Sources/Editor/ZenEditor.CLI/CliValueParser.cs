using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text.Json;

namespace ZenEditor.CLI
{
    /// <summary>
    /// コマンドラインの文字列 → 契約の配列型(Docs/Design/Operations.md §2)。構造のある値(座標・矩形・点列)は契約では数値の配列で、
    /// 文字列の書式を知っているのはこの入口だけ(MCP / JSON-RPC は JSON の配列をそのまま渡す)。
    /// 受ける形: <c>1,2,3</c> / <c>1 2 3</c> / JSON の配列。点列は <c>x,y,z;x,y,z</c> か JSON の配列の配列。書式違いは <see cref="FormatException"/>。
    /// </summary>
    internal static class CliValueParser
    {
        private static readonly char[] ItemSeparators = { ',', ' ', '\t' };

        public static double[] DoubleArray(string text)
        {
            string trimmed = text.Trim();
            if (trimmed.StartsWith('['))
            {
                return Json<double[]>(trimmed, "an array of numbers such as [1, 2.5, 3]");
            }
            string[] parts = trimmed.Split(ItemSeparators, StringSplitOptions.RemoveEmptyEntries);
            var values = new double[parts.Length];
            for (int i = 0; i < parts.Length; i++)
            {
                if (!double.TryParse(parts[i], NumberStyles.Float, CultureInfo.InvariantCulture, out values[i]))
                {
                    throw new FormatException($"'{parts[i]}' is not a number (expected numbers such as 1,2.5,3)");
                }
            }
            return values;
        }

        public static int[] Int32Array(string text)
        {
            string trimmed = text.Trim();
            if (trimmed.StartsWith('['))
            {
                return Json<int[]>(trimmed, "an array of integers such as [0, 0, 64, 64]");
            }
            string[] parts = trimmed.Split(ItemSeparators, StringSplitOptions.RemoveEmptyEntries);
            var values = new int[parts.Length];
            for (int i = 0; i < parts.Length; i++)
            {
                if (!int.TryParse(parts[i], NumberStyles.Integer, CultureInfo.InvariantCulture, out values[i]))
                {
                    throw new FormatException($"'{parts[i]}' is not an integer (expected integers such as 0,0,64,64)");
                }
            }
            return values;
        }

        public static double[][] DoubleArrayList(string text)
        {
            string trimmed = text.Trim();
            if (trimmed.StartsWith('['))
            {
                return Json<double[][]>(trimmed, "an array of points such as [[0,0,0],[10,0,5]]");
            }
            var points = new List<double[]>();
            foreach (string item in trimmed.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
            {
                points.Add(DoubleArray(item));
            }
            return points.ToArray();
        }

        private static T Json<T>(string text, string expected) where T : class
        {
            try
            {
                return JsonSerializer.Deserialize<T>(text) ?? throw new FormatException($"expected {expected}");
            }
            catch (JsonException e)
            {
                throw new FormatException($"expected {expected} ({e.Message})");
            }
        }
    }
}
