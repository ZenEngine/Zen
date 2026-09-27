using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.Linq;
using System.Text.RegularExpressions;
using Avalonia;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Placement.Compile;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;
using ZenEditor.UI;
using ZenEditor.UndoRedo;

namespace ZenEditor.PlacementEditor.ViewModels
{
    /// <summary>
    /// 配置グラフの VM(§5.3 / §8「配置グラフエディタ」)。モデル(<see cref="PlacementGraphAsset"/>: ノード + 入力ピン → 供給ノード)と
    /// Nodify を橋渡しし、追加/削除/接続/パラメータ編集/コンパイル(<see cref="PlacementGraphCompiler"/>)と診断表示を担う。
    /// 保存 = アセット(グラフは cook 時にレシピへ平坦化される)。
    /// </summary>
    public sealed partial class PlacementGraphViewModel : ObservableObject, IEditorTabDocument
    {
        private static readonly Regex NodeIdPattern = new(@"[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}", RegexOptions.Compiled);

        private readonly PlacementGraphAsset _graph;
        private readonly IUndoRedo? _undo;
        private readonly IAssetManager? _assets;
        private readonly Dictionary<Guid, PlacementNodeViewModel> _nodeMap = new();

        public PlacementGraphViewModel(PlacementGraphAsset graph, IUndoRedo? undo = null, IAssetManager? assets = null)
        {
            _graph = graph;
            _undo = undo;
            _assets = assets;

            if (_assets != null && graph.AssetId.IsValid)
            {
                IsDirty = _assets.IsDirty(graph.AssetId);
                _assets.DirtyChanged += OnAssetDirtyChanged;
            }
            foreach (PlacementGraphNode node in graph.Nodes)
            {
                AddNodeViewModel(node);
            }
            foreach (PlacementGraphNode node in graph.Nodes)
            {
                foreach (PlacementGraphLink link in node.Inputs.ToList())
                {
                    if (_nodeMap.TryGetValue(link.Source, out PlacementNodeViewModel? src) && link.Pin < _nodeMap[node.Id].Input.Count && src.Output.Count > 0)
                    {
                        Connections.Add(new PlacementConnectionViewModel(src.Output[0], _nodeMap[node.Id].Input[link.Pin], RemoveConnectionCommand));
                    }
                }
            }
            RefreshConnectedFlags();
            SelectedNodes.CollectionChanged += OnSelectionChanged;
            Compile();
        }

        public PlacementGraphAsset Graph => _graph;
        public AssetId AssetId => _graph.AssetId;
        public IUndoRedo? Undo => _undo;

        public ObservableCollection<PlacementNodeViewModel> Nodes { get; } = new();
        public ObservableCollection<PlacementConnectionViewModel> Connections { get; } = new();
        public ObservableCollection<PlacementNodeViewModel> SelectedNodes { get; } = new();

        [ObservableProperty] public partial PlacementNodeViewModel? SelectedNode { get; set; }
        [ObservableProperty] public partial bool IsDirty { get; set; }
        [ObservableProperty] public partial string TabTitle { get; set; } = "Placement Graph";
        /// <summary>コンパイル結果(命令数 or エラー)。</summary>
        [ObservableProperty] public partial string StatusText { get; set; } = string.Empty;
        [ObservableProperty] public partial bool HasCompileError { get; set; }
        /// <summary>最後に成功した命令列(null = 失敗)。</summary>
        public PlacementProgram? LastProgram { get; private set; }

        /// <summary>次にノードを生成するグラフ座標(右クリック位置)。</summary>
        public Point SpawnLocation { get; private set; }
        public void SetSpawnLocation(Point location) => SpawnLocation = location;

        public IReadOnlyList<PlacementNodeSpec> PaletteEntries => PlacementNodeCatalog.Specs.Where(s => s.Kind != PlacementNodeKind.Output).ToList();

        public IReadOnlyList<SearchPaletteItem> BuildPaletteItems() => PaletteEntries
            .Select(spec => new SearchPaletteItem { DisplayName = spec.DisplayName, Execute = () => AddNodeCommand.Execute(spec) })
            .ToList();

