using System;
using System.Text.Json;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// インポート設定(reflected な options オブジェクト)の JSON 往復。型名は持たない —
    /// 復元先の型は「そのソースのインポータが返す既定 options の型」(インポータは拡張子で再解決される
    /// ので同一拡張子=同一型)。<see cref="IImportLedger"/> の記録と、ダイアログの「Import All」複製に使う。
    /// </summary>
    public static class ImportOptionsJson
    {
        private static readonly JsonSerializerOptions Settings = new()
        {
            WriteIndented = false,
            IncludeFields = false,
        };

        public static string? Serialize(object? options) =>
            options == null ? null : JsonSerializer.Serialize(options, options.GetType(), Settings);

        /// <summary>JSON を <paramref name="template"/> と同じ型へ復元する。壊れていれば template をそのまま返す。</summary>
        public static object? Deserialize(string? json, object? template)
        {
            if (template == null || string.IsNullOrEmpty(json))
            {
                return template;
            }
            try
            {
                return JsonSerializer.Deserialize(json, template.GetType(), Settings) ?? template;
            }
            catch (JsonException)
            {
                return template;
            }
        }

        /// <summary>同じ型の独立コピー(JSON 経由)。null は null。</summary>
        public static object? Clone(object? options) => Deserialize(Serialize(options), options);

        /// <summary><paramref name="source"/> の public 読み書きプロパティを同型の <paramref name="target"/> へ書き戻す(既定値へのリセット用)。</summary>
        public static void CopyInto(object source, object target)
        {
            if (source.GetType() != target.GetType())
            {
                throw new ArgumentException("Options types differ.");
            }
            foreach (System.Reflection.PropertyInfo p in source.GetType().GetProperties())
            {
                if (p.CanRead && p.CanWrite && p.GetIndexParameters().Length == 0)
                {
                    p.SetValue(target, p.GetValue(source));
                }
            }
        }
    }
}
