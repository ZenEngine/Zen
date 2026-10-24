using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Threading;

namespace ZenEditor.Platform.Windows
{
    /// <summary>
    /// 子プロセスとその子孫の寿命をまとめて握る Windows の Job Object(kill-on-close)。
    /// Windows は親が終わっても子プロセスを止めないので、「子が起動した外部ツール(シェーダコンパイラ等)まで含めて
    /// 終わったことを確かめてから片付ける」にはこれを使う(<see cref="Process.Kill(bool)"/> の終了待ちは子孫の終了を保証しない)。
    ///
    /// 使い方: <see cref="CreateKillOnClose"/> → 起動直後に <see cref="Assign"/> → 終わったら <see cref="Terminate"/> と
    /// <see cref="WaitUntilEmpty"/>。Dispose(ハンドルを閉じる)でも中のプロセスは止まる。
    /// 制限: <see cref="Process.Start()"/> と <see cref="Assign"/> の間に子が孫を起動すると、その孫は入らない
    /// (子が起動直後に孫を作らない用途で使う)。
    /// </summary>
    [SupportedOSPlatform("windows")]
    public sealed class ProcessJob : IDisposable
    {
        private IntPtr _handle;

        private ProcessJob(IntPtr handle) => _handle = handle;

        /// <summary>ハンドルを閉じると中のプロセスがすべて止まる Job を作る。失敗は <see cref="Win32Exception"/>。</summary>
        public static ProcessJob CreateKillOnClose()
        {
            IntPtr handle = CreateJobObjectW(IntPtr.Zero, null);
            if (handle == IntPtr.Zero)
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "CreateJobObject failed");
            }
            var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
            info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (!SetInformationJobObject(handle, JobObjectExtendedLimitInformation, ref info,
                    (uint)Marshal.SizeOf<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>()))
            {
                int error = Marshal.GetLastWin32Error();
                CloseHandle(handle);
                throw new Win32Exception(error, "SetInformationJobObject(KILL_ON_JOB_CLOSE) failed");
            }
            return new ProcessJob(handle);
        }

        /// <summary>プロセスを Job に入れる(以後そのプロセスが起動する子孫も入る)。失敗は <see cref="Win32Exception"/>。</summary>
        public void Assign(Process process)
        {
            if (!AssignProcessToJobObject(Handle, process.Handle))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "AssignProcessToJobObject failed");
            }
        }

        /// <summary>Job の中で動いているプロセス数。</summary>
        public int ActiveProcesses
        {
            get
            {
                if (!QueryInformationJobObject(Handle, JobObjectBasicAccountingInformation, out JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info,
                        (uint)Marshal.SizeOf<JOBOBJECT_BASIC_ACCOUNTING_INFORMATION>(), IntPtr.Zero))
                {
                    throw new Win32Exception(Marshal.GetLastWin32Error(), "QueryInformationJobObject failed");
                }
                return (int)info.ActiveProcesses;
            }
        }

        /// <summary>Job の中のプロセスをすべて止める(既に空なら何もしない)。</summary>
        public void Terminate(uint exitCode = 1)
        {
            if (!TerminateJobObject(Handle, exitCode))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "TerminateJobObject failed");
            }
        }

        /// <summary>中のプロセスが 0 になるまで待つ(上限まで。0 になれば true)。</summary>
        public bool WaitUntilEmpty(TimeSpan timeout)
        {
            var watch = Stopwatch.StartNew();
            while (ActiveProcesses > 0)
            {
                if (watch.Elapsed >= timeout)
                {
                    return false;
                }
                Thread.Sleep(50); // ポーリング(終了の通知を待つ手段は IOCP が要るので、この用途では短い間隔の確認で足りる)
            }
            return true;
        }

        public void Dispose()
        {
            IntPtr handle = Interlocked.Exchange(ref _handle, IntPtr.Zero);
            if (handle != IntPtr.Zero)
            {
                CloseHandle(handle); // kill-on-close: 残っているプロセスはここで止まる
            }
        }

        private IntPtr Handle => _handle != IntPtr.Zero ? _handle : throw new ObjectDisposedException(nameof(ProcessJob));

        // ===== Win32 =====

        private const uint JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x2000;
        private const int JobObjectBasicAccountingInformation = 1;
        private const int JobObjectExtendedLimitInformation = 9;

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_BASIC_ACCOUNTING_INFORMATION
        {
            public long TotalUserTime;
            public long TotalKernelTime;
            public long ThisPeriodTotalUserTime;
            public long ThisPeriodTotalKernelTime;
            public uint TotalPageFaultCount;
            public uint TotalProcesses;
            public uint ActiveProcesses;
            public uint TotalTerminatedProcesses;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_BASIC_LIMIT_INFORMATION
        {
            public long PerProcessUserTimeLimit;
            public long PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize;
            public UIntPtr MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass;
            public uint SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct IO_COUNTERS
        {
            public ulong ReadOperationCount;
            public ulong WriteOperationCount;
            public ulong OtherOperationCount;
            public ulong ReadTransferCount;
            public ulong WriteTransferCount;
            public ulong OtherTransferCount;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        {
            public JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
            public IO_COUNTERS IoInfo;
            public UIntPtr ProcessMemoryLimit;
            public UIntPtr JobMemoryLimit;
            public UIntPtr PeakProcessMemoryUsed;
            public UIntPtr PeakJobMemoryUsed;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr CreateJobObjectW(IntPtr lpJobAttributes, string? lpName);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool SetInformationJobObject(
            IntPtr hJob, int jobObjectInfoClass, ref JOBOBJECT_EXTENDED_LIMIT_INFORMATION lpJobObjectInfo, uint cbJobObjectInfoLength);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool QueryInformationJobObject(
            IntPtr hJob, int jobObjectInfoClass, out JOBOBJECT_BASIC_ACCOUNTING_INFORMATION lpJobObjectInfo,
            uint cbJobObjectInfoLength, IntPtr lpReturnLength);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AssignProcessToJobObject(IntPtr hJob, IntPtr hProcess);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool TerminateJobObject(IntPtr hJob, uint uExitCode);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr hObject);
    }
}