        // ---- IEditorTabDocument ----
        System.Collections.IEnumerable? IEditorTabDocument.TabMenuItems => null;
        Action? IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void IEditorTabDocument.OnTabClosed() => Detach();
        public Action? CloseWindow { get; private set; }

        public void Detach()
        {
            if (_assets != null)
            {
                _assets.DirtyChanged -= OnAssetDirtyChanged;
            }
        }

        private void OnAssetDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id == _graph.AssetId)
            {
                Avalonia.Threading.Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
            }
        }

        [RelayCommand]
        private async System.Threading.Tasks.Task SaveAsync()
        {
            if (_assets != null && _graph.AssetId.IsValid)
            {
                await _assets.SaveAsync(_graph);
            }
        }

        private void MarkEdited()
        {
            IsDirty = true;
            if (_assets != null && _graph.AssetId.IsValid)
            {
                _assets.MarkDirty(_graph.AssetId);
            }
        }

        private void OnSelectionChanged(object? sender, NotifyCollectionChangedEventArgs e) => SelectedNode = SelectedNodes.FirstOrDefault();

        // ---- 追加 / 削除 ----

        [RelayCommand]
        private void AddNode(PlacementNodeSpec? spec) => CreateNodeAt(spec, SpawnLocation);

        private Point _spawnCascade;

        /// <summary>ツールバーからの追加(重ならないよう少しずつずらす)。</summary>
        [RelayCommand]
        private void SpawnNode(PlacementNodeSpec? spec)
        {
            CreateNodeAt(spec, new Point(80 + _spawnCascade.X, 80 + _spawnCascade.Y));
            double next = (_spawnCascade.X + 28) % 224;
            _spawnCascade = new Point(next, next);
        }

        public PlacementNodeViewModel? CreateNodeAt(PlacementNodeSpec? spec, Point location)
        {
            if (spec == null || spec.Kind == PlacementNodeKind.Output)
            {
                return null;
            }
            PlacementGraphNode node = PlacementNodeCatalog.Create(spec.Kind, location.X, location.Y);
            PlacementNodeViewModel? vm = null;
            void Apply()
            {
                _graph.Nodes.Add(node);
                vm = AddNodeViewModel(node);
                SelectedNodes.Clear();
                SelectedNodes.Add(vm);
                AfterEdit();
            }
            void Revert()
            {
                RemoveNodeCore(vm!);
                AfterEdit();
            }
            Apply();
            _undo?.Push("Add Node", undo: Revert, redo: Apply);
            return vm;
        }

        [RelayCommand]
        private void DeleteSelection()
        {
            var targets = SelectedNodes.Where(n => n.CanDelete).ToList();
            if (targets.Count == 0)
            {
                return;
            }
            // 消えるノードに繋がる接続(モデル側のリンク)を控える。
            var removedLinks = new List<(PlacementGraphNode Node, PlacementGraphLink Link)>();
            foreach (PlacementGraphNode n in _graph.Nodes)
            {
                foreach (PlacementGraphLink link in n.Inputs)
                {
                    bool touches = targets.Any(t => t.Model.Id == n.Id || t.Model.Id == link.Source);
                    if (touches) removedLinks.Add((n, link));
                }
            }
            void Apply()
            {
                foreach (PlacementNodeViewModel t in targets) RemoveNodeCore(t);
                AfterEdit();
            }
            void Revert()
            {
                foreach (PlacementNodeViewModel t in targets)
                {
                    _graph.Nodes.Add(t.Model);
                    _nodeMap[t.Model.Id] = t;
                    Nodes.Add(t);
                }
                foreach ((PlacementGraphNode n, PlacementGraphLink link) in removedLinks)
                {
                    if (!n.Inputs.Contains(link)) n.Inputs.Add(link);
                    AddConnectionViewModel(n, link);
                }
                AfterEdit();
            }
            Apply();
            _undo?.Push(targets.Count > 1 ? "Delete Nodes" : "Delete Node", undo: Revert, redo: Apply);
        }

        private void RemoveNodeCore(PlacementNodeViewModel vm)
        {
            foreach (PlacementConnectionViewModel c in Connections.Where(c => c.Output.Node == vm || c.Input.Node == vm).ToList())
            {
                Connections.Remove(c);
            }
            foreach (PlacementGraphNode n in _graph.Nodes)
            {
                n.Inputs.RemoveAll(l => l.Source == vm.Model.Id);
            }
            _graph.Nodes.Remove(vm.Model);
            _nodeMap.Remove(vm.Model.Id);
            Nodes.Remove(vm);
            SelectedNodes.Remove(vm);
        }

        // ---- 接続 ----

        private static PlacementConnectorViewModel? ResolveConnector(object? parameter) =>
            parameter as PlacementConnectorViewModel ?? (parameter as StyledElement)?.DataContext as PlacementConnectorViewModel;

        [RelayCommand]
        private void CompleteConnection(object? parameter)
        {
            if (parameter is ValueTuple<object, object> pair)
            {
                Connect(ResolveConnector(pair.Item1), ResolveConnector(pair.Item2));
            }
        }

        /// <summary>出力→入力で接続する(方向は自動判定。入力は単一接続 = 既存を置換)。</summary>
        public bool Connect(PlacementConnectorViewModel? a, PlacementConnectorViewModel? b)
        {
            if (a == null || b == null || a.IsInput == b.IsInput || a.Node == b.Node)
            {
                return false;
            }
            PlacementConnectorViewModel output = a.IsInput ? b : a;
            PlacementConnectorViewModel input = a.IsInput ? a : b;
            PlacementGraphNode target = input.Node.Model;
            PlacementGraphLink? previous = target.Inputs.FirstOrDefault(l => l.Pin == input.Pin);
            var link = new PlacementGraphLink { Pin = input.Pin, Source = output.Node.Model.Id };
            void Apply()
            {
                if (previous != null) { target.Inputs.Remove(previous); RemoveConnectionViewModel(target, previous); }
                target.Inputs.Add(link);
                AddConnectionViewModel(target, link);
                AfterEdit();
            }
            void Revert()
            {
                target.Inputs.Remove(link);
                RemoveConnectionViewModel(target, link);
                if (previous != null) { target.Inputs.Add(previous); AddConnectionViewModel(target, previous); }
                AfterEdit();
            }
            Apply();
            _undo?.Push("Connect", undo: Revert, redo: Apply);
            return true;
        }

        [RelayCommand]
        private void RemoveConnection(object? parameter)
        {
            PlacementConnectionViewModel? connection = parameter as PlacementConnectionViewModel
                ?? (parameter as StyledElement)?.DataContext as PlacementConnectionViewModel;
            if (connection == null)
            {
                return;
            }
            PlacementGraphNode target = connection.Input.Node.Model;
            PlacementGraphLink? link = target.Inputs.FirstOrDefault(l => l.Pin == connection.Input.Pin && l.Source == connection.Output.Node.Model.Id);
            if (link == null)
            {
                return;
            }
            void Apply() { target.Inputs.Remove(link); RemoveConnectionViewModel(target, link); AfterEdit(); }
            void Revert() { target.Inputs.Add(link); AddConnectionViewModel(target, link); AfterEdit(); }
            Apply();
            _undo?.Push("Disconnect", undo: Revert, redo: Apply);
        }

        private void AddConnectionViewModel(PlacementGraphNode target, PlacementGraphLink link)
        {
            if (!_nodeMap.TryGetValue(target.Id, out PlacementNodeViewModel? t) || !_nodeMap.TryGetValue(link.Source, out PlacementNodeViewModel? s)
                || link.Pin >= t.Input.Count || s.Output.Count == 0)
            {
                return;
            }
            if (Connections.Any(c => c.Input == t.Input[link.Pin] && c.Output == s.Output[0]))
            {
                return;
            }
            Connections.Add(new PlacementConnectionViewModel(s.Output[0], t.Input[link.Pin], RemoveConnectionCommand));
        }

        private void RemoveConnectionViewModel(PlacementGraphNode target, PlacementGraphLink link)
        {
            foreach (PlacementConnectionViewModel c in Connections
                .Where(c => c.Input.Node.Model == target && c.Input.Pin == link.Pin && c.Output.Node.Model.Id == link.Source).ToList())
            {
                Connections.Remove(c);
            }
        }

        private void RefreshConnectedFlags()
        {
            foreach (PlacementNodeViewModel n in Nodes)
            {
                foreach (PlacementConnectorViewModel c in n.Input) c.IsConnected = Connections.Any(x => x.Input == c);
                foreach (PlacementConnectorViewModel c in n.Output) c.IsConnected = Connections.Any(x => x.Output == c);
            }
        }

        // ---- ノード移動の Undo ----

        private Dictionary<PlacementNodeViewModel, Point>? _dragStart;

        [RelayCommand]
        private void ItemsDragStarted()
        {
            if (_undo == null) return;
            _dragStart = Nodes.ToDictionary(n => n, n => n.Location);
        }

        [RelayCommand]
        private void ItemsDragCompleted()
        {
            Dictionary<PlacementNodeViewModel, Point>? before = _dragStart;
            _dragStart = null;
            if (_undo == null || before == null) return;
            var moved = Nodes.Where(n => before.TryGetValue(n, out Point from) && from != n.Location)
                .Select(n => (Node: n, From: before[n], To: n.Location)).ToList();
            if (moved.Count == 0) return;
            MarkEdited();
            _undo.Push(moved.Count > 1 ? "Move Nodes" : "Move Node",
                undo: () => { foreach (var m in moved) m.Node.Location = m.From; },
                redo: () => { foreach (var m in moved) m.Node.Location = m.To; });
        }

        // ---- パラメータ ----

        private void OnParameterEdited(PlacementNodeViewModel node, int index, float before, float after)
        {
            AfterEdit();
            _undo?.Push("Edit Node Parameter",
                undo: () => { node.RestoreParameter(index, before); AfterEdit(); },
                redo: () => { node.RestoreParameter(index, after); AfterEdit(); });
        }

        private void OnAttributeEdited(PlacementNodeViewModel node, string before, string after)
        {
            AfterEdit();
            _undo?.Push("Edit Node Attribute",
                undo: () => { node.RestoreAttribute(before); AfterEdit(); },
                redo: () => { node.RestoreAttribute(after); AfterEdit(); });
        }

        private void OnCurveEdited(PlacementNodeViewModel node, List<float> before, List<float> after)
        {
            AfterEdit();
            _undo?.Push("Edit Curve",
                undo: () => { node.RestoreCurve(before); AfterEdit(); },
                redo: () => { node.RestoreCurve(after); AfterEdit(); });
        }

        // ---- コンパイル ----

        [RelayCommand]
        public void Compile()
        {
            foreach (PlacementNodeViewModel n in Nodes)
            {
                n.IsError = false;
                n.ErrorMessage = null;
            }
            try
            {
                PlacementProgram program = PlacementGraphCompiler.Compile(_graph);
                LastProgram = program;
                HasCompileError = false;
                int registers = program.Instructions.Count == 0 ? 0 : program.Instructions.Max(i => Math.Max(i.Dst, Math.Max(i.A, Math.Max(i.B, i.C)))) + 1;
                StatusText = $"OK: {program.Instructions.Count} instructions, {registers} registers, {program.CurvePoints.Count / 2} curve points, hash {PlacementViabilityReference.Hash(program):X16}";
            }
            catch (PlacementGraphCompileException e)
            {
                LastProgram = null;
                HasCompileError = true;
                StatusText = "Error: " + e.Message;
                Match m = NodeIdPattern.Match(e.Message);
                if (m.Success && Guid.TryParse(m.Value, out Guid id) && _nodeMap.TryGetValue(id, out PlacementNodeViewModel? node))
                {
                    node.IsError = true;
                    node.ErrorMessage = e.Message;
                }
            }
        }

        private void AfterEdit()
        {
            RefreshConnectedFlags();
            Compile();
            MarkEdited();
        }

        private PlacementNodeViewModel AddNodeViewModel(PlacementGraphNode node)
        {
            var vm = new PlacementNodeViewModel(node);
            vm.ParameterEdited += OnParameterEdited;
            vm.AttributeEdited += OnAttributeEdited;
            vm.CurveEdited += OnCurveEdited;
            _nodeMap[node.Id] = vm;
            Nodes.Add(vm);
            return vm;
        }
    }
}
