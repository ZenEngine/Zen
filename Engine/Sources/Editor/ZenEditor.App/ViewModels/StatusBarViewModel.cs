using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using ZenEditor.Core.Services;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// ステータスバー(MainWindow 下端)の VM。<see cref="IProgressService"/> を購読し、進行中の
    /// 長時間処理(FBX インポート / マテリアル・テクスチャ cook)を進捗バー付きで表示する。
    /// 複数処理が同時進行するときは最新更新の 1 件を主表示し、残数を「+N」で示す。
    /// バーは常設(処理の有無でレイアウトがずれない)。処理が無いときは <see cref="IdleTitle"/> だけを出す。
    /// </summary>
    public sealed partial class StatusBarViewModel : ObservableObject
    {
        private readonly IProgressService _progress;

        [ObservableProperty]
        public partial bool IsBusy { get; set; }

        /// <summary>処理が無いときの表示。</summary>
        public const string IdleTitle = "準備完了";

        [ObservableProperty]
        public partial string Title { get; set; } = IdleTitle;

        [ObservableProperty]
        public partial string Status { get; set; } = string.Empty;

        [ObservableProperty]
        public partial int Current { get; set; }

        [ObservableProperty]
        public partial int Total { get; set; }

        /// <summary>件数不明(スピナー)か。false = 確定バー。</summary>
        [ObservableProperty]
        public partial bool IsIndeterminate { get; set; } = true;

        /// <summary>"12/132" 形式(不確定時は空)。</summary>
        [ObservableProperty]
        public partial string CountText { get; set; } = string.Empty;

        /// <summary>同時進行の残数表示("+2"。1 件のみは空)。</summary>
        [ObservableProperty]
        public partial string ExtraText { get; set; } = string.Empty;

        public StatusBarViewModel(IProgressService progress)
        {
            _progress = progress;
            _progress.Changed += OnChanged;
        }

        // 進捗ハブは任意スレッドから発火する → UI スレッドへマーシャリングして表示を再計算する。
        private void OnChanged() => Dispatcher.UIThread.Post(Refresh);

        private void Refresh()
        {
            System.Collections.Generic.IReadOnlyList<ProgressSnapshot> ops = _progress.ActiveOperations;
            if (ops.Count == 0)
            {
                // 常設のバーを「準備完了」へ戻す(前の処理の文言・件数を残さない)。
                IsBusy = false;
                Title = IdleTitle;
                Status = string.Empty;
                CountText = string.Empty;
                ExtraText = string.Empty;
                return;
            }

            ProgressSnapshot latest = ops[ops.Count - 1]; // 末尾 = 最新更新
            IsBusy = true;
            Title = latest.Title;
            Status = latest.Status;
            Current = latest.Current;
            Total = latest.Total;
            IsIndeterminate = !latest.IsDeterminate;
            CountText = latest.IsDeterminate ? $"{latest.Current}/{latest.Total}" : string.Empty;
            ExtraText = ops.Count > 1 ? $"+{ops.Count - 1}" : string.Empty;
        }
    }
}
