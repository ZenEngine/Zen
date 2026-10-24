using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text.RegularExpressions;

namespace ZenEditor.Scripting
{
    /// <summary>
    /// 同梱した CPython(embeddable distribution)を見つけて、pythonnet に渡す
    /// PythonDLL / PythonHome / sys.path を解決する。
    ///
    /// 探索順:
    ///   1) 実行ファイル隣の Python\
    ///   2) このアセンブリ隣の Python\
    /// 同梱(setup-python.ps1 で配置)だけを使う(場所を外から差し替える手段は無い)。
    /// </summary>
    public static class PythonRuntimeLocator
    {
        public sealed record Resolved(string PythonDll, string Home, IReadOnlyList<string> Paths);

        public static Resolved Resolve()
        {
            string home = FindHome()
                ?? throw new DirectoryNotFoundException(
                    "同梱 CPython が見つかりません。setup-python.ps1 を実行して Python\\ を配置してください。探した場所: " +
                    string.Join(" ; ", CandidateBaseDirs().Select(d => Path.Combine(d, "Python"))));

            string? dll = Directory.EnumerateFiles(home, "python3*.dll")
                .FirstOrDefault(f => Regex.IsMatch(
                    Path.GetFileName(f), @"^python3\d+\.dll$", RegexOptions.IgnoreCase));
            if (dll == null)
            {
                throw new FileNotFoundException(
                    $"CPython の DLL(python3XX.dll)が {home} に見つかりません。");
            }

            var paths = new List<string>();
            void AddIfExists(string p) { if (Directory.Exists(p) || File.Exists(p)) paths.Add(p); }
            AddIfExists(home);
            // embeddable は標準ライブラリを python3XX.zip に格納している。
            foreach (string zip in Directory.EnumerateFiles(home, "python3*.zip"))
            {
                paths.Add(zip);
            }
            AddIfExists(Path.Combine(home, "DLLs"));
            AddIfExists(Path.Combine(home, "Lib"));
            AddIfExists(Path.Combine(home, "Lib", "site-packages"));

            return new Resolved(dll, home, paths);
        }

        private static string? FindHome()
        {
            foreach (string baseDir in CandidateBaseDirs())
            {
                string candidate = Path.Combine(baseDir, "Python");
                if (Directory.Exists(candidate))
                {
                    return candidate;
                }
            }
            return null;
        }

        private static IEnumerable<string> CandidateBaseDirs()
        {
            yield return AppContext.BaseDirectory;
            string? asmDir = Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location);
            if (!string.IsNullOrEmpty(asmDir))
            {
                yield return asmDir;
            }
        }
    }
}
