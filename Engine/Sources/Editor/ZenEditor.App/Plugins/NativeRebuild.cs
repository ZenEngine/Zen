using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.App.Plugins
{
    /// <summary>
    /// プラグインの選択を変えた後の「プロジェクトファイルの生成 → ネイティブのビルド」(Docs/Design/Plugins.md §3)。
    /// エディタがランタイムを起動する前(起動のスプラッシュ)に走らせる = ランタイムの exe / DLL を掴んでいない。
    /// 出力は <see cref="LogFile"/> へ書く(起動途中なので Output Log はまだ無い)。
    /// </summary>
    internal sealed class NativeRebuild
    {
        // エディタが起動するランタイムと同じ構成(RuntimeSettings の既定: Debug のエディタ → debug、Release → retail)。
#if DEBUG
        private const string Configuration = "Debug";
#else
        private const string Configuration = "Retail";
#endif

        private readonly string _engineRoot;
        private readonly string _projectFile;

        public NativeRebuild(string engineRoot, string projectFile, string logFile)
        {
            _engineRoot = engineRoot;
            _projectFile = projectFile;
            LogFile = logFile;
        }

        public string LogFile { get; }

        /// <summary>生成だけ(解決結果 ResolvedPlugins.json が更新される)。無効な依存があると失敗する(= 次に聞く)。</summary>
        public Task<bool> GenerateAsync(CancellationToken cancellationToken)
        {
            string sharpmake = Path.Combine(_engineRoot, "Binaries", "tools", "Sharpmake.Application.exe");
            string repositoryRoot = Directory.GetParent(_engineRoot)!.FullName;
            return RunAsync(sharpmake,
                $"\"/sources('Engine/Zen.Main.sharpmake.cs')\" \"/project('{_projectFile.Replace('\\', '/')}')\"",
                repositoryRoot, cancellationToken);
        }

        public async Task<bool> BuildAsync(CancellationToken cancellationToken)
        {
            string? msbuild = await FindMsBuildAsync(cancellationToken);
            if (msbuild == null)
            {
                await AppendLogAsync("MSBuild が見つかりません(vswhere で Microsoft.Component.MSBuild を探しました)。");
                return false;
            }
            string solution = Path.Combine(_engineRoot, "Zen_Win64_DirectX12.sln");
            return await RunAsync(msbuild,
                $"\"{solution}\" /t:Build /m /v:m /nologo /p:Configuration={Configuration} /p:Platform=x64",
                _engineRoot, cancellationToken);
        }

        private static async Task<string?> FindMsBuildAsync(CancellationToken cancellationToken)
        {
            string vswhere = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86),
                "Microsoft Visual Studio", "Installer", "vswhere.exe");
            if (!File.Exists(vswhere))
            {
                return null;
            }
            var start = new ProcessStartInfo(vswhere,
                "-latest -requires Microsoft.Component.MSBuild -find MSBuild\\**\\Bin\\MSBuild.exe")
            {
                RedirectStandardOutput = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using Process process = Process.Start(start)!;
            string output = await process.StandardOutput.ReadToEndAsync(cancellationToken);
            await process.WaitForExitAsync(cancellationToken);
            return output.Split('\n', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries).FirstOrDefault(File.Exists);
        }

        private async Task<bool> RunAsync(string exe, string arguments, string workingDirectory, CancellationToken cancellationToken)
        {
            await AppendLogAsync($"> {exe} {arguments}");
            var start = new ProcessStartInfo(exe, arguments)
            {
                WorkingDirectory = workingDirectory,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using Process process = Process.Start(start)!;
            Task<string> stdout = process.StandardOutput.ReadToEndAsync(cancellationToken);
            Task<string> stderr = process.StandardError.ReadToEndAsync(cancellationToken);
            await process.WaitForExitAsync(cancellationToken);
            await AppendLogAsync(await stdout + await stderr + $"(exit {process.ExitCode})");
            return process.ExitCode == 0;
        }

        private async Task AppendLogAsync(string text)
        {
            Directory.CreateDirectory(Path.GetDirectoryName(LogFile)!);
            await File.AppendAllTextAsync(LogFile, text + Environment.NewLine, Encoding.UTF8);
        }
    }
}
