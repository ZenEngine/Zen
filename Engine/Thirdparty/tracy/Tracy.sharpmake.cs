using Sharpmake;

namespace Zen
{
    // Tracy プロファイラのクライアント。CPUプロファイリングのバックエンド([[Profiler.h]])。
    //
    // 既定ビルドには組み込まない(このプロジェクトはソリューションに追加せず、誰も依存しない)。
    // プロファイルしたいときに:
    //   1) Zen.Solution に AddProject<TracyProject> し、計測したいモジュールから
    //      conf.AddPublicDependency<TracyProject>(target) する。
    //   2) そのモジュールの Defines に ZEN_PROFILE_ENABLED=1 / ZEN_PROFILE_BACKEND_TRACY / TRACY_ENABLE を足す。
    // クライアントの実体は public/TracyClient.cpp(アマルガメーション)1ファイルのみ。
    [Sharpmake.Generate]
    public class TracyProject : CommonProject
    {
        public TracyProject()
        {
            AddTargets(CommonTarget.GetDefaultTargets());
            Name = "Tracy";
            SourceRootPath = @"[project.SharpmakeCsPath]/public";
        }

        public override void ConfigureAll(Configuration conf, CommonTarget target)
        {
            base.ConfigureAll(conf, target);

            conf.SolutionFolder = "Thirdparty";
            conf.Output = Configuration.OutputType.Lib;

            // サードパーティのアマルガメーションなので、警告をエラー扱いにしない(最適化構成で出る警告で
            // ビルドを落とさないため)。自分のコードの /WX は別途維持される。
            conf.Options.Add(Options.Vc.General.TreatWarningsAsErrors.Disable);

            // 利用側はこの include パスから <tracy/Tracy.hpp> を引く。
            conf.IncludePaths.Add(@"[project.SharpmakeCsPath]/public");

            // public/TracyClient.cpp だけをコンパイルする。
            // client/ common/ libbacktrace/ 配下は TracyClient.cpp から #include されるため個別コンパイルしない
            // (個別にコンパイルすると重複定義になる)。
            conf.SourceFilesBuildExcludeRegex.Add(@"[/\\](client|common|libbacktrace)[/\\]");

            // DbgHelp はスレッドセーフでないので、Zen の StackWalk(assert のスタック解決)と同じロックを使わせる。
            // Tracy は ZenDbgHelpInit/Lock/Unlock(Core: WindowsStackWalk.cpp)を呼ぶ。所有の約束は WindowsStackWalk.h。
            if (target.Platform == Platform.win64)
            {
                conf.Defines.Add("TRACY_DBGHELP_LOCK=ZenDbgHelp");
            }

            // TRACY_ENABLE は Debug / Profile 構成で全体に定義される(CommonProject.ConfigureProfiler)。
            // → Debug / Profile ではクライアント実体が有効、Retail / Asan では空に潰れる。

            // Debug(=モジュラーDLL)では Tracy クライアント実体を Core.dll に同居・export する(状態は単一)。
            // TRACY_EXPORTS でこの .lib のオブジェクトの tracy API に dllexport を付け、Core.dll がリンクすると
            // Core.dll から tracy シンボルが export される。ExportSymbolThroughProject で「symbol は Core 経由」と宣言し、
            // 消費側は Core.dll の import lib(+ Core が配る TRACY_IMPORTS)から取る。Tracy 実体は常に1個。
            if (target.Optimization == Optimization.Debug)
            {
                conf.Defines.Add("TRACY_EXPORTS");
                conf.ExportSymbolThroughProject = typeof(CoreProject);
            }
        }
    }
}
