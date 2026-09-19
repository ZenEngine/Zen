using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Reflection.Config;
using ZenEditor.Material;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.MaterialEditor.ViewModels
{
    /// <summary>
    /// マテリアルグラフの VM。モデル(<see cref="MaterialGraph"/>)と Nodify を橋渡しし、
    /// ノード追加/削除/接続/コンパイルと選択通知(DetailPanel 連携)を担う。
    /// </summary>
    public sealed partial class MaterialGraphViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly MaterialGraph _graph;
        private readonly SlangValidator? _validator;
        private readonly IUndoRedo? _undo;
        private readonly MaterialAsset? _asset;
        private readonly IThumbnailService? _thumbnails;
        private readonly ZenEditor.Core.Assets.IAssetManager? _assets;
        private readonly Dictionary<MaterialNode, MaterialNodeViewModel> _nodeMap = new();
        private ConnectorViewModel? _pendingSource;

        public MaterialGraphViewModel(
            MaterialGraph graph,
            SlangValidator? validator = null,
            IUndoRedo? undo = null,
            MaterialAsset? asset = null,
            IThumbnailService? thumbnails = null,
            ZenEditor.Core.Assets.IAssetManager? assets = null)
        {
            _graph = graph;
            _validator = validator;
            _undo = undo;
            _asset = asset;
            _thumbnails = thumbnails;
            _assets = assets;

            // dirty 追従(AssetEditorShelf の ● / Save 活性)。編集 → Compile → CaptureCompileResult →
            // AssetManager の自動追跡がここへ戻ってくる。購読は Detach で外す。
            if (_assets != null && _asset is { AssetId.IsValid: true })
            {
                IsDirty = _assets.IsDirty(_asset.AssetId);
                _assets.DirtyChanged += OnAssetDirtyChanged;
            }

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

            // メニューバー(中央 IMenuService から構築)。登録変化(プラグイン後着等)で再構築。
            _rebuildMenuBar = () => Avalonia.Threading.Dispatcher.UIThread.Post(BuildMenuBar);
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed += _rebuildMenuBar;
            }
            BuildMenuBar();
        }

        public ObservableCollection<MaterialNodeViewModel> Nodes { get; } = new();
        public ObservableCollection<ConnectionViewModel> Connections { get; } = new();
        public ObservableCollection<MaterialNodeViewModel> SelectedNodes { get; } = new();

        /// <summary>このエディタの Undo サービス(無ければ null)。子ビュー(詳細パネル)が共有する。</summary>
        public IUndoRedo? Undo => _undo;

        public MaterialAsset? Asset => _asset;

        // ===== アセットエディタ共通シェルフ(AssetEditorShelf)への接続点 =====

        /// <summary>編集対象アセットの id(新規グラフ=アセット無しなら無効 id。Browse/保存の対象)。</summary>
        public ZenEditor.Primitives.AssetId AssetId => _asset?.AssetId ?? default;

        /// <summary>未保存編集があるか(シェルフの Save 活性+●。真実は AssetManager の dirty 追跡)。</summary>
        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        /// <summary>明示保存。編集のたびに Compile 済み(graph/artifact はアセットへ反映済み)なので保存するだけ。</summary>
        [RelayCommand]
        private async System.Threading.Tasks.Task SaveAsync()
        {
            if (_assets != null && _asset is { AssetId.IsValid: true })
            {
                await _assets.SaveAsync(_asset);
            }
        }

        // dirty バッジ同期(SaveAsync 完了で自動解除される。非 UI スレッドから来ることがある)。
        private void OnAssetDirtyChanged(ZenEditor.Core.Assets.AssetDirtyChanged change) =>
            Avalonia.Threading.Dispatcher.UIThread.Post(() =>
            {
                if (_asset != null && change.Id == _asset.AssetId)
                {
                    IsDirty = change.IsDirty;
                }
            });

        public SlangCompileResult? LastCompileResult { get; private set; }

        public IReadOnlyList<NodeCatalogEntry> PaletteEntries => NodeCatalog.Entries;

        /// <summary>生成された Slang(プレビュー表示用。先頭に診断コメント)。</summary>
        [ObservableProperty]
        public partial string CompiledSlang { get; set; } = string.Empty;

        /// <summary>次にノード/コメントを生成するグラフ座標(パレットを開いた位置=右クリック位置)。</summary>
        public Point SpawnLocation { get; private set; }

        // ===== タブ契約(IEditorTabDocument)。EditorTabWindow.Open(view, vm) が結線する =====

        /// <summary>タブ見出し(ランチャがアセット名から設定)。</summary>
        [ObservableProperty]
        public partial string TabTitle { get; set; } = "Material Editor";

        System.Collections.IEnumerable? ZenEditor.UI.IEditorTabDocument.TabMenuItems => MenuBarItems;

        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }

        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();

        // ===== メニューバー(中央レジストリ駆動。View は ItemsSource バインドのみ)=====

        private readonly Action _rebuildMenuBar;
        private Action? _closeWindow;

        /// <summary>メニューバー項目(IMenuService の Build 結果。null = 本体未設定=非表示)。</summary>
        [ObservableProperty]
        public partial IReadOnlyList<Control>? MenuBarItems { get; set; }

        /// <summary>この VM を載せた窓を閉じる操作(ランチャが注入。File &gt; Close が使う)。</summary>
        public Action? CloseWindow
        {
            get => _closeWindow;
            set
            {
                _closeWindow = value;
                BuildMenuBar(); // Close の活性が変わる
            }
        }

        /// <summary>
        /// メニューを再構築する。有効状態(選択の有無等)は文脈評価なので、
        /// 対応状態の変化時に呼び直して表示へ反映する(状態の真実はこの VM)。
        /// </summary>
        private void BuildMenuBar() =>
            MenuBarItems = TabMenuBar.Build(
                MaterialEditorMenu.MenuId, new MaterialEditorCommandContext(this, CloseWindow));

        /// <summary>窓クローズ時のクリーンアップ(ランチャが呼ぶ)。購読を外してリークを防ぐ。</summary>
        public void Detach()
        {
            if (EditorUI.Menus is { } menuService)
            {
                menuService.Changed -= _rebuildMenuBar;
            }
            if (_assets != null)
            {
                _assets.DirtyChanged -= OnAssetDirtyChanged;
            }
        }

        // ---- 選択ノード → DetailPanel(native 直結 write-through) ----
        //
        // モデル(observable)が単一の真実。詳細パネルは NativeTarget 経由でモデルを直接編集(write-through)し、
        // モデル側の外部変更(インライン編集/グリップ/Undo)は INPC を購読して詳細を再表示する。
        // 詳細編集起点の INPC は _detailWriteDepth で抑止し、入力中の不要な再構築を防ぐ。

        private MaterialNode? _selectedNode;          // 詳細表示中のノード(INPC 購読解除用)
        private int _detailWriteDepth;                // 詳細編集起点の書き込み中(外部変更→再表示と区別)

        /// <summary>
        /// ノード詳細パネルのプロパティ編集子レジストリ(DetailPanelModule 登録の共有 1 個。アセット参照
        /// ピッカー等はここに入っている)。ランチャ(=composition root)が注入する。<c>required</c> なので
        /// 渡し忘れはコンパイルエラー — 「null なら野良 new」フォールバックはサービス欠け
        /// (Show in Content Browser が静かに消える)の温床だったため置かない。テストは空の registry を渡す。
        /// </summary>
        public required IPropertyEditorRegistry Editors { get; init; }

        /// <summary>
        /// クラス単位の詳細 customization(共有レジストリ)。Custom ノードの Code 編集子
        /// (<see cref="CustomNodeDetails"/>)はここ経由で効く。null = customization なし(ヘッドレステスト)。
        /// </summary>
        public ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? Customizations { get; init; }

        /// <summary>
        /// クリップボード(抽象)。Avalonia の実クリップボードは TopLevel 依存で VM からは辿れないため、
        /// ビューが遅延解決のアダプタ(AvaloniaClipboard)を注入する。
        /// </summary>
        public IClipboardService? Clipboard { get; set; }

        /// <summary>
        /// 選択ノードの詳細パネル VM。ビューは DataTemplate 経由で表示するだけ。
        /// **遅延構築**: DetailPanelViewModel は内部で Avalonia コントロール(編集子)を組むため、
        /// 選択変更で即時構築するとヘッドレスの VM 単体テストがプラットフォーム初期化に触れて死ぬ。
        /// バインディング(UI)が読んだ時に初めて構築する。
        /// </summary>
        public DetailPanelViewModel? NodeDetails
        {
            get
            {
                if (!_nodeDetailsBuilt)
                {
                    _nodeDetailsBuilt = true;
                    _nodeDetails = BuildNodeDetails(_selectedNode);
                }
                return _nodeDetails;
            }
        }

        private DetailPanelViewModel? _nodeDetails;
        private bool _nodeDetailsBuilt;

        /// <summary>コメント枠を新規作成したとき。ホストが即インライン編集状態にする。</summary>
        public event Action<CommentNodeViewModel>? CommentCreated;

        /// <summary>次のノード/コメント生成位置を設定する(ビューが右クリック位置のグラフ座標を渡す)。</summary>
        public void SetSpawnLocation(Point location) => SpawnLocation = location;

        /// <summary>
        /// 追加パレット(検索付き)の項目を作る。項目実行で <see cref="AddNodeCommand"/> が
        /// <see cref="SpawnLocation"/> へノードを生成する。ビューは表示(SearchPalette)だけ担う。
        /// </summary>
        public IReadOnlyList<SearchPaletteItem> BuildPaletteItems() => PaletteEntries
            .Select(entry => new SearchPaletteItem
            {
                DisplayName = entry.DisplayName,
                Execute = () => AddNodeCommand.Execute(entry),
            })
            .ToList();

        /// <summary>右クリックパレットからの追加(マウス位置=<see cref="SpawnLocation"/> に置く)。</summary>
        [RelayCommand]
        private void AddNode(NodeCatalogEntry? entry) => CreateNodeAt(entry, SpawnLocation);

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

            // 追加直後に選択 → DetailPanel に出す(Unreal 同様、置いたら即編集できる)。
            SelectedNodes.Clear();
            SelectedNodes.Add(vm);
            Compile();
        }

        [RelayCommand]
        private void DeleteSelection()
        {
            var targets = SelectedNodes.Where(n => n.CanDelete).ToList();
            if (targets.Count == 0)
            {
                return;
            }

            // Undo 用に、消すノードと(ノードに繋がる=隣接 Edge を含む)接続をスナップショット。
            var removedNodes = targets.ToList();
            var removedConnections = Connections
                .Where(c => targets.Contains(c.Output.Node) || targets.Contains(c.Input.Node))
                .Distinct().ToList();

            void Apply()
            {
                foreach (MaterialNodeViewModel nodeVm in removedNodes)
                {
                    // ノード削除に伴い、そのノードに繋がる接続線(隣接 Edge)も消える。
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

            void Restore()
            {
                foreach (MaterialNodeViewModel nodeVm in removedNodes)
                {
                    _graph.Add(nodeVm.Model);
                    _nodeMap[nodeVm.Model] = nodeVm;
                    foreach (ConnectorViewModel input in nodeVm.Input)
                    {
                        input.DefaultValueEdited = Compile;
                    }
                    Nodes.Add(nodeVm);
                }
                foreach (ConnectionViewModel c in removedConnections)
                {
                    // モデル接続を張り直し、保持していた VM をそのまま復帰させる。
                    MaterialConnection model = _graph.Connect(c.Output.Pin, c.Input.Pin);
                    c.RebindModel(model);
                    Connections.Add(c);
                }
                RefreshConnectedFlags();
                Compile();
            }

            Apply();
            _undo?.Push("Delete Node" + (removedNodes.Count > 1 ? "s" : ""), undo: Restore, redo: Apply);
        }

        // ---- ノード移動の Undo(ドラッグ開始〜完了を1単位に)----

        // ドラッグ開始時点の全ノード位置。グループ移動で内包ノードも動くため全件控える。
        private Dictionary<MaterialNodeViewModel, Point>? _dragStart;

        [RelayCommand]
        private void ItemsDragStarted()
        {
            if (_undo == null)
            {
                return;
            }
            _dragStart = new Dictionary<MaterialNodeViewModel, Point>();
            foreach (MaterialNodeViewModel n in Nodes)
            {
                _dragStart[n] = n.Location;
            }
        }

        [RelayCommand]
        private void ItemsDragCompleted()
        {
            Dictionary<MaterialNodeViewModel, Point>? before = _dragStart;
            _dragStart = null;
            if (_undo == null || before == null)
            {
                return;
            }
            // 実際に動いたノードだけ before/after を控える。
            var moved = new List<(MaterialNodeViewModel Node, Point From, Point To)>();
            foreach (MaterialNodeViewModel n in Nodes)
            {
                if (before.TryGetValue(n, out Point from) && from != n.Location)
                {
                    moved.Add((n, from, n.Location));
                }
            }
            if (moved.Count == 0)
            {
                return;
            }
            _undo.Push(moved.Count > 1 ? "Move Nodes" : "Move Node",
                undo: () => { foreach (var m in moved) { m.Node.Location = m.From; } },
                redo: () => { foreach (var m in moved) { m.Node.Location = m.To; } });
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

            // 型チェック(緩め): スカラ(Float1)はどちらの向きでもブリッジ可、同型も可。
            // 異なるベクタ幅同士(Float2↔Float3 等)だけ拒否。実際の型は接続後にコンパイラが解決し診断する。
            MaterialValueType ot = output.Pin.ValueType, it = input.Pin.ValueType;
            if (ot != it && ot != MaterialValueType.Float1 && it != MaterialValueType.Float1)
            {
                return; // 幅違いのベクタ同士のみ不可
            }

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

        // ---- Reroute / コメント ----

        /// <summary>接続線の途中に Reroute を挿入する(Split ジェスチャ=ダブルクリック)。</summary>
        private void InsertReroute(ConnectionViewModel connection, Point location)
        {
            NodePin from = connection.Output.Pin;
            NodePin to = connection.Input.Pin;

            // 既存接続を外す。
            _graph.Disconnect(connection.Model);
            Connections.Remove(connection);

            // Reroute ノードを分割位置に置く。
            var reroute = new RerouteNode { EditorX = location.X - 8, EditorY = location.Y - 8 };
            _graph.Add(reroute);
            AddNodeViewModel(reroute);

            // from → reroute.In、reroute.Out → to の 2 本に張り直す。
            AddConnectionViewModel(_graph.Connect(from, reroute.Inputs[0]));
            AddConnectionViewModel(_graph.Connect(reroute.Outputs[0], to));
            RefreshConnectedFlags();
            Compile();
        }

        /// <summary>
        /// コメント枠を追加する(C キー)。選択中ノードがあればそれらを内包する矩形にする。
        /// GroupingNode が枠内のノードを一緒に動かす。
        /// </summary>
        [RelayCommand]
        private void AddComment()
        {
            var comment = new CommentNode();
            var inside = SelectedNodes.Where(n => n.Model is not CommentNode).ToList();
            if (inside.Count > 0)
            {
                const double approxW = 160, approxH = 80, pad = 28, header = 32;
                double minX = inside.Min(n => n.Location.X);
                double minY = inside.Min(n => n.Location.Y);
                double maxX = inside.Max(n => n.Location.X + approxW);
                double maxY = inside.Max(n => n.Location.Y + approxH);
                comment.EditorX = minX - pad;
                comment.EditorY = minY - pad - header;
                comment.Width = (maxX - minX) + pad * 2;
                comment.Height = (maxY - minY) + pad * 2 + header;
            }
            else
            {
                comment.EditorX = SpawnLocation.X;
                comment.EditorY = SpawnLocation.Y;
            }
            _graph.Add(comment);
            MaterialNodeViewModel vm = AddNodeViewModel(comment);
            SelectedNodes.Clear();
            SelectedNodes.Add(vm);
            if (vm is CommentNodeViewModel commentVm)
            {
                CommentCreated?.Invoke(commentVm); // 作成直後にインライン編集へ
            }
        }

        // ---- コピー / ペースト / 複製 ----

        [RelayCommand]
        private void CopySelection()
        {
            MaterialClipboardData data = BuildSnapshot(SelectedNodes);
            if (data.Nodes.Count > 0)
            {
                MaterialClipboard.Data = data;
            }
        }

        /// <summary>クリップボードを指定座標(通常は表示中心)へグループの中心が来るように貼り付ける。</summary>
        public void PasteAt(Point center)
        {
            if (MaterialClipboard.Data is { } data)
            {
                PasteSnapshot(data, center, 0);
            }
        }

        [RelayCommand]
        private void Duplicate() => PasteSnapshot(BuildSnapshot(SelectedNodes), centerAt: null, offset: 28);

        // 選択ノード(Output 除く)とその集合内の接続をスナップショット化(複製を保持)。
        private MaterialClipboardData BuildSnapshot(IReadOnlyList<MaterialNodeViewModel> selection)
        {
            var sel = selection.Where(n => n.Model is not MaterialOutputNode).ToList();
            var data = new MaterialClipboardData();
            var index = new Dictionary<MaterialNode, int>();
            foreach (MaterialNodeViewModel n in sel)
            {
                index[n.Model] = data.Nodes.Count;
                data.Nodes.Add(NodeCloner.Clone(n.Model));
            }
            foreach (MaterialConnection conn in _graph.Connections)
            {
                if (index.TryGetValue(conn.From.Owner, out int fi) && index.TryGetValue(conn.To.Owner, out int ti))
                {
                    data.Connections.Add((fi, PinIndex(conn.From.Owner.Outputs, conn.From),
                        ti, PinIndex(conn.To.Owner.Inputs, conn.To)));
                }
            }
            return data;
        }

        // スナップショットを貼り付ける(さらにクローンして元データは再利用可能に)。
        // centerAt 指定時はグループの中心がそこへ来るよう配置、未指定時は offset だけずらす。
        private void PasteSnapshot(MaterialClipboardData data, Point? centerAt, double offset)
        {
            if (data.Nodes.Count == 0)
            {
                return;
            }
            double dx, dy;
            if (centerAt is { } c)
            {
                double minX = data.Nodes.Min(n => n.EditorX), minY = data.Nodes.Min(n => n.EditorY);
                double maxX = data.Nodes.Max(n => n.EditorX), maxY = data.Nodes.Max(n => n.EditorY);
                dx = c.X - (minX + maxX) / 2;
                dy = c.Y - (minY + maxY) / 2;
            }
            else
            {
                dx = offset;
                dy = offset;
            }
            var created = new List<MaterialNodeViewModel>();
            foreach (MaterialNode node in data.Nodes)
            {
                MaterialNode clone = NodeCloner.Clone(node);
                clone.EditorX += dx;
                clone.EditorY += dy;
                _graph.Add(clone);
                created.Add(AddNodeViewModel(clone));
            }
            foreach ((int from, int fromOut, int to, int toIn) in data.Connections)
            {
                if (from < created.Count && to < created.Count
                    && fromOut >= 0 && fromOut < created[from].Model.Outputs.Count
                    && toIn >= 0 && toIn < created[to].Model.Inputs.Count)
                {
                    AddConnectionViewModel(_graph.Connect(
                        created[from].Model.Outputs[fromOut], created[to].Model.Inputs[toIn]));
                }
            }
            SelectedNodes.Clear();
            foreach (MaterialNodeViewModel n in created)
            {
                SelectedNodes.Add(n);
            }
            RefreshConnectedFlags();
            Compile();
        }

        private static int PinIndex(IReadOnlyList<NodePin> pins, NodePin pin)
        {
            for (int i = 0; i < pins.Count; i++)
            {
                if (pins[i] == pin) { return i; }
            }
            return -1;
        }

        [RelayCommand]
        private void Compile()
        {
            SlangCompileResult result = new SlangMaterialCompiler().Compile(_graph);
            LastCompileResult = result;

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

            _asset?.CaptureCompileResult(
                _graph,
                result,
                diagnostics.Any(d => d.Severity == DiagnosticSeverity.Error));

            string header = string.Join("\n", diagnostics
                .Select(d => $"// [{d.Severity}] {d.Node?.Title ?? "?"}: {d.Message}"));
            CompiledSlang = header.Length > 0 ? header + "\n\n" + result.Source : result.Source;
        }

        // ---- 内部 ----

        private MaterialNodeViewModel AddNodeViewModel(MaterialNode node)
        {
            // モデル型で見た目(VM 型)を振り分け(Comment=GroupingNode / Reroute=小ドット / その他=Node)。
            MaterialNodeViewModel vm = node switch
            {
                CommentNode comment => new CommentNodeViewModel(comment),
                RerouteNode => new RerouteNodeViewModel(node),
                TextureSampleNode tex => new TextureSampleNodeViewModel(tex, _thumbnails),
                _ => new MaterialNodeViewModel(node),
            };
            _nodeMap[node] = vm;
            // 未接続入力の固定値を編集したら再コンパイルする。
            foreach (ConnectorViewModel input in vm.Input)
            {
                input.DefaultValueEdited = Compile;
            }
            // 動的ピン(Custom の InputsSpec 等)でピン集合が変わったら、接続と表示を追従させる。
            vm.ConnectorsChanged += OnNodeConnectorsChanged;
            Nodes.Add(vm);
            return vm;
        }

        /// <summary>
        /// ノードのピン集合が変わった(コネクタ VM が作り直された)とき: 消えたピンへの接続を除去し、
        /// 残る接続の VM を新しいコネクタへ張り直し、既定値編集コールバックを再接続して再コンパイルする。
        /// in-place 更新(リネーム/型変更のみ)はここへ来ない(接続はそのまま生きる)。
        /// </summary>
        private void OnNodeConnectorsChanged(MaterialNodeViewModel vm)
        {
            // モデル側: ノードのピン集合から外れたピンに残る接続(スペック縮小)を除去。
            foreach (MaterialConnection connection in _graph.Connections
                .Where(c => (c.From.Owner == vm.Model && !vm.Model.Outputs.Contains(c.From))
                    || (c.To.Owner == vm.Model && !vm.Model.Inputs.Contains(c.To)))
                .ToList())
            {
                _graph.Disconnect(connection);
            }
            // VM 側: このノードに触れる接続 VM を作り直す(旧コネクタ VM を参照しているため)。
            foreach (ConnectionViewModel cvm in Connections
                .Where(c => c.Output.Node == vm || c.Input.Node == vm)
                .ToList())
            {
                Connections.Remove(cvm);
            }
            foreach (MaterialConnection connection in _graph.Connections
                .Where(c => c.From.Owner == vm.Model || c.To.Owner == vm.Model)
                .ToList())
            {
                AddConnectionViewModel(connection);
            }
            foreach (ConnectorViewModel input in vm.Input)
            {
                input.DefaultValueEdited = Compile;
            }
            RefreshConnectedFlags();
            Compile();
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
                    new RelayCommand(() => RemoveConnection(cvm)),
                    new RelayCommand<object?>(loc => InsertReroute(cvm, loc is Point p ? p : default)));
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

        // 6.x の NodifyEditor は DataContext 更新時に SelectionModel 経由で SelectedNodes を操作するため、
        // 一時的に null 要素が混じり得る。null セーフに単一選択のみ通知する。
        private void OnSelectionChanged(object? sender, NotifyCollectionChangedEventArgs e)
        {
            MaterialNode? node = SelectedNodes.Count == 1 ? SelectedNodes[0]?.Model : null;
            UpdateNodeDetails(node);
            BuildMenuBar(); // Edit > Delete の活性が選択で変わる
        }

        // 選択が変わったら詳細パネル VM を無効化する(実構築は NodeDetails の読取時=遅延)。
        private void UpdateNodeDetails(MaterialNode? node)
        {
            // 直前ノードの INPC 購読を解除。
            if (_selectedNode != null)
            {
                _selectedNode.PropertyChanged -= OnSelectedModelChanged;
            }
            _selectedNode = node;
            // 外部変更(自分の書き込み以外)でのみ詳細を再表示する。
            if (node != null)
            {
                node.PropertyChanged += OnSelectedModelChanged;
            }

            _nodeDetails = null;
            _nodeDetailsBuilt = false;
            OnPropertyChanged(nameof(NodeDetails));
        }

        // 詳細パネル VM の実構築(単一選択のみ。複数/無選択は null=非表示)。
        private DetailPanelViewModel? BuildNodeDetails(MaterialNode? node)
        {
            if (node == null)
            {
                return null;
            }

            ConfigSchema schema = ConfigReflector.BuildSchema(node.GetType());

            // 編集子は DetailPanel 共有の registry(アセット参照ピッカー込み)を使う — ここで new しない。
            // Custom ノードの Code(複数行 Slang)はクラス Id 限定の customization(CustomNodeDetails)が差す。
            var detailVm = new DetailPanelViewModel(
                _undo,
                schema.Registry,
                new SelectionService(),
                Clipboard,
                editors: Editors,
                customizations: Customizations);

            // 詳細編集はモデルへ直接書き込む。トップレベル書き込みを深度カウンタで括る。
            var target = new NativeTarget(node, active => _detailWriteDepth += active ? 1 : -1);
            detailVm.SetObject(schema.Root, target);

            return detailVm;
        }

        private void OnSelectedModelChanged(object? sender, System.ComponentModel.PropertyChangedEventArgs e)
        {
            if (_detailWriteDepth == 0)
            {
                _nodeDetails?.Refresh(); // インライン編集/グリップ/Undo 等の外部変更を反映(未構築なら何もしない)
            }
        }
    }
}
