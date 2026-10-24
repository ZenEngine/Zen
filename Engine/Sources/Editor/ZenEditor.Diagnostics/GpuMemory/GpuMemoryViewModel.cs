using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Mvvm;
using ZenEditor.UI;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>
    /// VRAM ビュー(Tools &gt; GPU Memory)。ダンプを取る / 開く → 木を組む → Treemap で見せる。
    /// 注目している節(Focus)の中を Treemap に描き、子のある節をクリックするとその中へ入る。上の帯(パンくず)で戻る。
    /// </summary>
    public sealed partial class GpuMemoryViewModel : ObservableObject, IEditorTabDocument
    {
        private readonly IGpuMemoryDumpSource _source;
        private readonly IFileDialogService? _dialogs;

        public GpuMemoryViewModel(IGpuMemoryDumpSource source, IFileDialogService? dialogs = null)
        {
            _source = source;
            _dialogs = dialogs;
        }

        public string TabTitle => "GPU Memory";

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(Summary))]
        public partial GpuMemorySnapshot? Snapshot { get; set; }

        [ObservableProperty]
        public partial GpuMemoryNode? Root { get; set; }

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(Breadcrumb))]
        [NotifyCanExecuteChangedFor(nameof(ZoomOutCommand))]
        public partial GpuMemoryNode? Focus { get; set; }

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(HoverText))]
        public partial GpuMemoryNode? Hovered { get; set; }

        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(SelectedText))]
        [NotifyPropertyChangedFor(nameof(SelectedTransientTextures))]
        [NotifyPropertyChangedFor(nameof(HasSelectedTransientTextures))]
        public partial GpuMemoryNode? Selected { get; set; }

        [ObservableProperty]
        public partial string Status { get; set; } = "Capture でランタイムから取得するか、Open で保存済みのダンプを開いてください。";

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(CaptureCommand))]
        public partial bool IsBusy { get; set; }

        /// <summary>パンくず(ルート → 注目している節)。</summary>
        public string Breadcrumb => Focus == null ? string.Empty : string.Join(" › ", Focus.PathFromRoot().Select(n => n.Name));

        /// <summary>上の帯の要約(OS の使用量・予算・確保した量・一時ヒープ)。</summary>
        public string Summary
        {
            get
            {
                if (Snapshot == null)
                {
                    return string.Empty;
                }
                long transientSize = Snapshot.TransientHeaps.Sum(h => h.SizeBytes);
                long transientPeak = Snapshot.TransientHeaps.Sum(h => Math.Min(h.PeakUsedBytes, h.SizeBytes));
                long transientLogical = Snapshot.TransientTextures.Sum(t => t.SizeBytes);
                return $"OS の使用量 {GpuMemoryFormat.Bytes(Snapshot.OsUsageBytes)} / 予算 {GpuMemoryFormat.Bytes(Snapshot.OsBudgetBytes)}"
                    + $"  ・ 確保した量 {GpuMemoryFormat.Bytes(Snapshot.AccountedBytes)}"
                    + $"  ・ 一時ヒープ {GpuMemoryFormat.Bytes(transientSize)}(ピーク {GpuMemoryFormat.Bytes(transientPeak)} / "
                    + $"論理 {GpuMemoryFormat.Bytes(transientLogical)})"
                    + $"  ・ {Snapshot.CapturedAt} フレーム {Snapshot.FrameIndex} [{Snapshot.Backend}]";
            }
        }

        public string HoverText => Describe(Hovered);

        public string SelectedText => Describe(Selected);

        public bool HasSelectedTransientTextures => Selected?.TransientTextures.Count > 0;

        /// <summary>選んだ一時ヒープに置いたテクスチャ(論理サイズ。重なるので面積にしない)。</summary>
        public IReadOnlyList<string> SelectedTransientTextures =>
            Selected == null
                ? Array.Empty<string>()
                : Selected.TransientTextures
                    .Select(t => $"{GpuMemoryFormat.Bytes(t.SizeBytes),10}  +{GpuMemoryFormat.Bytes(t.OffsetBytes),-10} {t.Name}")
                    .ToList();

        [RelayCommand(CanExecute = nameof(CanCapture))]
        private async Task CaptureAsync()
        {
            IsBusy = true;
            Status = "ランタイムからダンプを取得中…";
            try
            {
                Apply(await _source.CaptureAsync());
            }
            finally
            {
                IsBusy = false;
            }
        }

        private bool CanCapture() => !IsBusy;

        [RelayCommand]
        private async Task OpenAsync()
        {
            if (_dialogs == null)
            {
                Status = "ファイル選択が使えません";
                return;
            }
            IReadOnlyList<string> picked = await _dialogs.PickOpenFilesAsync(new FileDialogOptions
            {
                Title = "GPU メモリのダンプを開く",
                Filters = [new FileTypeFilter("GPU Memory Dump", ".json")],
                InitialDirectory = _source.DumpDirectory,
            });
            if (picked.Count > 0)
            {
                Apply(await _source.LoadAsync(picked[0]));
            }
        }

        /// <summary>ダンプを読み込んで表示する(取得・ファイルの両方の経路の終点)。</summary>
        public void Load(GpuMemorySnapshot snapshot, string label)
        {
            Snapshot = snapshot;
            Root = GpuMemoryTreeBuilder.Build(snapshot);
            Focus = Root;
            Selected = null;
            Hovered = null;
            Status = label;
        }

        /// <summary>矩形をクリックした: 子があればその中へ入り、無ければ選ぶ。</summary>
        [RelayCommand]
        private void Activate(GpuMemoryNode? node)
        {
            if (node == null)
            {
                return;
            }
            Selected = node;
            if (node.Children.Count > 0)
            {
                Focus = node;
            }
        }

        [RelayCommand(CanExecute = nameof(CanZoomOut))]
        private void ZoomOut()
        {
            if (Focus?.Parent != null)
            {
                Focus = Focus.Parent;
            }
        }

        private bool CanZoomOut() => Focus?.Parent != null;

        private void Apply(GpuMemoryDumpResult result)
        {
            if (result.Snapshot != null)
            {
                Load(result.Snapshot, $"読み込みました: {result.Path}");
            }
            else
            {
                Status = result.Error ?? "ダンプを取得できませんでした";
            }
        }

        private string Describe(GpuMemoryNode? node)
        {
            if (node == null)
            {
                return string.Empty;
            }
            long total = Root?.Bytes ?? 0;
            string share = total > 0 ? $"{100.0 * node.Bytes / total:0.0}%" : "-";
            string text = $"{node.Name}  {GpuMemoryFormat.Bytes(node.Bytes)}(全体の {share})";
            if (node.Children.Count > 0)
            {
                text += $"  子 {node.Children.Count} 件";
            }
            if (!string.IsNullOrEmpty(node.Detail))
            {
                text += $"  — {node.Detail}";
            }
            return text;
        }
    }
}
