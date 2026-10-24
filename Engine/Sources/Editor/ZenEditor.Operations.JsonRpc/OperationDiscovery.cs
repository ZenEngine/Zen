using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text.Json;

namespace ZenEditor.Operations.JsonRpc
{
    /// <summary>発見ファイルの内容(<c>&lt;Project&gt;/Saved/operations.&lt;pid&gt;.json</c>)。</summary>
    public sealed record OperationEndpoint(
        int Pid,
        DateTimeOffset ProcessStartTime,
        int Port,
        string Token,
        DateTimeOffset StartedAt,
        string ProjectPath);

    /// <summary>
    /// 実行中エディタの発見(Docs/Design/Operations.md §4)。
    /// 書き手(エディタ)は atomic write + ユーザーのみ ACL、読み手(zen.exe)は pid 生存 + 起動時刻一致で stale を弾く。
    /// 削除は所有者だけが行う(読み手は無視するだけ)。
    /// </summary>
    public static class OperationDiscovery
    {
        private const string Prefix = "operations.";
        private const string Suffix = ".json";

        /// <summary>起動時刻の一致判定の許容(OS の報告精度差)。</summary>
        private static readonly TimeSpan StartTimeTolerance = TimeSpan.FromSeconds(2);

        public static string FilePath(string savedDir, int pid) => Path.Combine(savedDir, Prefix + pid + Suffix);

        public static DateTimeOffset CurrentProcessStartTime()
        {
            using Process self = Process.GetCurrentProcess();
            return new DateTimeOffset(self.StartTime.ToUniversalTime());
        }

        public static void Write(string savedDir, OperationEndpoint endpoint)
        {
            Directory.CreateDirectory(savedDir);
            string path = FilePath(savedDir, endpoint.Pid);
            string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
            File.WriteAllBytes(temp, JsonSerializer.SerializeToUtf8Bytes(endpoint, OperationSchema.JsonIndented));
            RestrictToCurrentUser(temp);
            File.Move(temp, path, overwrite: true);
        }

        public static void Delete(string savedDir, int pid)
        {
            try
            {
                File.Delete(FilePath(savedDir, pid));
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        /// <summary>生存している(pid が生きていて起動時刻が一致する)エンドポイントを新しい順に返す。</summary>
        public static IReadOnlyList<OperationEndpoint> FindAll(string savedDir)
        {
            if (!Directory.Exists(savedDir))
            {
                return Array.Empty<OperationEndpoint>();
            }
            var found = new List<OperationEndpoint>();
            foreach (string file in Directory.EnumerateFiles(savedDir, Prefix + "*" + Suffix))
            {
                OperationEndpoint? endpoint = TryRead(file);
                if (endpoint != null && IsAlive(endpoint))
                {
                    found.Add(endpoint);
                }
            }
            return found.OrderByDescending(e => e.StartedAt).ToArray();
        }

        /// <summary>接続先を 1 つ選ぶ(pid 指定があればそれ、なければ最新)。無ければ null。</summary>
        public static OperationEndpoint? Find(string savedDir, int? pid = null)
        {
            IReadOnlyList<OperationEndpoint> all = FindAll(savedDir);
            return pid is { } p ? all.FirstOrDefault(e => e.Pid == p) : all.FirstOrDefault();
        }

        public static OperationEndpoint? TryRead(string file)
        {
            try
            {
                return JsonSerializer.Deserialize<OperationEndpoint>(File.ReadAllBytes(file), OperationSchema.Json);
            }
            catch (Exception ex) when (ex is IOException or JsonException or UnauthorizedAccessException)
            {
                return null;
            }
        }

        /// <summary>PID 再利用の検出: pid が生きていて、かつ起動時刻が記録と一致するときだけ生存とみなす。</summary>
        public static bool IsAlive(OperationEndpoint endpoint)
        {
            try
            {
                using Process process = Process.GetProcessById(endpoint.Pid);
                if (process.HasExited)
                {
                    return false;
                }
                var start = new DateTimeOffset(process.StartTime.ToUniversalTime());
                return (start - endpoint.ProcessStartTime).Duration() <= StartTimeTolerance;
            }
            catch (Exception ex) when (ex is ArgumentException or InvalidOperationException or System.ComponentModel.Win32Exception)
            {
                return false;
            }
        }

        private static void RestrictToCurrentUser(string path)
        {
            if (!OperatingSystem.IsWindows())
            {
                return; // POSIX は umask 任せ(後続で chmod 600 を検討)。
            }
            try
            {
                var info = new FileInfo(path);
                FileSecurity security = info.GetAccessControl();
                security.SetAccessRuleProtection(isProtected: true, preserveInheritance: false);
                using WindowsIdentity me = WindowsIdentity.GetCurrent();
                if (me.User != null)
                {
                    security.AddAccessRule(new FileSystemAccessRule(me.User, FileSystemRights.FullControl, AccessControlType.Allow));
                }
                info.SetAccessControl(security);
            }
            catch (Exception ex) when (ex is UnauthorizedAccessException or IOException or InvalidOperationException)
            {
                // ACL を絞れなくてもトークンファイル自体は動く(ベストエフォート)。
            }
        }
    }
}
