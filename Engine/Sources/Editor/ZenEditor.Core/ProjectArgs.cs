using System;
using System.Collections.Generic;

namespace ZenEditor.Core
{
    /// <summary>
    /// 起動引数からプロジェクト(.znproj)パスを解決する CLI/App 共通のパーサ。
    /// <see cref="ZenProject"/>(シリアライズ DTO)とは別物 — 引数の流儀をここに集約して両ホストで揃える。
    /// </summary>
    public static class ProjectArgs
    {
        /// <summary>
        /// 引数からプロジェクトパスを取り出し、消費したトークンを<paramref name="args"/>から除去する。
        /// 受理形式(CLI/App 共通): <c>--project &lt;path&gt;</c> / <c>--project=&lt;path&gt;</c> / 裸の <c>*.znproj</c>。
        /// 先に現れたものを採用。無ければ null。
        /// </summary>
        public static string? TakeProjectPath(List<string> args)
        {
            const string opt = "--project";
            for (int i = 0; i < args.Count; i++)
            {
                string a = args[i];
                if (a == opt)
                {
                    if (i + 1 < args.Count)
                    {
                        string value = args[i + 1];
                        args.RemoveRange(i, 2);
                        return value;
                    }
                    args.RemoveAt(i); // 値なしの --project は捨てる
                    return null;
                }
                if (a.StartsWith(opt + "=", StringComparison.Ordinal))
                {
                    args.RemoveAt(i);
                    return a.Substring(opt.Length + 1);
                }
                if (a.EndsWith(".znproj", StringComparison.OrdinalIgnoreCase))
                {
                    args.RemoveAt(i);
                    return a;
                }
            }
            return null;
        }
    }
}
