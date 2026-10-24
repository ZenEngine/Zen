using System;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using ZenEditor.Core;

namespace ZenEditor.App
{
    /// <summary>
    /// About / バグ報告用のバージョン情報。真実の出所:
    ///  - エディタ版 = ZenEditor.App の AssemblyInformationalVersion(無ければ AssemblyVersion)。
    ///    値の出所はエンジンのルートの Engine.json の "version"(csproj がビルド時に埋め込む)
    ///  - コミット/ブランチ = ビルド時に csproj の Target が git から埋める AssemblyMetadata(ZenGitCommit / ZenGitBranch)。
    ///    InformationalVersion に "+sha" が付いていればそちらを優先。git が無い環境では "-"
    ///  - 構成 = AssemblyConfiguration(Debug / Release)
    ///  - .NET / OS = RuntimeInformation、Avalonia = Avalonia.Base の InformationalVersion
    /// </summary>
    public static class EditorVersionInfo
    {
        private static readonly Assembly App = typeof(EditorVersionInfo).Assembly;

        public static string EditorVersion { get; } = InformationalVersionOf(App, stripCommit: true);

        public static string Commit { get; } = ResolveCommit();

        public static string Branch { get; } = Metadata("ZenGitBranch") ?? "-";

        public static string Configuration { get; } =
            App.GetCustomAttribute<AssemblyConfigurationAttribute>()?.Configuration ?? "-";

        public static string DotNetVersion { get; } = RuntimeInformation.FrameworkDescription;

        public static string AvaloniaVersion { get; } =
            InformationalVersionOf(typeof(Avalonia.Application).Assembly, stripCommit: true);

        public static string OsDescription { get; } =
            $"{RuntimeInformation.OSDescription} ({RuntimeInformation.OSArchitecture})";

        /// <summary>エディタ exe(エントリアセンブリ)の書き込み時刻 = ビルド時刻の近似。取れなければ null。</summary>
        public static DateTime? BuildTimestampUtc { get; } = ReadBuildTimestamp();

        public static string EditorDir { get; } = AppContext.BaseDirectory;

        /// <summary>スプラッシュ画面などの短い表示 "V 0.1.0 (281d3a0)"(ソースからビルドするので同じ版でもコミットで見分ける)。</summary>
        public static string ShortLabel { get; } = FormatShortLabel(EditorVersion, Commit);

        internal static string FormatShortLabel(string version, string commit) =>
            string.IsNullOrEmpty(commit) || commit == "-"
                ? $"V {version}"
                : $"V {version} ({(commit.Length > 7 ? commit[..7] : commit)})";

        /// <summary>Copy ボタン用のプレーンテキスト一覧(キー: 値、1 行 1 項目)。</summary>
        public static string FormatReport(ZenProject project)
        {
            var sb = new StringBuilder();
            void Line(string key, string value) => sb.Append(key).Append(": ").AppendLine(value);
            Line("Zen Editor", EditorVersion);
            Line("Commit", Commit);
            Line("Branch", Branch);
            Line("Configuration", Configuration);
            Line("Built", BuildTimestampUtc is { } t ? t.ToString("u") : "-");
            Line(".NET", DotNetVersion);
            Line("Avalonia", AvaloniaVersion);
            Line("OS", OsDescription);
            Line("Project", project.Name);
            Line("Project file", string.IsNullOrEmpty(project.FilePath) ? "-" : project.FilePath);
            Line("EngineVersion", string.IsNullOrEmpty(project.EngineVersion) ? "-" : project.EngineVersion);
            Line("FileVersion", project.FileVersion.ToString());
            Line("Editor dir", EditorDir);
            return sb.ToString();
        }

        private static string ResolveCommit()
        {
            // "1.2.3+abcdef123456" 形式なら "+" 以降がソース版(SDK の SourceRevisionId 規約)。
            string? info = App.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
            int plus = info?.IndexOf('+') ?? -1;
            if (plus >= 0 && plus + 1 < info!.Length)
            {
                return info[(plus + 1)..];
            }
            return Metadata("ZenGitCommit") ?? "-";
        }

        private static string? Metadata(string key)
        {
            string? value = App.GetCustomAttributes<AssemblyMetadataAttribute>()
                .FirstOrDefault(a => a.Key == key)?.Value;
            return string.IsNullOrWhiteSpace(value) ? null : value.Trim();
        }

        private static string InformationalVersionOf(Assembly assembly, bool stripCommit)
        {
            string? info = assembly.GetCustomAttribute<AssemblyInformationalVersionAttribute>()?.InformationalVersion;
            if (string.IsNullOrWhiteSpace(info))
            {
                return assembly.GetName().Version?.ToString() ?? "-";
            }
            int plus = info.IndexOf('+');
            return stripCommit && plus > 0 ? info[..plus] : info;
        }

        private static DateTime? ReadBuildTimestamp()
        {
            try
            {
                string? path = Assembly.GetEntryAssembly()?.Location;
                if (string.IsNullOrEmpty(path))
                {
                    path = App.Location;
                }
                return string.IsNullOrEmpty(path) || !File.Exists(path) ? null : File.GetLastWriteTimeUtc(path);
            }
            catch
            {
                return null;
            }
        }
    }
}
