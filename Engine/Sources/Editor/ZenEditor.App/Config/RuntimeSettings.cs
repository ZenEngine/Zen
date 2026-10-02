using System.ComponentModel;
using ZenEditor.Reflection.Config;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Settings;

namespace ZenEditor.App.Config
{
    /// <summary>
    /// ランタイム起動時に有効化する GPU プロファイラ。**排他**(ランタイム側の <c>ResolveGpuProfilerBackend</c> が
    /// 起動引数から 1 つ選ぶ。<c>--attachPIX</c> があれば PIX 優先)。
    /// CPU 側(Tracy のゾーン/フレームマーク)は Debug 構成のコンパイル時トグルなので、ここでは切り替わらない。
    /// </summary>
    public enum RuntimeGpuProfiler
    {
        /// <summary>無効(既定)。計装のオーバーヘッドなし。</summary>
        None = 0,

        /// <summary>
        /// PIX(<c>--attachPIX</c>): パス名のマーカー + <b>GPU キャプチャ</b>(コンソール <c>gpu.capture</c> /
        /// ビューポートツールバーの PIX ボタン)が使えるようになる。
        /// 注意: PIX アタッチ下は GPU タイムスタンプが計装で大きく狂うので、時間の計測には使わない。
        /// </summary>
        PIX,

        /// <summary>
        /// Tracy(<c>--trace=gpu</c>): GPU タイムラインを Tracy GUI(クライアントと同版)へ送る。
        /// フレームキャプチャ(.wpix)は取れない。
        /// </summary>
        Tracy,
    }

    /// <summary>
    /// 埋め込みランタイム(<c>Zen-Entry.exe</c>)の起動設定(ユーザー単位)。
    /// Debug / Release それぞれに exe パスを**明示指定**できる。空(既定)なら「エディタと同じ構成」の
    /// dev レイアウト(<c>binaries/win64/&lt;config&gt;/Zen-Entry.exe</c>)を使う(解決は <c>RuntimeLocator</c>)。
    /// 明示指定があればそちらを優先する。保存は <see cref="SettingsFileAttribute"/>(PerUser)、
    /// Preferences 表示は <see cref="ISettingsUIProvider"/>。
    /// </summary>
    [SettingsFile(SettingsFileType.PerUser)]
    public sealed partial class RuntimeSettings : ObservableObject, ISettingsUIProvider
    {
        public RuntimeSettings()
        {
            NativeConfiguration = ZenEditor.Core.Assets.NativeConfiguration.Profile;
            CookToolsConfiguration = ZenEditor.Core.Assets.NativeConfiguration.Profile;
            DebugRuntimeExe = string.Empty;
            ReleaseRuntimeExe = string.Empty;
            RuntimeArguments = string.Empty;
            GpuProfiler = RuntimeGpuProfiler.None;
            TracyProfilerExe = string.Empty;
        }

        public string SettingsTitle => "Runtime";

        public int SettingsOrder => 10;

        /// <summary>
        /// ビューポートのランタイム(Zen-Entry)の構成。既定 Profile(最適化あり)。ゲーム / エンジンの C++ をデバッガで追うときに Debug。
        /// cook 用ツールの構成とは独立(ランタイムを Debug にしても cook は Profile のツールのまま = cook し直さない)。
        /// 環境変数 ZEN_NATIVE_CONFIG があればそちらが優先。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Native configuration")]
        [Category("Runtime")]
        [Description("ビューポートのランタイム(Zen-Entry)の構成。既定 Profile(最適化あり)。ゲーム / エンジンをデバッガで追うときは Debug"
            + "(binaries/win64/<構成>/Zen-Entry.exe が要る)。cook 用ツールの構成とは独立。環境変数 ZEN_NATIVE_CONFIG があればそちらが優先。")]
        [RequiresRestart(RestartScope.Runtime)]
        public partial ZenEditor.Core.Assets.NativeConfiguration NativeConfiguration { get; set; }

