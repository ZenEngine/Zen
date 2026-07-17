using System.Collections.Generic;
using System.Linq;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.App.Viewport;
using ZenEditor.Controls;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ビューポートパネルの ViewModel。表示モード(r.DebugView)の選択とプレースホルダ表示状態を持つ。
    /// ランタイムとのやり取り(IPC・埋め込みホストの管理)は <see cref="ViewportService"/> に委譲し、
    /// View(ViewportView)にはサービス依存を持たせない。
    /// </summary>
    public sealed partial class ViewportViewModel : ObservableObject
    {
        private readonly ViewportService _viewport;

        /// <summary>
        /// 表示モード = 表示名と r.DebugView の CVar 値の対応(C++ DebugViewMode と一致)。
        /// DebugView &lt; 0 は特別扱い = Path Traced(別系統 r.PathTracer。選択時は r.DebugView を 0 に戻す)。
        /// **リスト index と CVar 値は一致しない**(Meshlet/Hi-Z など一部モードは UI に出さないため、
        /// 各エントリが CVar 値を明示的に持つ)。
        /// </summary>
        private static readonly IReadOnlyList<(string Name, int DebugView)> Modes = new (string, int)[]
        {
            ("Lit", 0),
            ("Albedo", 1),
            ("Normal", 2),
            ("Roughness", 3),
            ("Metallic", 4),
            ("Depth", 5),
            ("SSAO", 6),
            ("SceneColorHDR", 7),
            // パイプライン帰属: 緑=VisBuffer/メッシュレット 赤=レガシー(=高速経路から落ちた物)暗=背景。
            ("Pipeline Attribution", 14),
            ("Path Traced", -1),
        };

        /// <summary>ComboBox に出す表示名(index は <see cref="Modes"/> と一致)。</summary>
        public IReadOnlyList<string> ViewModes { get; } = Modes.Select(m => m.Name).ToArray();

        /// <summary>選択中の表示モード。変更でランタイムへ r.DebugView を送る。</summary>
        [ObservableProperty]
        public partial int SelectedViewModeIndex { get; set; }

        /// <summary>ランタイム未接続(埋め込みなし)のときに表示するプレースホルダの可視状態。</summary>
        [ObservableProperty]
        public partial bool IsPlaceholderVisible { get; set; } = true;

        /// <summary>プレースホルダの案内文。exe 未解決なら起動不可の旨を出す。</summary>
        public string PlaceholderText { get; }

        public ViewportViewModel(ViewportService viewport)
        {
            _viewport = viewport;
            PlaceholderText = viewport.HasRuntimeExe
                ? "Launching runtime…"
                : "Runtime exe not found. Build a config (debug/profile/retail).";

            // 接続状態はサービスが集約する(埋め込みホストのイベント由来 = 非 UI スレッドあり)。
            viewport.StateChanged += OnViewportStateChanged;
            IsPlaceholderVisible = !viewport.IsRunning;
        }

        /// <summary>PIX の GPU フレームキャプチャ(gpu.capture)。--attachPIX 起動時のみ有効。</summary>
        [RelayCommand]
        private void CapturePix() => _viewport.CapturePixFrame();

        partial void OnSelectedViewModeIndexChanged(int value)
        {
            if (value < 0 || value >= Modes.Count)
            {
                return;
            }
            int debugView = Modes[value].DebugView;
            if (debugView < 0)
            {
                // パストレーサはバッファ可視化(r.DebugView)と別系統。可視化を解除して有効化する。
                _viewport.SetDebugViewMode(0);
                _viewport.SetPathTracerEnabled(true);
            }
            else
            {
                _viewport.SetPathTracerEnabled(false);
                _viewport.SetDebugViewMode(debugView);
            }
        }

        private void OnViewportStateChanged() =>
            Dispatcher.UIThread.Post(() => IsPlaceholderVisible = !_viewport.IsRunning);

        /// <summary>
        /// 埋め込みホストの受け取り。<see cref="NativeAppHost"/> はネイティブ窓の埋め込みという性質上
        /// View が生成・所有するため、View はこの仲介メソッドを呼ぶだけにする(サービスへは触れさせない)。
        /// exe パスの設定や終了時の後始末はサービス側(<see cref="ViewportService.Host"/>)が行う。
        /// </summary>
        public void AttachHost(NativeAppHost host) => _viewport.Host = host;
    }
}
