using System;
using System.IO;
using System.Reflection;

namespace ZenEditor.Operations
{
    /// <summary>
    /// request のプロパティが**呼び出し側のファイルシステムのパス**(仮想アセットパスではない)であることの印。
    /// 別のプロセス(エディタ)で実行するとき、振り分けが送る前に呼び出し側の作業ディレクトリで絶対パスにする
    /// (エディタの作業ディレクトリは exe の場所なので、相対パスのままだと別のファイルを指す。Operations.md §3.1)。
    /// </summary>
    [AttributeUsage(AttributeTargets.Property, Inherited = false, AllowMultiple = false)]
    public sealed class LocalFileAttribute : Attribute
    {
    }

    /// <summary><see cref="LocalFileAttribute"/> の付いた値を絶対パスにした request の写しを作る(元は変えない)。</summary>
    public static class OperationLocalFiles
    {
        /// <param name="baseDirectory">相対パスの基準(呼び出し側の作業ディレクトリ)。</param>
        public static object Absolutize(object request, string baseDirectory)
        {
            Type type = request.GetType();
            object? copy = null;
            foreach (PropertyInfo property in type.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                if (property.PropertyType != typeof(string) || !property.CanWrite || property.GetCustomAttribute<LocalFileAttribute>() == null)
                {
                    continue;
                }
                if (property.GetValue(request) is not string value || value.Length == 0 || Path.IsPathFullyQualified(value))
                {
                    continue;
                }
                // request は record(生成器 ZENOP003 が強制)= コンパイラが作る複製メソッドで写しを取り、init プロパティへ書く。
                copy ??= type.GetMethod("<Clone>$", BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance)?.Invoke(request, null)
                    ?? throw new InvalidOperationException($"{type.Name} is not a record; cannot rewrite its local file paths.");
                property.SetValue(copy, Path.GetFullPath(value, baseDirectory));
            }
            return copy ?? request;
        }
    }
}
