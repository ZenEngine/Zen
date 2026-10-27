using System;
using System.Collections.Generic;
using System.IO;
using System.Management;
using System.Text;

namespace Zen.VisualStudio
{
    /// <summary>動いている Zen のランタイム(Zen-Entry.exe)1 つ分。起動引数から用途とプロジェクトを読む。</summary>
    internal sealed class ZenRuntime
    {
        public int ProcessId { get; set; }
        public string ExecutablePath { get; set; } = "";
        /// <summary>--purpose(editor = エディタのビューポート / game = ゲーム実行)。無指定は --embedded なら editor、それ以外は game。</summary>
        public string Purpose { get; set; } = "";
        /// <summary>--project のディレクトリ(区切りは '\'、末尾の区切り無し)。無ければ null。</summary>
        public string? ProjectDir { get; set; }
        /// <summary>--instance-name(Standalone の枠)。</summary>
        public string? InstanceName { get; set; }
        /// <summary>--level(ゲーム実行のレベル)。</summary>
        public string? Level { get; set; }

        public bool IsEditorViewport => string.Equals(Purpose, "editor", StringComparison.OrdinalIgnoreCase);

        public string ProjectName => ProjectDir == null ? "(no project)" : Path.GetFileName(ProjectDir);

        /// <summary>一覧・ステータスバーに出す 1 行。</summary>
        public string Describe()
        {
            var sb = new StringBuilder();
            sb.Append(IsEditorViewport ? "Editor viewport" : "Game");
            if (!string.IsNullOrEmpty(InstanceName))
            {
                sb.Append(" [").Append(InstanceName).Append(']');
            }
            sb.Append(" - ").Append(ProjectName);
            if (!string.IsNullOrEmpty(Level))
            {
                sb.Append(" (").Append(Level).Append(')');
            }
            sb.Append("  PID ").Append(ProcessId);
            return sb.ToString();
        }

        /// <summary>path がこのランタイムのプロジェクトの配下か(Scripts/ の sln を開いている VS を対応付ける)。</summary>
        public bool ContainsPath(string? path)
        {
            if (ProjectDir == null || string.IsNullOrEmpty(path))
            {
                return false;
            }
            string full = Path.GetFullPath(path!);
            string root = ProjectDir + Path.DirectorySeparatorChar;
            return full.StartsWith(root, StringComparison.OrdinalIgnoreCase);
        }
    }

    /// <summary>
    /// 動いている Zen のランタイムを列挙する。プロセス名 Zen-Entry.exe を WMI(Win32_Process)で引き、
    /// 起動引数(--purpose / --project / --instance-name / --level。Docs/Design/RuntimeTargets.md)を読む。
    /// ランタイム側に告知の仕組みを足さず、エディタが渡している引数だけに依存する。
    /// </summary>
    internal static class ZenRuntimeFinder
    {
        public const string ProcessName = "Zen-Entry.exe";

        public static IReadOnlyList<ZenRuntime> Find()
        {
            var result = new List<ZenRuntime>();
            using var searcher = new ManagementObjectSearcher(
                "SELECT ProcessId, ExecutablePath, CommandLine FROM Win32_Process WHERE Name = '" + ProcessName + "'");
            foreach (ManagementBaseObject row in searcher.Get())
            {
                var runtime = new ZenRuntime
                {
                    ProcessId = Convert.ToInt32(row["ProcessId"]),
                    ExecutablePath = row["ExecutablePath"] as string ?? "",
                };
                ApplyArguments(runtime, row["CommandLine"] as string ?? "");
                result.Add(runtime);
            }
            result.Sort((a, b) =>
            {
                // エディタのビューポートを先に、同種は PID 順(起動順)
                int byKind = (a.IsEditorViewport ? 0 : 1).CompareTo(b.IsEditorViewport ? 0 : 1);
                return byKind != 0 ? byKind : a.ProcessId.CompareTo(b.ProcessId);
            });
            return result;
        }

        /// <summary>起動引数を読む(公開しているのはテスト用)。</summary>
        internal static void ApplyArguments(ZenRuntime runtime, string commandLine)
        {
            bool embedded = false;
            bool level = false;
            foreach (string token in Tokenize(commandLine))
            {
                if (!token.StartsWith("-", StringComparison.Ordinal))
                {
                    continue;
                }
                string option = token.TrimStart('-');
                int eq = option.IndexOf('=');
                string name = eq < 0 ? option : option.Substring(0, eq);
                string? value = eq < 0 ? null : option.Substring(eq + 1);
                switch (name.ToLowerInvariant())
                {
                    case "purpose": runtime.Purpose = value ?? ""; break;
                    case "project": runtime.ProjectDir = NormalizeDir(value); break;
                    case "instance-name": runtime.InstanceName = value; break;
                    case "level": runtime.Level = value; level = true; break;
                    case "embedded": embedded = true; break;
                }
            }
            if (runtime.Purpose.Length == 0)
            {
                // purpose 未指定の既定(RuntimeTargets.md): --embedded はビューポート、--level はゲーム
                runtime.Purpose = embedded ? "editor" : level ? "game" : "unknown";
            }
        }

        private static string? NormalizeDir(string? value)
        {
            if (string.IsNullOrEmpty(value))
            {
                return null;
            }
            try
            {
                return Path.GetFullPath(value!.Replace('/', Path.DirectorySeparatorChar))
                    .TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
            }
            catch (ArgumentException)
            {
                return null;
            }
        }

        /// <summary>Win32 の規則の要点(二重引用符で囲まれた区間は 1 つ)でコマンドラインを分ける。</summary>
        internal static IEnumerable<string> Tokenize(string commandLine)
        {
            var current = new StringBuilder();
            bool quoted = false;
            bool any = false;
            foreach (char c in commandLine)
            {
                if (c == '"')
                {
                    quoted = !quoted;
                    any = true;
                    continue;
                }
                if (char.IsWhiteSpace(c) && !quoted)
                {
                    if (any)
                    {
                        yield return current.ToString();
                        current.Clear();
                        any = false;
                    }
                    continue;
                }
                current.Append(c);
                any = true;
            }
            if (any)
            {
                yield return current.ToString();
            }
        }
    }
}
