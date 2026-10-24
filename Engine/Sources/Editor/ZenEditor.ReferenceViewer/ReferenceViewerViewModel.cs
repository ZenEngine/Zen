using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.AssetTools;

namespace ZenEditor.ReferenceViewer
{
    /// <summary>リファレンスビューアのノード接続端子。Nodify の NodeInput/NodeOutput が Anchor を書き戻す。</summary>
    public sealed partial class ReferencePinViewModel : ObservableObject
    {
        [ObservableProperty] private Point _anchor;
        [ObservableProperty] private bool _isConnected;
    }

    /// <summary>グラフ上のアセット1個。列(Depth)ごとに静的レイアウトする(ドラッグは自由)。</summary>
    public sealed partial class ReferenceNodeViewModel : ObservableObject
    {
        public required AssetId Id { get; init; }
        public required string Title { get; init; }
        public required string TypeName { get; init; }
        public required string VirtualPath { get; init; }
        /// <summary>0=中心(注目アセット)、負=被参照側(左)、正=依存側(右)。</summary>
        public required int Depth { get; init; }
        public bool IsTarget => Depth == 0;
        /// <summary>索引に存在しない参照先(壊れた参照/未取得)。</summary>
        public bool IsMissing { get; init; }

        [ObservableProperty] private Point _location;

        /// <summary>アセットヘッダの Thumbnail(非同期ロード。無い型/未生成は null のまま)。</summary>
        [ObservableProperty] private Bitmap? _thumbnail;

        // 左端子=この asset を参照する側から受ける、右端子=この asset が参照する側へ出す。
        public ReferencePinViewModel[] Input { get; } = { new() };
        public ReferencePinViewModel[] Output { get; } = { new() };

        /// <summary>
        /// 型色(コンテンツブラウザのタイル下バーと同じ <c>AssetTypeDescriptor.AccentColor</c>。解決は
        /// <see cref="ZenEditor.AssetTools.AssetTypeColors"/> の 1 箇所)。未登録型は null → 中立色。
        /// </summary>
        public IBrush? TypeColor { get; init; }

        private static readonly IBrush NeutralHeaderBrush = new SolidColorBrush(Color.FromRgb(0x4A, 0x52, 0x5A));

        public IBrush HeaderBrush =>
            IsTarget ? new SolidColorBrush(Color.FromRgb(0xC2, 0x76, 0x14))
            : IsMissing ? new SolidColorBrush(Color.FromRgb(0x8B, 0x2E, 0x2E))
            : TypeColor ?? NeutralHeaderBrush;
    }

    /// <summary>参照エッジ(参照する側 → される側)。Anchor は端子から供給される。</summary>
    public sealed class ReferenceConnectionViewModel
    {
        public required ReferencePinViewModel Output { get; init; } // 参照元(左側ノード)の右端子
        public required ReferencePinViewModel Input { get; init; }  // 参照先(右側ノード)の左端子
    }

    /// <summary>
    /// リファレンスビューア。注目アセットを中心に、左=被参照(誰から参照されるか)、
    /// 右=依存(何を参照しているか)を Depth 段まで列レイアウトで表示する。
    /// スナップショットは開いたとき/Refresh で作り直す(編集中の増分追従はしない)。
    /// </summary>
    public sealed partial class ReferenceViewerViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        /// <summary>タブ契約: 見出しは Title 連動(閲覧専用なのでメニュー/後始末は既定のまま)。</summary>
        string ZenEditor.UI.IEditorTabDocument.TabTitle => Title;

        private const double ColumnWidth = 320;
        // ノードの見積もり高さ(ヘッダ 2 行 + サムネ 64px + 余白)。固定ピッチだとサムネ付きノードが重なるので、
        // 列内は各ノードの高さを積み上げて配置する(ギャップ RowGap)。テンプレート側の寸法と対応させること。
        private const double NodeHeightWithThumbnail = 132;
        private const double NodeHeightWithoutThumbnail = 60;
        private const double RowGap = 16;