        /// <summary>
        /// cook 用ツール(binaries/tools/profile または binaries/tools)の構成。既定 Profile。Debug にするのは cooker 自体を追うときだけ
        /// (cook のキャッシュは構成ごとに別 = Debug のツールで cook した結果は Profile と混ざらない)。
        /// 環境変数 ZEN_COOK_TOOLS_CONFIG があればそちらが優先。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Cook tools configuration")]
        [Category("Runtime")]
        [Description("cook 用ツールの構成。既定 Profile。Debug は cooker のコードをデバッガで追うときだけ(cook のキャッシュは構成ごとに別なので、"
            + "切り替えると cook し直す)。環境変数 ZEN_COOK_TOOLS_CONFIG があればそちらが優先。")]
        [RequiresRestart(RestartScope.RuntimeAndEditor)] // cook 用ツールのパスは起動時に決まる
        public partial ZenEditor.Core.Assets.NativeConfiguration CookToolsConfiguration { get; set; }

        [ObservableProperty]
        [DisplayName("Debug runtime exe")]
        [Category("Runtime")]
        [Description("Debug ビルドのエディタが起動するランタイム exe。空なら Native configuration の構成(binaries/win64/<構成>/Zen-Entry.exe)。")]
        [FilePath(Extensions = "exe", Title = "Debug ランタイム exe を選択")]
        [RequiresRestart(RestartScope.Runtime)]
        public partial string DebugRuntimeExe { get; set; }

        [ObservableProperty]
        [DisplayName("Release runtime exe")]
        [Category("Runtime")]
        [Description("Release ビルドのエディタが起動するランタイム exe。空なら Native configuration の構成(binaries/win64/<構成>/Zen-Entry.exe)。")]
        [FilePath(Extensions = "exe", Title = "Release ランタイム exe を選択")]
        [RequiresRestart(RestartScope.Runtime)]
        public partial string ReleaseRuntimeExe { get; set; }

        [ObservableProperty]
        [DisplayName("Runtime arguments")]
        [Category("Runtime")]
        [Description("ランタイムの起動引数(例: --gpuvalidation)。exe パスではなく引数のみを書く。")]
        [RequiresRestart(RestartScope.Runtime)] // 起動引数 = 起動時にしか読まれない(UI が「要再起動」を出す)
        public partial string RuntimeArguments { get; set; }

        /// <summary>
        /// GPU プロファイラ(排他。<see cref="RuntimeGpuProfiler"/>)。起動引数へ <c>--attachPIX</c> /
        /// <c>--trace=gpu</c> を足す形で効く。<see cref="RuntimeArguments"/> に同じ指定を手書きしてあれば
        /// そちらを尊重して二重に足さない(<c>RuntimeLaunchConfig.BuildArguments</c>)。
        /// </summary>
        [ObservableProperty]
        [DisplayName("GPU profiler")]
        [Category("Profiling")]
        [Description("ランタイム起動時に有効化する GPU プロファイラ(排他)。PIX = マーカー + GPU キャプチャ"
            + "(gpu.capture / ツールバーの PIX ボタン。ただし PIX 下は GPU 時間の計測値が狂う)。"
            + "Tracy = GPU タイムライン(Tracy GUI で接続。キャプチャは取れない)。"
            + "CPU 側の Tracy は Debug 構成のコンパイル時トグルなのでここでは変わらない。")]
        [RequiresRestart(RestartScope.Runtime)]
        public partial RuntimeGpuProfiler GpuProfiler { get; set; }

        /// <summary>
        /// Tracy プロファイラ GUI(<c>tracy-profiler.exe</c>)。Tools ▸ Open Tracy Profiler が起動する。
        /// 空なら探索(<c>Engine/binaries/tools</c> → <c>Thirdparty/tracy/profiler</c> のビルド出力)= <c>TracyProfilerLocator</c>。
        /// **クライアント(ランタイム)と同じ版**でないとプロトコル不一致で接続できないので、自動ダウンロードはしない
        /// (同梱の <c>Thirdparty/tracy</c> の版に合わせて自分で用意する)。再起動は不要(起動時に読む値ではない)。
        /// </summary>
        [ObservableProperty]
        [DisplayName("Tracy profiler exe")]
        [Category("Profiling")]
        [Description("Tracy プロファイラ GUI(tracy-profiler.exe)。空なら Engine/binaries/tools と "
            + "Engine/Thirdparty/tracy/profiler のビルド出力を探索する。クライアントと同じ版であること"
            + "(版が違うと接続できない。必要な版は Tools ▸ Open Tracy Profiler が通知で出す)。")]
        [FilePath(Extensions = "exe", Title = "tracy-profiler.exe を選択")]
        public partial string TracyProfilerExe { get; set; }
    }
}
