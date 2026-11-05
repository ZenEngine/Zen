using System;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Nodify;
using Nodify.Compatibility;
using Xunit;
using ZenEditor.UI;
using ZenEditor.UI.Controls;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;

namespace ZenEditor.UITests
{
    /// <summary>
    /// マテリアルエディタ View の起動(XAML ロード/テーマ解決)をヘッドレスで検証する。
    /// ホスト App は Fluent テーマしか持たない(Nodify テーマは入れない)ので、
    /// 「View が Nodify テーマを自前で取り込み、素の Window でも自己完結する」ことまで保証する。
    /// 以前の起動失敗(Static resource '…ItemContainer' not found)を実機を開かず CI で捕まえる。
    /// </summary>
    public sealed class MaterialEditorViewTests
    {
        // AssetEditor は required(注入漏れをコンパイル時に検出する設計)。テストは
        // 「サービス無し」を明示したピッカーを渡す(候補ゼロ・ボタン無しの素の表示になる)。
        private static MaterialGraphViewModel NewViewModel(MaterialGraph graph) =>
            new(graph, validator: null)
            {
                Editors = new ZenEditor.DetailPanel.PropertyEditorRegistry(),
            };

        [AvaloniaFact]
        public void MaterialEditorView_HostedInBareWindow_LoadsWithoutError()
        {
            // ランタイムと同じ「素の Window に View を載せる」経路を再現。
            var graph = new MaterialGraph();
            var vm = NewViewModel(graph);

            var window = new Window
            {
                Content = new MaterialEditorView { DataContext = vm },
            };

            // Show + レイアウトまで通すと StaticResource / ControlTheme が実際に解決される。
            // テーマ未取り込みなら KeyNotFoundException('…ItemContainer' not found) でここが落ちる。
            window.Show();
            Dispatcher.UIThread.RunJobs();

            Assert.IsType<MaterialEditorView>(window.Content);
            window.Close();
        }

        [AvaloniaFact]
        public void MaterialEditorView_SlangPreview_BoundToCompiledSlang()
        {
            // 生成 Slang プレビュー(AvaloniaEdit)が VM の CompiledSlang と添付プロパティ経由でバインドされている
            // ことを検証する(code-behind 同期でなく MVVM 経路)。
            var graph = new MaterialGraph();
            var c = new ConstantNode { Value = 0.5f };
            graph.Add(c);
            graph.Connect(c.Outputs[0], graph.Output.BaseColor);
            var vm = NewViewModel(graph); // ctor でコンパイル → CompiledSlang 設定

            var window = new Window
            {
                Width = 800,
                Height = 600,
                Content = new MaterialEditorView { DataContext = vm },
            };
            window.Show();
            Dispatcher.UIThread.RunJobs();

            AvaloniaEdit.TextEditor preview = window.GetVisualDescendants()
                .OfType<AvaloniaEdit.TextEditor>().Single();

            Assert.False(string.IsNullOrEmpty(vm.CompiledSlang));
            Assert.Equal(vm.CompiledSlang, preview.Text); // バインドで流れている
            Assert.Contains("GeneratedMaterial", preview.Text);
            window.Close();
        }

        [AvaloniaFact]
        public void MaterialEditorView_RealizesNodeContainers()
        {
            // 「ノードグラフが全く表示されない」回帰の検出。
            // ItemTemplate が正しく当たっていれば、各ノード VM に ItemContainer が生成される。
            var graph = new MaterialGraph();
            var vm = NewViewModel(graph);
            vm.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));

            var window = new Window
            {
                Width = 800,
                Height = 600,
                Content = new MaterialEditorView { DataContext = vm },
            };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.Measure(new Avalonia.Size(800, 600));
            window.Arrange(new Avalonia.Rect(0, 0, 800, 600));
            Dispatcher.UIThread.RunJobs();

            NodifyEditor editor = window.GetVisualDescendants().OfType<NodifyEditor>().Single();
            int containers = editor.GetVisualDescendants().OfType<ItemContainer>().Count();

