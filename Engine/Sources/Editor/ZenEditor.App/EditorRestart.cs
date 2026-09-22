using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;

namespace ZenEditor.App
{
    /// <summary>
    /// エディタ自身の再起動(起動時にしか読まれない設定 = <c>[RequiresRestart(RestartScope.RuntimeAndEditor)]</c> の反映)。
    ///
    /// <para>
    /// 方式は「自分の exe をもう一度起動して、自分は終了する」。新しい方には <c>--waitForPid=&lt;古い pid&gt;</c> を渡し、
    /// 新プロセスは**古い方の終了を待ってから**起動を続ける。待たないと次の 2 つが起きる:
    /// <list type="bullet">
    /// <item>設定ファイルの取り違え —— 古い方は終了時に UserEditor.toml を書き戻す。新しい方が先に読むと、
    /// 変更したばかりの値が古い内容で上書きされて消える</item>
    /// <item>ウィンドウが 2 枚見える —— 見た目が「二重起動」になり、どちらを閉じてよいか分からなくなる</item>
    /// </list>
    /// 更新(自分の exe を置き換える)なら別 exe のヘルパーが要るが、ここは設定の反映だけなのでファイルの差し替えは無い。
    /// </para>
    /// </summary>
    internal static class EditorRestart
    {
        /// <summary>新プロセスへ「この pid の終了を待て」と伝える引数。</summary>
        public const string WaitForPidSwitch = "--waitForPid";

        /// <summary>待ちの上限。古い方が終了に失敗しても、新しい方が永久に無言で止まらないようにする。</summary>
        public static readonly TimeSpan WaitTimeout = TimeSpan.FromSeconds(30);

        /// <summary>
        /// 再起動後の引数を組み立てる(元の引数 + <c>--waitForPid</c>)。
        /// 既に付いている <c>--waitForPid</c> は落とす —— 再起動を重ねるたびに増えると、いつか止まる。
        /// </summary>
        public static IReadOnlyList<string> BuildArguments(IEnumerable<string> currentArguments, int pid)
        {
            var arguments = new List<string>();
            bool dropNext = false;
            foreach (string argument in currentArguments)
            {
                if (dropNext)
                {
                    dropNext = false; // 分離形("--waitForPid" "123")の値も一緒に落とす
                    continue;
                }
                if (IsWaitForPid(argument))
                {
                    dropNext = argument.IndexOf('=') < 0;
                    continue;
                }
                arguments.Add(argument);
            }
            arguments.Add($"{WaitForPidSwitch}={pid.ToString(CultureInfo.InvariantCulture)}");
            return arguments;
        }

        /// <summary>
        /// 引数から待ち対象の pid を取り出す(<c>--waitForPid=123</c> / <c>--waitForPid 123</c>)。
        /// 無い・壊れているときは null(= 待たない。起動を止める理由にはしない)。
        /// </summary>
        public static int? ParseWaitForPid(IReadOnlyList<string> arguments)
        {
            for (int i = 0; i < arguments.Count; i++)
            {
                string argument = arguments[i];
                if (!IsWaitForPid(argument))
                {
                    continue;
                }
                int separator = argument.IndexOf('=');
                string? value = separator >= 0
                    ? argument[(separator + 1)..]
                    : i + 1 < arguments.Count ? arguments[i + 1] : null;
                if (int.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out int pid) && pid > 0)
                {
                    return pid;
                }
                return null;
            }
            return null;
        }

        /// <summary>
        /// 指定 pid のプロセスが終了するまで待つ(既に居ない・自分自身・タイムアウトは即座に戻る)。
        /// 戻り値 = 待つ対象が居なくなったか(false = タイムアウト。呼び出し側は起動を続ける)。
        /// </summary>
        public static bool WaitForExit(int pid, TimeSpan timeout)
        {
            if (pid <= 0 || pid == Environment.ProcessId)
            {
                return true;
            }
            try
            {
                using Process process = Process.GetProcessById(pid);
                return process.WaitForExit((int)timeout.TotalMilliseconds);
            }
            catch (ArgumentException)
            {
                return true; // もう居ない(= 待つ必要が無い)
            }
            catch (InvalidOperationException)
            {
                return true; // 待っている間に終了した
            }
        }

        /// <summary>
        /// 自分の exe を起動し直す(呼び出し側はこの後で自分を終了する)。戻り値 = 起動できたか。
        /// 起動できなかったときに終了まで進むと、エディタが消えるだけになるので、呼び出し側は必ず戻り値を見る。
        /// </summary>
        public static bool StartReplacement()
        {
            string? exe = Environment.ProcessPath;
            if (string.IsNullOrEmpty(exe))
            {
                return false;
            }
            var startInfo = new ProcessStartInfo { FileName = exe, UseShellExecute = false };
            // ArgumentList に入れる(文字列連結だと空白入りパスが壊れる)。[0] は exe 自身なので除く。
            foreach (string argument in BuildArguments(Environment.GetCommandLineArgs().Skip(1), Environment.ProcessId))
            {
                startInfo.ArgumentList.Add(argument);
            }
            try
            {
                return Process.Start(startInfo) != null;
            }
            catch (Exception)
            {
                return false;
            }
        }

        private static bool IsWaitForPid(string argument) =>
            argument.Equals(WaitForPidSwitch, StringComparison.OrdinalIgnoreCase)
            || argument.StartsWith(WaitForPidSwitch + "=", StringComparison.OrdinalIgnoreCase);
    }
}