        private static double EstimateHeight(ReferenceNodeViewModel node) =>
            node.Thumbnail != null ? NodeHeightWithThumbnail : NodeHeightWithoutThumbnail;

        /// <summary>
        /// 1 列(深さ=depth)を名前順に高さ積み上げで配置し、列全体を Y=0 中心に置く。
        /// サムネイルは非同期に届いてノードが後から伸びるので、到着のたびにその列だけ組み直す
        /// (組み直さないと 60px ピッチで置いた上にサムネ付き 132px のノードが伸びて重なる)。
        /// </summary>
        private void LayoutColumn(int depth)
        {
            ReferenceNodeViewModel[] nodes = Nodes
                .Where(n => n.Depth == depth)
                .OrderBy(n => n.Title, StringComparer.OrdinalIgnoreCase)
                .ToArray();
            double total = nodes.Sum(EstimateHeight) + RowGap * Math.Max(0, nodes.Length - 1);
            double y = -total / 2.0;
            foreach (ReferenceNodeViewModel node in nodes)
            {
                node.Location = new Point(depth * ColumnWidth, y);
                y += EstimateHeight(node) + RowGap;
            }
        }

        private readonly AssetReferenceService _references;
        private readonly IAssetTypeRegistry _types; // wire 型 ID → 表示名(DisplayName)の逆引き
        private readonly IThumbnailService _thumbnails;
        private readonly ReferenceNavigationHistory _history = new();
        private AssetReferenceSnapshot? _snapshot;
        private AssetId _target;

        /// <summary>現在の中心アセット(タブの重複判定キーが追従する)。変化は Title の PropertyChanged と同時。</summary>
        public AssetId Target => _target;

        public ObservableCollection<ReferenceNodeViewModel> Nodes { get; } = new();
        public ObservableCollection<ReferenceConnectionViewModel> Connections { get; } = new();

        [ObservableProperty] private string _title = "Reference Viewer";
        [ObservableProperty] private string _status = string.Empty;
        [ObservableProperty] private bool _isLoading;
        [ObservableProperty] private int _depth = 1;

        /// <summary>列(深さ 1 段)あたりの最大ノード数。超過分は省略しステータスに件数を出す。</summary>
        [ObservableProperty] private int _columnLimit = 15;

