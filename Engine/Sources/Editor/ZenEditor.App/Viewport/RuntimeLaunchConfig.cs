using System;
using System.IO;
using ZenEditor.App.Config;
using ZenEditor.Core;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// 埋め込みランタイム(<c>Zen-Entry.exe</c>)の起動設定(exe パス + 引数)を組み立てる**単一の場所**。
    ///
    /// <para>
    /// 起動時(composition root)と、設定変更後の再起動(<c>Viewport.Restart</c>)の両方がここを通る。
    /// 片方にしか無い引数があると「再起動したのに挙動が違う」という再現しにくい差になるため、分岐を二重に書かない。
    /// </para>
    /// </summary>
    internal static class RuntimeLaunchConfig
    {
        /// <summary>
        /// 起動引数を組み立てる(ユーザー設定 + エディタが必ず付ける分)。
        /// パスは引用しない —— ランタイムの CommandLine は引用符を剥がさないため(空白入りパスは非対応)。
        /// </summary>
        public static string BuildArguments(
            RuntimeSettings settings, bool hasProject, string projectDir, string scriptsDir, string gameAssemblyFile)
        {
            string arguments = settings.RuntimeArguments;

            // GPU プロファイラ(設定の Profiling ▸ GPU profiler)。ランタイムは起動引数からバックエンドを 1 つ選ぶ
            // (排他。--attachPIX があれば PIX 優先)ので、ここでは選ばれた 1 つだけを足す。
            // 手書きの RuntimeArguments に同じ指定があればそちらを尊重する(二重指定で挙動が読めなくなるのを防ぐ)。
            if (!HasGpuProfilerArgument(arguments))
            {
                arguments = settings.GpuProfiler switch
                {
                    RuntimeGpuProfiler.PIX => $"{arguments} --attachPIX",
                    RuntimeGpuProfiler.Tracy => $"{arguments} --trace=gpu",
                    _ => arguments,
                };
            }

            // 埋め込みビューポート起動の印。ランタイムは窓を画面外に生成し、SetParent される前に
            // トップレベルとして一瞬既定位置に現れる「フラッシュ」を防ぐ(発見・埋め込みは可視で成立)。
            arguments = $"{arguments} --embedded";

            // プロジェクトルートをランタイムへ渡す(ランタイムが SetProjectDirectory → 出力が
            // {Project}/Saved に揃う。RenderGraph ダンプ/スクショの保存先がエディタと一致)。
            if (hasProject)
            {
                arguments = $"{arguments} --project={projectDir}";

                // C# スクリプトプロジェクト(Scripts/*.csproj)があれば --scripts を自動付与する。
                // Game.dll 未ビルドでもランタイム側が file watch して初回ビルドを拾う。
                if (Directory.Exists(scriptsDir) && Directory.GetFiles(scriptsDir, "*.csproj").Length > 0)
                {
                    arguments = $"{arguments} --scripts={gameAssemblyFile}";
                }
            }
            return arguments;
        }

        /// <summary>
        /// 起動引数に GPU プロファイラの指定が既に手書きされているか(<c>--attachPIX</c> / <c>--trace=</c>)。
        /// </summary>
        private static bool HasGpuProfilerArgument(string arguments) =>
            arguments.Contains("attachPIX", StringComparison.OrdinalIgnoreCase)
            || arguments.Contains("--trace", StringComparison.OrdinalIgnoreCase);

        /// <summary>現在のエディタのパス構成で <see cref="BuildArguments"/> を呼ぶ。</summary>
        public static string BuildArguments(RuntimeSettings settings) => BuildArguments(
            settings, EditorPaths.HasProject, EditorPaths.ProjectDir,
            EditorPaths.ProjectScriptsDir, EditorPaths.ProjectGameAssemblyFile);

        /// <summary>
        /// 設定をビューポートへ反映する(次の起動から効く)。exe が解決できなければ例外
        /// (誤設定を黙って握りつぶさない。呼び出し側がログ/トーストにする)。
        /// </summary>
        public static void Apply(ViewportService viewport, RuntimeSettings settings)
        {
            viewport.ExePath = RuntimeLocator.ResolveRuntimeExe(settings);
            viewport.Arguments = BuildArguments(settings);
        }
    }
}
