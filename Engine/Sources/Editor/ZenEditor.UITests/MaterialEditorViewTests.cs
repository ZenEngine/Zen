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
using Xunit;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.Integration;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;
using ZenEditor.UI;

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
                AssetEditor = new ZenEditor.DetailPanel.AssetReferencePropertyEditor(null, null, null, null, null, null),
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
                ZenEditor.Controls.EditorWindowChrome.Attach(window).Bind(
                    ZenEditor.Controls.EditorTitleBar.MenuItemsSourceProperty,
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
    }
}
