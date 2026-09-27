using System.Collections;
using Avalonia.Controls;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;

namespace ZenEditor.UI
{
    /// <summary>
    /// タブホスト(<see cref="EditorTabHostPanel"/>)の 1 タブ。アセットエディタ 1 枚
    /// (コンテンツ+タイトル+任意のメニューバー項目)を表す。タブはドラッグで並べ替え/別窓へ分離/
    /// 他窓(メインウィンドウ含む)へ合流できるため、呼び出し側は窓ではなくこのタブを寿命の単位として
    /// 扱う(クローズ通知は <see cref="Closed"/>)。
    /// </summary>
    public sealed partial class EditorTab : ObservableObject
    {
        /// <summary>タブ見出し(アセット名等)。ホスト窓のタイトルにも反映される。</summary>
        [ObservableProperty]
        public partial string Title { get; set; } = string.Empty;

        /// <summary>見出しの先頭に表示するアイコン。未指定なら余白も確保しない。</summary>
        [ObservableProperty]
        [NotifyPropertyChangedFor(nameof(HasIcon))]
        public partial IImage? Icon { get; set; }

        public bool HasIcon => Icon != null;

        /// <summary>
        /// このタブがアクティブな間、ホストのメニューバーに出す項目
        /// (AvaloniaMenuFactory.BuildItems の結果等)。null ならメニューバー非表示。
        /// </summary>
        [ObservableProperty]
        public partial IEnumerable? MenuItems { get; set; }

        /// <summary>未保存の編集があるか。タブ見出しの横に「*」が出る。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>アクティブ(前面表示中)か。ホストが管理する。</summary>
        [ObservableProperty]
        public partial bool IsActive { get; internal set; }

        /// <summary>
        /// 注意喚起の点滅中か(<see cref="RequestAttention"/> が駆動。タブ見出しの attention スタイルが反応)。
        /// </summary>
        [ObservableProperty]
        public partial bool IsAttention { get; private set; }

        /// <summary>
        /// 重複オープン検出のキー(通常はアセット id)。null = 重複可(ツール窓等)。
        /// 同じキーのタブが既に開いていれば <see cref="EditorTabWindow.TryActivateExisting"/> が
        /// 新規オープンの代わりにこのタブを前面化する。
        /// </summary>
        public object? DedupeKey { get; set; }

        /// <summary>タブの中身。タブ移動時はホスト間でビジュアルツリーごと移設される。</summary>
        public required Control Content { get; init; }

        /// <summary>
        /// 常設タブ(メインウィンドウのレベルエディタ等)。閉じるボタン無し・ドラッグ分離不可。
        /// </summary>
        public bool IsPermanent { get; init; }

        /// <summary>
        /// タブ化契約経由(<see cref="EditorTabWindow.Open(Avalonia.Controls.Control, IEditorTabDocument, object?)"/>)で
        /// 開いたときのドキュメント(VM)。既存タブの再利用時(<see cref="EditorTabWindow.Find"/>)に
        /// 呼び出し側が引く — ReferenceViewer の中心差し替え等。
        /// </summary>
        public IEditorTabDocument? Document { get; internal set; }

        /// <summary>現在このタブを載せているホスト(未表示/クローズ後は null)。</summary>
        public EditorTabHostPanel? Host { get; internal set; }

        /// <summary>Closed 通知済みか。閉じたタブは再利用できない。</summary>
        public bool IsClosed { get; private set; }

        /// <summary>タブが閉じた(X ボタン/ホスト窓クローズ)。購読解除・セッション終了はここで。</summary>
        public event Action? Closed;

        /// <summary>タブを前面化する(ホスト窓ごとアクティブ化)。</summary>
        public void Activate() => Host?.ActivateTab(this, activateWindow: true);

        /// <summary>
        /// タブ見出しを数回点滅させ「ここにある」を視認させる(既存タブへの誘導時)。
        /// UI スレッドから呼ぶこと(Activate と同じ文脈)。実行中の再要求は無視(点滅の重畳を避ける)。
        /// </summary>
        public async void RequestAttention()
        {
            if (_attentionCancellation != null || IsClosed)
            {
                return;
            }
            var cancellation = new CancellationTokenSource();
            _attentionCancellation = cancellation;
            try
            {
                for (int i = 0; i < 3; i++)
                {
                    IsAttention = true;
                    await Task.Delay(170, cancellation.Token);
                    IsAttention = false;
                    await Task.Delay(120, cancellation.Token);
                }
            }
            catch (OperationCanceledException) when (cancellation.IsCancellationRequested)
            {
                // Closing a tab cancels the visual cue immediately.
            }
            finally
            {
                IsAttention = false;
                if (ReferenceEquals(_attentionCancellation, cancellation))
                {
                    _attentionCancellation = null;
                }
                cancellation.Dispose();
            }
        }

        private CancellationTokenSource? _attentionCancellation;

        /// <summary>タブを閉じる(<see cref="Closed"/> が発火。空になったタブ窓は自動クローズ)。</summary>
        public void Close() => Host?.CloseTab(this);

        internal void RaiseClosed()
        {
            if (IsClosed)
            {
                return;
            }
            IsClosed = true;
            _attentionCancellation?.Cancel();
            Closed?.Invoke();
        }
    }
}
