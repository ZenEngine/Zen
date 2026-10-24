using System.Collections.ObjectModel;
using System.Linq;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.App.Viewport;
using ZenEditor.Ipc;

namespace ZenEditor.App.ViewModels
{
    /// <summary>
    /// 操作対象コンボの 1 行。<see cref="Target"/> = null は「編集ビューポート」(既定・固定項目)。
    /// </summary>
    public sealed record RuntimeTargetItem(RuntimeTarget? Target, string Name, bool IsConnected, string Detail);

    // シェルフの「▶ ▾(起動方法)」と「操作対象 ● ▾」(Docs/Design/RuntimeTargets.md §9)。
    //  - ▶ は PIE 専用。たまに使う起動方法(Standalone Game・将来の Launch On <実機>)は ▶ 横の ▾ にまとめる。
    //  - 操作対象の選択は、編集ビューポート以外のランタイムがあるときだけ出す(普段は従来の接続状態表示のまま)。
    //  - 起動(Launch)と操作対象は別の操作: 起動したものは接続時に名乗り、自動で操作対象になる。
    // 編集ビューポートへのシーン同期はこの選択に左右されない(RuntimeChannel の固定の接続先)。
    public partial class MainWindowViewModel
    {
        private RuntimeChannel? _runtimeChannel;
        private StandaloneLaunchService? _standalone;
        private bool _syncingTargets;

        /// <summary>操作対象の候補(先頭は常に「Editor」= 編集ビューポート)。</summary>
        public ObservableCollection<RuntimeTargetItem> RuntimeTargets { get; } = new();

        [ObservableProperty]
        public partial RuntimeTargetItem? SelectedRuntimeTarget { get; set; }

        /// <summary>
        /// 操作対象の選択を出すか = 編集ビューポート以外のランタイムが一覧にある(接続中、または切断した選択中の対象)。
        /// 出さないときは従来の接続状態表示。
        /// </summary>
        [ObservableProperty]
        public partial bool ShowTargetSelector { get; set; }

        /// <summary>Standalone の cook/起動中(メニュー項目を押せない)。</summary>
        [ObservableProperty]
        public partial bool IsLaunchingStandalone { get; set; }

        private void InitializeRuntimeTargets(RuntimeChannel? channel, StandaloneLaunchService? standalone)
        {
            _runtimeChannel = channel;
            _standalone = standalone;
            if (_standalone != null)
            {
                _standalone.BusyChanged += () => Dispatcher.UIThread.Post(() =>
                {
                    IsLaunchingStandalone = _standalone.IsBusy;
                    LaunchStandaloneCommand.NotifyCanExecuteChanged();
                });
            }
            if (_runtimeChannel != null)
            {
                _runtimeChannel.TargetsChanged += () => Dispatcher.UIThread.Post(RefreshRuntimeTargets);
                _runtimeChannel.ActiveTargetChanged += () => Dispatcher.UIThread.Post(RefreshRuntimeTargets);
            }
            RefreshRuntimeTargets();
        }

        /// <summary>
        /// ▶ ▾ の「Standalone Game で起動」: 保存済みレベルを cook して別ウィンドウのゲームを 1 つ起動する
        /// (コマンド <c>Play.LaunchStandalone</c> と同じサービスを呼ぶ)。
        /// </summary>
        [RelayCommand(CanExecute = nameof(CanLaunchStandalone))]
        private void LaunchStandalone() => _ = _standalone?.LaunchAsync();

        private bool CanLaunchStandalone => _standalone != null && !IsLaunchingStandalone;

        partial void OnSelectedRuntimeTargetChanged(RuntimeTargetItem? value)
        {
            if (_syncingTargets || _runtimeChannel == null || value == null)
            {
                return;
            }
            _runtimeChannel.SetActiveTarget(value.Target); // null = 編集ビューポートへ戻す
        }

        /// <summary>チャネルの一覧/選択から行を作り直す(UI スレッド)。</summary>
        private void RefreshRuntimeTargets()
        {
            _syncingTargets = true;
            try
            {
                RuntimeTargets.Clear();
                if (_runtimeChannel == null)
                {
                    ShowTargetSelector = false;
                    return;
                }
                RuntimeTarget? viewport = _runtimeChannel.EditorViewportTarget;
                RuntimeTargetItem editorItem = new(null, "Editor", viewport != null,
                    viewport != null
                        ? $"編集ビューポート(pid {viewport.ProcessId})。シーン同期は常にここへ流れます。"
                        : "編集ビューポート(未接続)。シーン同期は常にここへ流れます。");
                RuntimeTargets.Add(editorItem);

                RuntimeTarget? active = _runtimeChannel.ActiveTarget;
                RuntimeTargetItem? selected = active == null ? editorItem : null;
                foreach (RuntimeTarget target in _runtimeChannel.Targets
                    .Where(t => !t.IsEditorViewport)
                    .OrderBy(t => t.SessionId))
                {
                    var item = new RuntimeTargetItem(target, target.DisplayName, target.IsConnected, Describe(target));
                    RuntimeTargets.Add(item);
                    if (ReferenceEquals(target, active))
                    {
                        selected = item;
                    }
                }
                SelectedRuntimeTarget = selected;
                // 選択中の対象が切断しても一覧に残る(チャネルが保持)ので、その間は選択 UI も残る=勝手に Editor へ戻さない。
                ShowTargetSelector = RuntimeTargets.Count > 1;
            }
            finally
            {
                _syncingTargets = false;
            }
        }

        private static string Describe(RuntimeTarget target)
        {
            string purpose = target.Purpose switch
            {
                RuntimeTargetPurpose.Game => "ゲーム",
                RuntimeTargetPurpose.EditorViewport => "ビューポート",
                _ => "ランタイム",
            };
            string origin = target.LaunchedByThisEditor ? "このエディタが起動" : "外部で起動";
            string state = target.IsConnected ? string.Empty : "(切断)";
            string project = string.IsNullOrEmpty(target.ProjectDir) ? string.Empty : $"\n{target.ProjectDir}";
            return $"{purpose} · pid {target.ProcessId} · {origin}{state}{project}";
        }
    }
}