            // Material Output + Constant の 2 ノード分のコンテナが描画される。
            Assert.Equal(vm.Nodes.Count, containers);
            Assert.True(containers >= 2);
            window.Close();
        }

        [AvaloniaFact]
        public void ContextMenu_OpensOnGraphBackground_NotOnNode()
        {
            var graph = new MaterialGraph();
            var vm = NewViewModel(graph);
            vm.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));

            var view = new MaterialEditorView { DataContext = vm };
            var window = new Window { Width = 800, Height = 600, Content = view };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.Measure(new Size(800, 600));
            window.Arrange(new Rect(0, 0, 800, 600));
            Dispatcher.UIThread.RunJobs();

            NodifyEditor editor = window.GetVisualDescendants().OfType<NodifyEditor>().Single();
            ItemContainer node = editor.GetVisualDescendants().OfType<ItemContainer>().First();

            // ノード上(ItemContainer の中)では背景パレットは開かない。
            Assert.False(view.TryOpenBackgroundPalette(node));
            // グラフ背景(エディタ)では開く。
            Assert.True(view.TryOpenBackgroundPalette(editor));

            window.Close();
        }

        [AvaloniaFact]
        public void Disconnect_FromConnectionControlParameter_RemovesWire()
        {
            // 回帰: Nodify の DisconnectCommand は接続線コントロール(CircuitConnection)自身を
            // 引数に渡す。VM が ConnectionViewModel 型を要求していると ArgumentException になる。
            var graph = new MaterialGraph();
            var vm = NewViewModel(graph);
            vm.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));
            MaterialNodeViewModel constant = vm.Nodes.Last();
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            ConnectionViewModel wire = vm.Connections.Single();

            // 実機と同じく、接続線コントロールを引数として渡す(DataContext に VM を載せて)。
            var connectionControl = new CircuitConnection { DataContext = wire };
            Exception? ex = Record.Exception(() => vm.RemoveConnectionCommand.Execute(connectionControl));

            Assert.Null(ex); // ArgumentException が出ない
            Assert.Empty(vm.Connections);
            Assert.False(constant.Output[0].IsConnected);
        }

        // ===== 接続/切断の統合テスト(ヘッドレス) =====
        // 実機では: コネクタを押す→Connector が PendingConnectionStarted を bubble→離す→Completed を bubble。
        // それを editor 上で自前購読して接続する。下では同じ routed event を直接発火して検証する。

        private static (Window window, NodifyEditor editor, MaterialGraphViewModel vm, MaterialEditorView view) OpenWithTwoNodes()
        {
            var graph = new MaterialGraph();
            var vm = NewViewModel(graph);
            vm.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));
            vm.Nodes.First(n => n.Model is ConstantNode).Location = new Point(80, 200);
            vm.Nodes.First(n => n.Model is MaterialOutputNode).Location = new Point(440, 200);

            var view = new MaterialEditorView { DataContext = vm };
            var window = new Window { Width = 900, Height = 620, Content = view };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.Measure(new Size(900, 620));
            window.Arrange(new Rect(0, 0, 900, 620));
            Dispatcher.UIThread.RunJobs();

            NodifyEditor editor = window.GetVisualDescendants().OfType<NodifyEditor>().Single();
            return (window, editor, vm, view);
        }

        [AvaloniaFact]
        public void ConnectorEvents_DragFromOutputToInput_CreateConnection()
        {
            // 回帰(本丸): コネクタの PendingConnectionStarted→Completed(実機ドラッグと同じ routed event)を
            // 発火 → 接続が成立すること。以前は PendingConnection が未購読でこれが繋がらなかった。
            var (window, editor, vm, _) = OpenWithTwoNodes();
            MaterialNodeViewModel constant = vm.Nodes.First(n => n.Model is ConstantNode);
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            ConnectorViewModel outVM = constant.Output[0];
            ConnectorViewModel inVM = output.Input[0];

            // Nodify 正規経路: editor 自身がコネクタイベントを購読し ConnectionCompletedCommand を実行する。
            Assert.NotNull(editor.ConnectionCompletedCommand);

            NodeOutput outC = editor.GetVisualDescendants().OfType<NodeOutput>()
                .First(c => ReferenceEquals(c.DataContext, outVM));

            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionStartedEvent,
                Source = outC,
            });
            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionCompletedEvent,
                Source = outC,
                TargetConnector = inVM,
            });

            Assert.Single(vm.Connections);
            Assert.Same(outVM, vm.Connections[0].Output);
            Assert.Same(inVM, vm.Connections[0].Input);

            window.Close();
        }

        [AvaloniaFact]
        public void ConnectorEvents_CanceledCompletion_DoesNotConnect()
        {
            // 空き領域で離した(Canceled=true / Target=null)場合は接続しない。
            var (window, editor, vm, _) = OpenWithTwoNodes();
            ConnectorViewModel outVM = vm.Nodes.First(n => n.Model is ConstantNode).Output[0];
            NodeOutput outC = editor.GetVisualDescendants().OfType<NodeOutput>()
                .First(c => ReferenceEquals(c.DataContext, outVM));

            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionStartedEvent,
                Source = outC,
            });
            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionCompletedEvent,
                Source = outC,
                Canceled = true,
            });

            Assert.Empty(vm.Connections);
            window.Close();
        }

        [AvaloniaFact]
        public void PendingConnection_ShowsPreviewLineWhileDragging()
        {
            // 回帰: ドラッグ中のプレビュー線。NodifyEditor.PendingConnection を置き忘れると
            // 線が出ない(接続自体は editor の ConnectionCompletedCommand で成立するので気付きにくい)。
            var (window, editor, vm, _) = OpenWithTwoNodes();
            PendingConnection pending = editor.GetVisualDescendants().OfType<PendingConnection>().Single();
            Assert.False(pending.IsVisible); // ドラッグ前は出さない

            ConnectorViewModel outVM = vm.Nodes.First(n => n.Model is ConstantNode).Output[0];
            NodeOutput outC = editor.GetVisualDescendants().OfType<NodeOutput>()
                .First(c => ReferenceEquals(c.DataContext, outVM));

            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionStartedEvent,
                Source = outC,
                Anchor = new Point(100, 200),
            });
            Assert.True(pending.IsVisible);
            Assert.Equal(new Point(100, 200), pending.SourceAnchor);

            // ドラッグでカーソル側の端点が追従する(=線が伸びる)。
            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionDragEvent,
                Source = outC,
                Anchor = new Point(100, 200),
                OffsetX = 60,
                OffsetY = 40,
            });
            Assert.Equal(new Point(160, 240), pending.TargetAnchor);

            outC.RaiseEvent(new PendingConnectionEventArgs(outVM, null)
            {
                RoutedEvent = Connector.PendingConnectionCompletedEvent,
                Source = outC,
                Canceled = true,
            });
            Assert.False(pending.IsVisible); // 離したら消える

            window.Close();
        }

        [AvaloniaFact]
        public void Connection_DisconnectCommand_IsBound_AndRemovesWire()
        {
            // 接続を VM で作り、描画された接続線の DisconnectCommand が解決していること(=null でない)、
            // 実行すると切断されることを検証(Alt+左クリックで起きる経路)。
            var (window, editor, vm, _) = OpenWithTwoNodes();
            MaterialNodeViewModel constant = vm.Nodes.First(n => n.Model is ConstantNode);
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            Dispatcher.UIThread.RunJobs();

            CircuitConnection wire = editor.GetVisualDescendants().OfType<CircuitConnection>().Single();
            Assert.NotNull(wire.DisconnectCommand); // $parent でなく DataContext 直結で解決

            wire.DisconnectCommand!.Execute(wire);
            Assert.Empty(vm.Connections);
            Assert.False(constant.Output[0].IsConnected);

            window.Close();
        }

        [AvaloniaFact]
        public void MenuBar_BuildsFromMenuService_WhenConfigured()
        {
            // 本体 IMenuService を一時的に構成し、VM が MenuBarItems(File/Edit/Add)を構築して
            // 窓クローム(EditorTitleBar)のメニューへバインドで流れることを検証(ランチャと同じ結線)。
            IMenuService? prevMenus = EditorUI.Menus;
            ICommandRegistry? prevCommands = EditorUI.Commands;
            try
            {
                var commands = new CommandRegistry();
                var menus = new MenuService(commands, new Keymap());
                MaterialEditorMenu.Register(commands, menus);
                EditorUI.Commands = commands;
                EditorUI.Menus = menus;

                var vm = NewViewModel(new MaterialGraph());
                var window = new Window
                {
                    Width = 800,
                    Height = 600,
                    Content = new MaterialEditorView { DataContext = vm },
                    DataContext = vm,
                };
                ZenEditor.UI.EditorWindowChrome.Attach(window).Bind(
                    ZenEditor.UI.EditorTitleBar.MenuItemsSourceProperty,
                    new Avalonia.Data.Binding(nameof(MaterialGraphViewModel.MenuBarItems)));
                window.Show();
                Dispatcher.UIThread.RunJobs();

                Menu menu = window.GetVisualDescendants().OfType<Menu>().Single();
                Assert.True(menu.IsVisible);
                var headers = menu.ItemsSource!.Cast<Control>().OfType<MenuItem>()
                    .Select(m => m.Header?.ToString()).ToList();
                Assert.Equal(new[] { "File", "Edit", "Add" }, headers);

                window.Close();
            }
            finally
            {
                EditorUI.Menus = prevMenus;
                EditorUI.Commands = prevCommands;
            }
        }

        // ===== 配線の切断(Ctrl+左ドラッグの切断線)=====

        [AvaloniaFact]
        public void CuttingGestures_AreWiredAndDoNotCollideWithSelection()
        {
            // 回帰: Nodify の Cutting 既定は InputKeyGesture(None) = 未割り当てで切断線が始まらず、
            // CuttingConnectionTypes も空で何も交差しなかった。Ctrl+左クリックは既定で選択の反転
            // なので、切断へ割り当てるなら反転側を退避しないと奪い合う。
            _ = OpenWithTwoNodes(); // 静的コンストラクタ(ジェスチャ設定)を走らせる

            var cutting = Assert.IsType<NodifyPressGestures.LeftPress>(EditorGestures.Mappings.Editor.Cutting.Value);
            Assert.Equal(KeyModifiers.Control, cutting.Modifiers);

            var invert = Assert.IsType<NodifyPressGestures.LeftPress>(EditorGestures.Mappings.Editor.Selection.Invert.Value);
            Assert.NotEqual(KeyModifiers.Control, invert.Modifiers); // 切断と同じにしない
            var itemInvert = Assert.IsType<NodifyPressGestures.LeftPress>(EditorGestures.Mappings.ItemContainer.Selection.Invert.Value);
            Assert.NotEqual(KeyModifiers.Control, itemInvert.Modifiers);

            Assert.Contains(typeof(CircuitConnection), NodifyEditor.CuttingConnectionTypes);
        }

        [AvaloniaFact]
        public void CuttingLine_CtrlDragAcrossWire_RemovesConnection()
        {
            var (window, editor, vm, _) = OpenWithTwoNodes();
            MaterialNodeViewModel constant = vm.Nodes.First(n => n.Model is ConstantNode);
            MaterialNodeViewModel output = vm.Nodes.First(n => n.Model is MaterialOutputNode);
            vm.StartConnectionCommand.Execute(constant.Output[0]);
            vm.CreateConnectionCommand.Execute(output.Input[0]);
            Dispatcher.UIThread.RunJobs();
            window.Measure(new Size(900, 620));
            window.Arrange(new Rect(0, 0, 900, 620));
            Dispatcher.UIThread.RunJobs();
            Assert.Single(vm.Connections);

            // 2 つのコネクタの中点を縦に横切る = 配線と必ず交差する切断線。
            // 配線はアンカー(グラフ座標)を結ぶ。コネクタ枠の中心はラベルぶんずれるので使わない。
            Point origin = editor.TranslatePoint(new Point(0, 0), window)!.Value;
            Point ToWindow(Point graph) => new(
                origin.X + (graph.X - editor.ViewportLocation.X) * editor.ViewportZoom,
                origin.Y + (graph.Y - editor.ViewportLocation.Y) * editor.ViewportZoom);
            Point a = ToWindow(constant.Output[0].Anchor);
            Point b = ToWindow(output.Input[0].Anchor);
            double midX = (a.X + b.X) / 2;
            double midY = (a.Y + b.Y) / 2;

            // 押す前に起点へ動かす(実際の操作と同じ。動かさずに押すと、自動パンが古いポインタの位置で走ってビューがずれることがある)。
            window.MouseMove(new Point(midX, midY - 60), RawInputModifiers.Control);
            Dispatcher.UIThread.RunJobs();
            window.MouseDown(new Point(midX, midY - 60), MouseButton.Left, RawInputModifiers.Control);
            Dispatcher.UIThread.RunJobs();
            window.MouseMove(new Point(midX, midY),
                RawInputModifiers.Control | RawInputModifiers.LeftMouseButton);
            Dispatcher.UIThread.RunJobs();
            Assert.True(editor.IsCutting, "テスト条件: Ctrl+左ドラッグで切断線が始まっていること");
            window.MouseMove(new Point(midX, midY + 60),
                RawInputModifiers.Control | RawInputModifiers.LeftMouseButton);
            Dispatcher.UIThread.RunJobs();
            window.MouseUp(new Point(midX, midY + 60), MouseButton.Left, RawInputModifiers.Control);
            Dispatcher.UIThread.RunJobs();

            Assert.Empty(vm.Connections);
            Assert.False(constant.Output[0].IsConnected);

            window.Close();
        }

        [AvaloniaFact]
        public void StateRecovery_StrandedPanning_ResetsStateAndCursor()
        {
            // 回帰: ウィンドウ外でボタンを離すと MouseUp が届かず Panning が固着し、
            // 移動カーソルのまま戻らなくなる。ボタン非押下のポインタ操作で回収する。
            var (window, editor, _, _) = OpenWithTwoNodes();

            // 右ドラッグでパンを開始(実機と同じ経路)。
            window.MouseDown(new Point(400, 300), MouseButton.Right);
            window.MouseMove(new Point(430, 320), RawInputModifiers.RightMouseButton);
            Dispatcher.UIThread.RunJobs();
            Assert.True(editor.IsPanning, "テスト条件: 右ドラッグでパンが始まっていること");

            // ここで MouseUp が来ない(ウィンドウ外で離した)。次に来るのはボタン非押下の移動。
            window.MouseMove(new Point(460, 340));
            Dispatcher.UIThread.RunJobs();

            Assert.False(editor.IsPanning);
            Assert.Null(editor.Cursor);

            window.Close();
        }
    }
}
