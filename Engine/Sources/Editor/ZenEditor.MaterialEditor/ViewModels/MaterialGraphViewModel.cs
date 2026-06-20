using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.Linq;
using Avalonia;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.MaterialEditor.Compiler;
using ZenEditor.MaterialEditor.Model;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// マテリアルグラフの VM。モデル(<see cref="MaterialGraph"/>)と Nodify を橋渡しし、
    /// ノード追加/削除/接続/コンパイルと選択通知(DetailPanel 連携)を担う。
    /// </summary>
    public sealed partial class MaterialGraphViewModel : ObservableObject
    {
        private readonly MaterialGraph _graph;
        private readonly SlangValidator? _validator;
        private readonly Dictionary<MaterialNode, MaterialNodeViewModel> _nodeMap = new();
        private ConnectorViewModel? _pendingSource;

        public MaterialGraphViewModel(MaterialGraph graph, SlangValidator? validator = null)
        {
            _graph = graph;
            _validator = validator;

            foreach (MaterialNode node in graph.Nodes)
            {
                AddNodeViewModel(node);
            }
            foreach (MaterialConnection connection in graph.Connections)
            {
                AddConnectionViewModel(connection);
            }

            SelectedNodes.CollectionChanged += OnSelectionChanged;
            Compile();
        }

        public ObservableCollection<MaterialNodeViewModel> Nodes { get; } = new();
        public ObservableCollection<ConnectionViewModel> Connections { get; } = new();
        public ObservableCollection<MaterialNodeViewModel> SelectedNodes { get; } = new();

        public IReadOnlyList<NodeCatalogEntry> PaletteEntries => NodeCatalog.Entries;

        /// <summary>生成された Slang(プレビュー表示用。先頭に診断コメント)。</summary>
        [ObservableProperty]
        private string _compiledSlang = string.Empty;

        // ---- 追加パレット(右クリックメニュー)状態 ----
        [ObservableProperty]
        private bool _isPaletteOpen;

        [ObservableProperty]
        private Point _paletteLocation;

        /// <summary>選択ノード(単一選択時)が変わったとき。ホストが DetailPanel へ流す。</summary>
        public event Action<MaterialNode?>? SelectedNodeChanged;

        public void OpenPaletteAt(Point location)
        {
            PaletteLocation = location;
            IsPaletteOpen = true;
        }

        /// <summary>右クリックパレットからの追加(マウス位置=<see cref="PaletteLocation"/> に置く)。</summary>
        [RelayCommand]
        private void AddNode(NodeCatalogEntry? entry) => CreateNodeAt(entry, PaletteLocation);

        // ツールバー(常時表示パレット)からの追加位置をずらすためのカスケード量。
        private Point _spawnCascade;

        /// <summary>
        /// ツールバーのボタンからの追加。右クリックに頼らず必ずノードを生成できる導線。
        /// 重ならないよう少しずつずらして配置する。
        /// </summary>
        [RelayCommand]
        private void SpawnNode(NodeCatalogEntry? entry)
        {
            CreateNodeAt(entry, new Point(80 + _spawnCascade.X, 80 + _spawnCascade.Y));
            double next = (_spawnCascade.X + 28) % 224; // 8 段ほどでループ
            _spawnCascade = new Point(next, next);
        }

        private void CreateNodeAt(NodeCatalogEntry? entry, Point location)
        {
            if (entry == null)
            {
                return;
            }
            MaterialNode node = entry.Create();
            node.EditorX = location.X;
            node.EditorY = location.Y;
            _graph.Add(node);
            MaterialNodeViewModel vm = AddNodeViewModel(node);
            IsPaletteOpen = false;

            // 追加直後に選択 → DetailPanel に出す(Unreal 同様、置いたら即編集できる)。
            SelectedNodes.Clear();
            SelectedNodes.Add(vm);
            Compile();
        }

        [RelayCommand]
        private void DeleteSelection()
        {
            foreach (MaterialNodeViewModel nodeVm in SelectedNodes.Where(n => n.CanDelete).ToList())
            {
                // このノードに関わる接続線 VM を消す。
                foreach (ConnectionViewModel c in Connections
                             .Where(c => c.Output.Node == nodeVm || c.Input.Node == nodeVm).ToList())
                {
                    Connections.Remove(c);
                }
                _graph.Remove(nodeVm.Model);
                _nodeMap.Remove(nodeVm.Model);
                Nodes.Remove(nodeVm);
            }
            RefreshConnectedFlags();
            Compile();
        }

        // ---- 接続(Nodify の PendingConnection)----

        // Nodify は StartedCommand/CompletedCommand に**コネクタのコントロール(NodeInput/NodeOutput)**を
        // 渡す(DataContext ではない)。VM 直接 or コントロールの DataContext のどちらでも受けられるよう解決する。
        private static ConnectorViewModel? ResolveConnector(object? parameter) =>
            parameter as ConnectorViewModel
            ?? (parameter as StyledElement)?.DataContext as ConnectorViewModel;

        [RelayCommand]
        private void StartConnection(object? source) => _pendingSource = ResolveConnector(source);

        [RelayCommand]
        private void CreateConnection(object? targetParameter)
        {
            ConnectorViewModel? source = _pendingSource;
            _pendingSource = null;
            ConnectCore(source, ResolveConnector(targetParameter));
        }

        /// <summary>
        /// Nodify の <c>NodifyEditor.ConnectionCompletedCommand</c> 用。引数は editor が渡す
        /// タプル <c>(SourceConnector, TargetConnector)</c>(各コネクタの DataContext=ConnectorViewModel)。
        /// これが Nodify 正規の接続経路(editor 直属コマンドなので DataContext を継承しバインド可能)。
        /// </summary>
        [RelayCommand]
        private void CompleteConnection(object? parameter)
        {
            if (parameter is ValueTuple<object, object> pair)
            {
                ConnectCore(ResolveConnector(pair.Item1), ResolveConnector(pair.Item2));
            }
        }

        // 出力→入力で接続する中核。方向は自動判定、入力は単一接続(既存を置換)。
        private void ConnectCore(ConnectorViewModel? a, ConnectorViewModel? b)
        {
            if (a == null || b == null || a.IsInput == b.IsInput || a.Node == b.Node)
            {
                return; // 同方向同士・自己接続は無効
            }

            ConnectorViewModel output = a.IsInput ? b : a;
            ConnectorViewModel input = a.IsInput ? a : b;

            // 入力は単一接続。既存の接続線 VM を置き換える。
            foreach (ConnectionViewModel old in Connections.Where(c => c.Input == input).ToList())
            {
                Connections.Remove(old);
            }
            MaterialConnection model = _graph.Connect(output.Pin, input.Pin);
            AddConnectionViewModel(model);
            RefreshConnectedFlags();
            Compile();
        }

        /// <summary>
        /// 接続線の切断(Nodify の Disconnect ジェスチャ=Alt+左クリックから呼ばれる)。
        /// Nodify は引数に**接続線コントロール自身(CircuitConnection)**を渡すため、
        /// その DataContext から VM を取り出す(コントロール型に依存しないよう StyledElement で受ける)。
        /// </summary>
        [RelayCommand]
        private void RemoveConnection(object? parameter)
        {
            ConnectionViewModel? connection = parameter as ConnectionViewModel
                ?? (parameter as StyledElement)?.DataContext as ConnectionViewModel;
            if (connection == null)
            {
                return;
            }
            _graph.Disconnect(connection.Model);
            Connections.Remove(connection);
            RefreshConnectedFlags();
            Compile();
        }

        [RelayCommand]
        private void Compile()
        {
            SlangCompileResult result = new SlangMaterialCompiler().Compile(_graph);

            // 自前の型チェック診断 + slangc による実コンパイル検証。
            var diagnostics = new List<MaterialDiagnostic>(result.Diagnostics);
            if (_validator != null)
            {
                diagnostics.AddRange(_validator.Validate(result));
            }

            // 診断を由来ノードへ反映(エディタ強調用)。
            var errored = diagnostics.Where(d => d.Node != null).GroupBy(d => d.Node!)
                .ToDictionary(g => g.Key, g => string.Join("\n", g.Select(d => d.Message)));
            foreach (MaterialNodeViewModel node in Nodes)
            {
                node.IsError = errored.TryGetValue(node.Model, out string? msg);
                node.ErrorMessage = node.IsError ? msg : null;
            }

            string header = string.Join("\n", diagnostics
                .Select(d => $"// [{d.Severity}] {d.Node?.Title ?? "?"}: {d.Message}"));
            CompiledSlang = header.Length > 0 ? header + "\n\n" + result.Source : result.Source;
        }

        // ---- 内部 ----

        private MaterialNodeViewModel AddNodeViewModel(MaterialNode node)
        {
            var vm = new MaterialNodeViewModel(node);
            _nodeMap[node] = vm;
            Nodes.Add(vm);
            return vm;
        }

        private void AddConnectionViewModel(MaterialConnection connection)
        {
            if (_nodeMap.TryGetValue(connection.From.Owner, out MaterialNodeViewModel? fromVm) &&
                _nodeMap.TryGetValue(connection.To.Owner, out MaterialNodeViewModel? toVm) &&
                fromVm.FindConnector(connection.From) is { } outVm &&
                toVm.FindConnector(connection.To) is { } inVm)
            {
                ConnectionViewModel cvm = null!;
                cvm = new ConnectionViewModel(outVm, inVm, connection,
                    new RelayCommand(() => RemoveConnection(cvm)));
                Connections.Add(cvm);
                RefreshConnectedFlags();
            }
        }

        private void RefreshConnectedFlags()
        {
            var connected = new HashSet<ConnectorViewModel>();
            foreach (ConnectionViewModel c in Connections)
            {
                connected.Add(c.Output);
                connected.Add(c.Input);
            }
            foreach (MaterialNodeViewModel node in Nodes)
            {
                foreach (ConnectorViewModel c in node.Input)
                {
                    c.IsConnected = connected.Contains(c);
                }
                foreach (ConnectorViewModel c in node.Output)
                {
                    c.IsConnected = connected.Contains(c);
                }
            }
        }

        private void OnSelectionChanged(object? sender, NotifyCollectionChangedEventArgs e) =>
            SelectedNodeChanged?.Invoke(SelectedNodes.Count == 1 ? SelectedNodes[0].Model : null);
    }
}
