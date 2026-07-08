using System.Collections.Generic;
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
        /// 表示モード名。先頭 8 個はインデックス = r.DebugView の CVar 値(C++ DebugViewMode と一致)。
        /// 末尾の "Path Traced" だけは別系統(r.PathTracer)で、選択時は r.DebugView を 0 に戻す。
        /// </summary>
        public IReadOnlyList<string> ViewModes { get; } = new[]
        {
            "Lit", "Albedo", "Normal", "Roughness", "Metallic", "Depth", "SSAO", "SceneColorHDR",
            "Path Traced",
        };

        /// <summary>"Path Traced" のインデックス(r.DebugView 系列の直後 = 末尾)。</summary>
        private const int PathTracedModeIndex = 8;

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
            if (value < 0)
            {
                return;
            }
            if (value == PathTracedModeIndex)
            {
                // パストレーサはバッファ可視化(r.DebugView)と別系統。可視化を解除して有効化する。
                _viewport.SetDebugViewMode(0);
                _viewport.SetPathTracerEnabled(true);
            }
            else
            {
                _viewport.SetPathTracerEnabled(false);
                _viewport.SetDebugViewMode(value);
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