        // 戻る/進むの可否(ツールバーのボタン活性とコマンドの CanExecute)。
        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoBackCommand))]
        private bool _canGoBack;

        [ObservableProperty]
        [NotifyCanExecuteChangedFor(nameof(GoForwardCommand))]
        private bool _canGoForward;

        /// <summary>グラフを組み直したとき(ビューが FitToScreen する)。</summary>
        public event Action? GraphChanged;

        public int[] DepthChoices { get; } = { 1, 2, 3 };
        public int[] ColumnLimitChoices { get; } = { 5, 10, 15, 25, 50, 100 };

        public ReferenceViewerViewModel(
            AssetReferenceService references, IAssetTypeRegistry types, IThumbnailService thumbnails)
        {
            _references = references;
            _types = types;
            _thumbnails = thumbnails;
        }

        partial void OnDepthChanged(int value) => Rebuild();
        partial void OnColumnLimitChanged(int value) => Rebuild();

        /// <summary>
        /// 注目アセットを設定する(初期表示/外部からの Open。スナップショット未取得なら構築)。
        /// 履歴はここを起点にリセットする(初期表示は戻る履歴に積まない)。
        /// </summary>
        public Task SetTargetAsync(AssetId id)
        {
            if (!id.IsValid)
            {
                return Task.CompletedTask;
            }
            _history.Reset(id);
            UpdateHistoryState();
            return SetTargetAsync(id, refreshSnapshot: _snapshot == null);
        }

        /// <summary>
        /// グラフ内の遷移(ノードのダブルクリック等)。現在を戻る履歴へ積み、進む履歴は破棄。
        /// 現在と同じ id への再遷移は no-op。スナップショットは使い回して中心だけ差し替える。
        /// </summary>
        public Task NavigateToAsync(AssetId id)
        {
            if (!id.IsValid || !_history.NavigateTo(id))
            {
                return Task.CompletedTask;
            }
            UpdateHistoryState();
            return SetTargetAsync(id, refreshSnapshot: false);
        }

        [RelayCommand]
        private Task Refresh() => SetTargetAsync(_target, refreshSnapshot: true);

        /// <summary>戻る: 履歴の移動だけを行い(push しない)、その中心でグラフを組み直す。</summary>
        [RelayCommand(CanExecute = nameof(CanGoBack))]
        private Task GoBack()
        {
            if (!_history.Back())
            {
                return Task.CompletedTask;
            }
            UpdateHistoryState();
            return SetTargetAsync(_history.Current, refreshSnapshot: false);
        }

        /// <summary>進む: 戻ると対称。履歴の移動だけを行う。</summary>
        [RelayCommand(CanExecute = nameof(CanGoForward))]
        private Task GoForward()
        {
            if (!_history.Forward())
            {
                return Task.CompletedTask;
            }
            UpdateHistoryState();
            return SetTargetAsync(_history.Current, refreshSnapshot: false);
        }

        private void UpdateHistoryState()
        {
            CanGoBack = _history.CanBack;
            CanGoForward = _history.CanForward;
        }

        private async Task SetTargetAsync(AssetId id, bool refreshSnapshot)
        {
            if (!id.IsValid)
            {
                return;
            }
            _target = id;
            if (refreshSnapshot || _snapshot == null)
            {
                IsLoading = true;
                Status = "参照グラフを走査中…";
                try
                {
                    _snapshot = await _references.BuildSnapshotAsync();
                }
                finally
                {
                    IsLoading = false;
                }
            }
            Rebuild();
        }

        private void Rebuild()
        {
            if (_snapshot == null || !_target.IsValid)
            {
                return;
            }
            AssetReferenceSnapshot snapshot = _snapshot;

            // BFS で両方向に Depth 段まで集める。先着の深さを採用(循環があっても最短側の列に置く)。
            // 列ごとに ColumnLimit で幅を制限する(名前順で先頭 N 件。省略分はステータスへ)。
            var levels = new Dictionary<AssetId, int> { [_target] = 0 };
            int omitted = 0;
            Expand(snapshot.GetDependencies, +1);
            Expand(snapshot.GetReferencers, -1);

            void Expand(Func<AssetId, IReadOnlyList<AssetId>> next, int direction)
            {
                var frontier = new List<AssetId> { _target };
                for (int step = 1; step <= Depth && frontier.Count > 0; step++)
                {
                    var discovered = new List<AssetId>();
                    foreach (AssetId id in frontier)
                    {
                        foreach (AssetId linked in next(id))
                        {
                            if (!levels.ContainsKey(linked) && !discovered.Contains(linked))
                            {
                                discovered.Add(linked);
                            }
                        }
                    }
                    if (discovered.Count > ColumnLimit)
                    {
                        omitted += discovered.Count - ColumnLimit;
                        discovered = discovered
                            .OrderBy(id => TitleOf(snapshot, id), StringComparer.OrdinalIgnoreCase)
                            .Take(ColumnLimit)
                            .ToList();
                    }
                    foreach (AssetId id in discovered)
                    {
                        levels[id] = step * direction;
                    }
                    frontier = discovered;
                }
            }

            // 列レイアウト: x=深さ、y=列内で名前順に中央揃え。
            Nodes.Clear();
            Connections.Clear();
            var byId = new Dictionary<AssetId, ReferenceNodeViewModel>(levels.Count);
            foreach (IGrouping<int, KeyValuePair<AssetId, int>> column in levels.GroupBy(kv => kv.Value))
            {
                ReferenceNodeViewModel[] nodes = column
                    .Select(kv => CreateNode(snapshot, kv.Key, kv.Value))
                    .OrderBy(n => n.Title, StringComparer.OrdinalIgnoreCase)
                    .ToArray();
                foreach (ReferenceNodeViewModel node in nodes)
                {
                    byId[node.Id] = node;
                    Nodes.Add(node);
                }
                LayoutColumn(column.Key);
            }

            // エッジ: 集めたノード集合の中で成立する参照をすべて描く(隣接列に限らない=循環も見える)。
            foreach (ReferenceNodeViewModel source in byId.Values)
            {
                foreach (AssetId dependency in snapshot.GetDependencies(source.Id))
                {
                    if (byId.TryGetValue(dependency, out ReferenceNodeViewModel? targetNode))
                    {
                        source.Output[0].IsConnected = true;
                        targetNode.Input[0].IsConnected = true;
                        Connections.Add(new ReferenceConnectionViewModel
                        {
                            Output = source.Output[0],
                            Input = targetNode.Input[0],
                        });
                    }
                }
            }

            ReferenceNodeViewModel target = byId[_target];
            Title = $"Reference Viewer - {target.Title}";
            int referencers = levels.Values.Count(v => v < 0);
            int dependencies = levels.Values.Count(v => v > 0);
            Status = $"{target.VirtualPath}    被参照 {referencers} / 依存 {dependencies}(深さ {Depth})"
                + (omitted > 0 ? $"    幅制限 {ColumnLimit} で {omitted} 件省略" : string.Empty);
            GraphChanged?.Invoke();

            foreach (ReferenceNodeViewModel node in Nodes)
            {
                if (!node.IsMissing)
                {
                    LoadThumbnail(node);
                }
            }
        }

        private ReferenceNodeViewModel CreateNode(AssetReferenceSnapshot snapshot, AssetId id, int depth)
        {
            if (snapshot.Records.TryGetValue(id, out AssetRecord record))
            {
                return new ReferenceNodeViewModel
                {
                    Id = id,
                    Depth = depth,
                    Title = Path.GetFileNameWithoutExtension(record.Path),
                    TypeName = TypeNameOf(record.TypeId),
                    TypeColor = ZenEditor.AssetTools.AssetTypeColors.Resolve(_types, record.TypeId),
                    VirtualPath = record.Path,
                };
            }
            // 索引に無い参照先(削除済み/未スキャン)。壊れた参照の発見もこのビューアの仕事。
            return new ReferenceNodeViewModel
            {
                Id = id,
                Depth = depth,
                Title = "Missing",
                TypeName = id.ToString(),
                VirtualPath = id.ToString(),
                IsMissing = true,
            };
        }

        private static string TitleOf(AssetReferenceSnapshot snapshot, AssetId id) =>
            snapshot.Records.TryGetValue(id, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : id.ToString();

        /// <summary>ヘッダ Thumbnail を非同期に読み、届いたら差し込む(グラフ組み直し後は捨てられるだけ)。</summary>
        private async void LoadThumbnail(ReferenceNodeViewModel node)
        {
            Bitmap? bitmap = await _thumbnails.GetAsync(node.Id);
            if (bitmap != null)
            {
                await Dispatcher.UIThread.InvokeAsync(() =>
                {
                    node.Thumbnail = bitmap;
                    // ノードが伸びたので、まだグラフに居るならその列を組み直す(組み直し後の古いノードは無視)。
                    if (Nodes.Contains(node))
                    {
                        LayoutColumn(node.Depth);
                    }
                });
            }
        }

        private string TypeNameOf(AssetTypeId typeId)
        {
            if (_types.TryGetTypeByWireId(typeId, out Type? type) && type != null)
            {
                return _types.TryGetType(type, out AssetTypeDescriptor descriptor)
                    ? descriptor.DisplayName
                    : type.Name;
            }
            return typeId.IsValid ? typeId.ToString() : string.Empty;
        }
    }
}
