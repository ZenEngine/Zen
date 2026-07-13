using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Media;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;

namespace ZenEditor.App.ViewModels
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

        // 左端子=この asset を参照する側から受ける、右端子=この asset が参照する側へ出す。
        public ReferencePinViewModel[] Input { get; } = { new() };
        public ReferencePinViewModel[] Output { get; } = { new() };

        public IBrush HeaderBrush =>
            IsTarget ? new SolidColorBrush(Color.FromRgb(0xC2, 0x76, 0x14))
            : IsMissing ? new SolidColorBrush(Color.FromRgb(0x8B, 0x2E, 0x2E))
            : TypeBrush(TypeName);

        // 型名から安定した色を選ぶ(型ごとに一貫した色。UE のアセット型カラー相当の簡易版)。
        private static readonly IBrush[] TypePalette =
        {
            new SolidColorBrush(Color.FromRgb(0x2E, 0x5E, 0x8B)), // 青
            new SolidColorBrush(Color.FromRgb(0x2E, 0x7D, 0x4F)), // 緑
            new SolidColorBrush(Color.FromRgb(0x6A, 0x4E, 0x8B)), // 紫
            new SolidColorBrush(Color.FromRgb(0x8B, 0x6A, 0x2E)), // 茶
            new SolidColorBrush(Color.FromRgb(0x2E, 0x7A, 0x7D)), // ティール
            new SolidColorBrush(Color.FromRgb(0x7D, 0x2E, 0x5E)), // ワイン
        };

        private static IBrush TypeBrush(string typeName)
        {
            uint hash = 2166136261;
            foreach (char c in typeName)
            {
                hash = (hash ^ c) * 16777619;
            }
            return TypePalette[hash % (uint)TypePalette.Length];
        }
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
    public sealed partial class ReferenceViewerViewModel : ObservableObject
    {
        private const double ColumnWidth = 320;
        private const double RowHeight = 96;

        private readonly AssetReferenceService _references;
        private readonly IAssetTypeRegistry _types; // wire 型 ID → 表示名(DisplayName)の逆引き
        private AssetReferenceSnapshot? _snapshot;
        private AssetId _target;

        public ObservableCollection<ReferenceNodeViewModel> Nodes { get; } = new();
        public ObservableCollection<ReferenceConnectionViewModel> Connections { get; } = new();

        [ObservableProperty] private string _title = "Reference Viewer";
        [ObservableProperty] private string _status = string.Empty;
        [ObservableProperty] private bool _isLoading;
        [ObservableProperty] private int _depth = 1;

        /// <summary>グラフを組み直したとき(ビューが FitToScreen する)。</summary>
        public event Action? GraphChanged;

        public int[] DepthChoices { get; } = { 1, 2, 3 };

        public ReferenceViewerViewModel(AssetReferenceService references, IAssetTypeRegistry types)
        {
            _references = references;
            _types = types;
        }

        partial void OnDepthChanged(int value) => Rebuild();

        /// <summary>注目アセットを設定する(スナップショット未取得なら構築)。</summary>
        public Task SetTargetAsync(AssetId id) => SetTargetAsync(id, refreshSnapshot: _snapshot == null);

        /// <summary>ノードのダブルクリック: スナップショットは使い回して中心だけ差し替える。</summary>
        public Task RecenterAsync(AssetId id) => SetTargetAsync(id, refreshSnapshot: false);

        [RelayCommand]
        private Task Refresh() => SetTargetAsync(_target, refreshSnapshot: true);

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
            var levels = new Dictionary<AssetId, int> { [_target] = 0 };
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
                            if (levels.TryAdd(linked, step * direction))
                            {
                                discovered.Add(linked);
                            }
                        }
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
                for (int i = 0; i < nodes.Length; i++)
                {
                    nodes[i].Location = new Point(
                        column.Key * ColumnWidth,
                        (i - (nodes.Length - 1) / 2.0) * RowHeight);
                    byId[nodes[i].Id] = nodes[i];
                    Nodes.Add(nodes[i]);
                }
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
            Status = $"{target.VirtualPath}    被参照 {referencers} / 依存 {dependencies}(深さ {Depth})";
            GraphChanged?.Invoke();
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

        private string TypeNameOf(uint typeId)
        {
            if (_types.TryGetTypeByWireId(typeId, out Type? type) && type != null)
            {
                return _types.TryGetType(type, out AssetTypeDescriptor descriptor)
                    ? descriptor.DisplayName
                    : type.Name;
            }
            return typeId == 0 ? string.Empty : $"0x{typeId:X8}";
        }
    }
}
