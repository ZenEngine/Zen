using System;
using System.Collections.Generic;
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
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;
using ZenEditor.MaterialEditor.Views;
using ZenEditor.UndoRedo;

namespace ZenEditor.UITests
{
    /// <summary>
    /// マテリアルエディタの**実マウス操作**(ヘッドレスの MouseDown/Move/Up)による配線の結合テスト。
    /// VM のコマンドを直接叩くテストでは拾えない「落とした位置で繋がる/繋がらない」「線の端点がピンからずれる」
    /// を検出する。落とし先はピンの丸・ラベル・既定値欄、ズーム/パン、逆向きドラッグ、行間の死角まで見る。
    /// </summary>
    public sealed class MaterialEditorInteractionTests
    {
        private const double WindowW = 1200, WindowH = 900;

        private sealed class Harness
        {
            public required Window Window { get; init; }
            public required NodifyEditor Editor { get; init; }
            public required MaterialGraphViewModel Vm { get; init; }
            public required UndoRedoHistory Undo { get; init; }

            public MaterialNodeViewModel Output => Vm.Nodes.First(n => n.Model is MaterialOutputNode);

            public MaterialNodeViewModel Node<T>() where T : MaterialNode => Vm.Nodes.First(n => n.Model is T);

            public void Pump()
            {
                Dispatcher.UIThread.RunJobs();
                Window.Measure(new Size(WindowW, WindowH));
                Window.Arrange(new Rect(0, 0, WindowW, WindowH));
                Dispatcher.UIThread.RunJobs();
            }

            public Connector ConnectorOf(ConnectorViewModel c) =>
                Editor.GetVisualDescendants().OfType<Connector>().First(x => ReferenceEquals(x.DataContext, c));

            // ピンの丸(テンプレート部品 PART_Connector。無ければコネクタ全体)の中心(ウィンドウ座標)。
            public Point Dot(ConnectorViewModel c)
            {
                Connector connector = ConnectorOf(c);
                Control dot = connector.GetVisualDescendants().OfType<Control>().FirstOrDefault(x => x.Name == "PART_Connector")
                    ?? connector;
                return Center(dot);
            }

            // ピン名ラベルの中心。
            public Point Label(ConnectorViewModel c) =>
                Center(ConnectorOf(c).GetVisualDescendants().OfType<TextBlock>().First(t => t.Text == c.Title));

            // 未接続スカラ入力の既定値欄の中心。
            public Point ValueBox(ConnectorViewModel c) =>
                Center(ConnectorOf(c).GetVisualDescendants().OfType<TextBox>().First(t => t.IsEffectivelyVisible));

            public Point Center(Visual v) =>
                v.TranslatePoint(new Point(v.Bounds.Width / 2, v.Bounds.Height / 2), Window)!.Value;

            // グラフ座標 → ウィンドウ座標。
            public Point ToWindow(Point graph)
            {
                Point origin = Editor.TranslatePoint(new Point(0, 0), Window)!.Value;
                return new Point(
                    origin.X + (graph.X - Editor.ViewportLocation.X) * Editor.ViewportZoom,
                    origin.Y + (graph.Y - Editor.ViewportLocation.Y) * Editor.ViewportZoom);
            }

            /// <summary>左ボタンで from → to へドラッグ(途中を数点通す = 実機のドラッグ閾値を越える)。</summary>
            public void Drag(Point from, Point to)
            {
                // 押す前に起点へ動かす(実際の操作と同じ)。動かさずに押すと、エディタが知るポインタの位置が前のまま
                // (初回は左上の端)で、配線のドラッグの自動パンがその位置で走り、最初の移動までにビューが 1 刻みずれることがある。
                Window.MouseMove(from);
                Dispatcher.UIThread.RunJobs();
                Window.MouseDown(from, MouseButton.Left);
                Dispatcher.UIThread.RunJobs();
                for (int i = 1; i <= 6; i++)
                {
                    double t = i / 6.0;
                    Window.MouseMove(new Point(from.X + (to.X - from.X) * t, from.Y + (to.Y - from.Y) * t),
                        RawInputModifiers.LeftMouseButton);
                    Dispatcher.UIThread.RunJobs();
                }
                Window.MouseUp(to, MouseButton.Left);
                Pump();
            }

            public void Click(Point at)
            {
                Window.MouseDown(at, MouseButton.Left);
                Dispatcher.UIThread.RunJobs();
                Window.MouseUp(at, MouseButton.Left);
                Pump();
            }

            public bool IsWired(ConnectorViewModel output, ConnectorViewModel input) =>
                Vm.Connections.Any(c => c.Output == output && c.Input == input);
        }

        private static Harness Open(Action<MaterialGraphViewModel>? setup = null)
        {
            var graph = new MaterialGraph();
            var undo = new UndoRedoHistory();
            var vm = new MaterialGraphViewModel(graph, validator: null, undo: undo)
            {
                Editors = new ZenEditor.DetailPanel.PropertyEditorRegistry(),
            };
            vm.SpawnNodeCommand.Execute(NodeCatalog.Entries.First(e => e.DisplayName == "Constant"));
            vm.Nodes.First(n => n.Model is ConstantNode).Location = new Point(60, 120);
            vm.Nodes.First(n => n.Model is MaterialOutputNode).Location = new Point(420, 60);
            setup?.Invoke(vm);
            vm.SelectedNodes.Clear();

            var view = new MaterialEditorView { DataContext = vm };
            var window = new Window { Width = WindowW, Height = WindowH, Content = view };
            window.Show();
            var h = new Harness
            {
                Window = window,
                Editor = window.GetVisualDescendants().OfType<NodifyEditor>().Single(),
                Vm = vm,
                Undo = undo,
            };
            h.Pump();
            return h;
        }

        private static NodeCatalogEntry Entry(string name) => NodeCatalog.Entries.First(e => e.DisplayName == name);

        // ===== 落とし先ごとに繋がること =====

        [AvaloniaFact]
        public void Drag_OutputDot_ToInputDot_Connects()
        {
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0]; // Base Color

            h.Drag(h.Dot(from), h.Dot(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void Drag_OutputDot_ToInputLabel_Connects()
        {
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0];

            h.Drag(h.Dot(from), h.Label(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void Drag_OutputDot_ToDefaultValueBox_Connects()
        {
            // 未接続スカラ入力(Roughness)は行に既定値欄がある。その上に落としても繋がること。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input.First(c => c.Title == "Roughness");

            h.Drag(h.Dot(from), h.ValueBox(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void Drag_Reverse_InputDot_ToOutputDot_Connects()
        {
            Harness h = Open();
            ConnectorViewModel output = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel input = h.Output.Input.First(c => c.Title == "Metallic");

            h.Drag(h.Dot(input), h.Dot(output));

            Assert.True(h.IsWired(output, input));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void Drag_FromOutputLabel_Connects()
        {
            // 丸だけでなくピン名から引き始めても繋がること(当たりの広さ)。
            Harness h = Open(vm =>
            {
                vm.SpawnNodeCommand.Execute(Entry("Texture Coordinate"));
                vm.Nodes.Last().Location = new Point(60, 400);
                vm.SpawnNodeCommand.Execute(Entry("Texture Sample"));
                vm.Nodes.Last().Location = new Point(300, 400);
            });
            ConnectorViewModel from = h.Node<TextureCoordinateNode>().Output[0];
            ConnectorViewModel to = h.Node<TextureSampleNode>().Input[0];

            h.Drag(h.Label(from), h.Dot(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaTheory]
        [InlineData(0.5, 0, 0)]
        [InlineData(1.6, 0, 0)]
        [InlineData(1.0, -150, -40)]
        [InlineData(0.75, 80, 30)]
        public void Drag_UnderZoomAndPan_Connects(double zoom, double panX, double panY)
        {
            Harness h = Open();
            h.Editor.ViewportZoom = zoom;
            h.Editor.ViewportLocation = new Point(panX, panY);
            h.Pump();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0];

            h.Drag(h.Dot(from), h.Dot(to));

            Assert.True(h.IsWired(from, to), $"zoom={zoom} pan=({panX},{panY})");
            h.Window.Close();
        }

        [AvaloniaFact]
        public void Drag_ToEveryVisiblePinOfOutput_Connects()
        {
            // Output ノードの見えている全入力ピンへ、丸に落として繋がること(行ごとの当たり抜け検出)。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            var failures = new List<string>();
            foreach (ConnectorViewModel to in h.Output.Input.Where(c => c.IsShown).ToList())
            {
                h.Drag(h.Dot(from), h.Dot(to));
                if (!h.IsWired(from, to))
                {
                    failures.Add(to.Title);
                }
                h.Vm.RemoveConnections(h.Vm.Connections.ToList());
                h.Pump();
            }
            Assert.Empty(failures);
            h.Window.Close();
        }

        [AvaloniaFact]
        public void InputRows_HaveNoDeadZoneBetweenPins()
        {
            // ピン列を縦に 2px 刻みで走査し、最初のピン上端〜最後のピン下端の間で
            // 「どのピンにも繋がらない」高さが無いこと(行間の隙間に落とすと繋がらない = 体感の「繋がったりしなかったり」)。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            List<Connector> rows = h.Output.Input.Where(c => c.IsShown).Select(h.ConnectorOf).ToList();
            Point top = rows[0].TranslatePoint(new Point(0, 0), h.Window)!.Value;
            Point bottom = rows[^1].TranslatePoint(new Point(0, rows[^1].Bounds.Height), h.Window)!.Value;
            double x = h.Dot(h.Output.Input[0]).X;

            var dead = new List<double>();
            for (double y = top.Y + 1; y < bottom.Y - 1; y += 2)
            {
                h.Drag(h.Dot(from), new Point(x, y));
                if (h.Vm.Connections.Count == 0)
                {
                    dead.Add(Math.Round(y - top.Y));
                }
                h.Vm.RemoveConnections(h.Vm.Connections.ToList());
                h.Pump();
            }
            Assert.True(dead.Count == 0, "繋がらない高さ(ピン列上端からの px): " + string.Join(", ", dead));
            h.Window.Close();
        }

        // ===== 連続操作(ダブルクリック時間内の 2 回目以降の押下)=====
        // Nodify 既定のジェスチャは押下の ClickCount を見ており、2 回目の押下を LeftDoubleClick 扱いして
        // 配線ドラッグ/選択/移動を黙って始めなかった(NodifyPressGestures)。ヘッドレスの連続入力は
        // すべてダブルクリック時間内なので、実機で「素早く続けて操作した」状況をそのまま再現できる。

        [AvaloniaFact]
        public void RapidDrags_FromSameOutput_ToManyInputs_AllConnect()
        {
            // UE でよくやる「1 つの出力から続けて何本も引く」。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            string[] targets = { "Roughness", "Metallic", "Emissive", "Alpha" };
            foreach (string name in targets)
            {
                h.Drag(h.Dot(from), h.Dot(h.Output.Input.First(c => c.Title == name)));
            }
            Assert.All(targets, name => Assert.True(
                h.IsWired(from, h.Output.Input.First(c => c.Title == name)), name + " が繋がっていない"));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void RetryRightAfterDisconnect_Connects()
        {
            // 切った直後に同じピンから引き直す(以前はここで必ず失敗した)。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0];
            h.Drag(h.Dot(from), h.Dot(to));
            h.Vm.RemoveConnections(h.Vm.Connections.ToList());
            h.Pump();

            h.Drag(h.Dot(from), h.Dot(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void RetryRightAfterDropOnEmpty_Connects()
        {
            // 空き地に落とした(外した)直後、同じピンからもう一度引き直す。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0];
            Point start = h.Dot(from);
            h.Drag(start, new Point(start.X + 100, start.Y + 300));

            h.Drag(h.Dot(from), h.Dot(to));

            Assert.True(h.IsWired(from, to));
            h.Window.Close();
        }

        [AvaloniaFact]
        public void ClickNodeThenDragImmediately_MovesIt()
        {
            // ノードをクリックで選んだ直後に掴んで動かす(2 回目の押下がドラッグとして効くこと)。
            Harness h = Open();
            MaterialNodeViewModel node = h.Node<ConstantNode>();
            ItemContainer container = h.Editor.GetVisualDescendants().OfType<ItemContainer>()
                .First(c => ReferenceEquals(c.DataContext, node));
            Point grip = container.TranslatePoint(new Point(container.Bounds.Width / 2, 6), h.Window)!.Value;
            Point before = node.Location;

            h.Click(grip);
            h.Drag(grip, new Point(grip.X + 80, grip.Y + 50));

            Assert.True(node.Location.X > before.X + 40 && node.Location.Y > before.Y + 20,
                $"動いていない: {before} → {node.Location}");
            h.Window.Close();
        }

        [AvaloniaFact]
        public void DoubleClickOnWire_StillInsertsReroute()
        {
            // ジェスチャ差し替えでダブルクリックの意味(配線の Split)を壊していないこと。
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel to = h.Output.Input[0];
            h.Drag(h.Dot(from), h.Dot(to));
            Point a = h.ToWindow(from.Anchor), b = h.ToWindow(to.Anchor);
            var mid = new Point((a.X + b.X) / 2, (a.Y + b.Y) / 2);

            h.Click(mid);
            h.Click(mid); // ダブルクリック時間内 = ClickCount 2

            Assert.Contains(h.Vm.Nodes, n => n.Model is RerouteNode);
            Assert.Equal(2, h.Vm.Connections.Count);
            h.Window.Close();
        }

        // ===== 配線の端点がピンの丸に一致すること =====

        private static void AssertWireEndsOnDots(Harness h, string when)
        {
            foreach (ConnectionViewModel wire in h.Vm.Connections)
            {
                foreach (ConnectorViewModel end in new[] { wire.Output, wire.Input })
                {
                    Point anchor = h.ToWindow(end.Anchor);
                    Point dot = h.Dot(end);
                    double d = Math.Sqrt((anchor.X - dot.X) * (anchor.X - dot.X) + (anchor.Y - dot.Y) * (anchor.Y - dot.Y));
                    Assert.True(d < 2.0, $"{when}: '{end.Title}' の線端 {anchor} がピンの丸 {dot} から {d:0.0}px ずれている");
                }
            }
        }

        [AvaloniaFact]
        public void WireEnds_StayOnDots_AcrossLayoutChanges()
        {
            Harness h = Open(vm =>
            {
                vm.SpawnNodeCommand.Execute(Entry("Constant"));
                vm.Nodes.Last().Location = new Point(60, 320);
            });
            MaterialNodeViewModel c1 = h.Vm.Nodes.First(n => n.Model is ConstantNode);
            MaterialNodeViewModel c2 = h.Vm.Nodes.Last(n => n.Model is ConstantNode);
            ConnectorViewModel metallic = h.Output.Input.First(c => c.Title == "Metallic");
            ConnectorViewModel emissive = h.Output.Input.First(c => c.Title == "Emissive");

            h.Drag(h.Dot(c1.Output[0]), h.Dot(metallic)); // 既定値欄が消えて行幅が変わる
            h.Drag(h.Dot(c2.Output[0]), h.Dot(emissive));
            Assert.Equal(2, h.Vm.Connections.Count);
            AssertWireEndsOnDots(h, "接続直後");

            var output = (MaterialOutputNode)h.Output.Model;
            output.BlendMode = MaterialBlendMode.Masked; // Opacity Mask 行が現れ、下の行が下へずれる
            h.Pump();
            AssertWireEndsOnDots(h, "Masked へ切替後");

            output.BlendMode = MaterialBlendMode.SingleLayerWater; // Metallic は不使用だが接続済み = 残る
            h.Pump();
            AssertWireEndsOnDots(h, "SingleLayerWater へ切替後");

            h.Output.Location = new Point(520, 140);
            h.Pump();
            AssertWireEndsOnDots(h, "ノード移動後");

            h.Undo.Undo(); // 2 本目の接続を戻す → Emissive の既定値欄は無い(Float3)が行は再レイアウト
            h.Pump();
            AssertWireEndsOnDots(h, "Undo 後");
            h.Window.Close();
        }

        // ===== 空き地ドロップとクリック =====

        [AvaloniaFact]
        public void DropOnEmpty_RaisesPalette_AndDoesNotConnect()
        {
            Harness h = Open();
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            ConnectorViewModel? dropped = null;
            h.Vm.PinDroppedOnEmpty += c => dropped = c;

            Point start = h.Dot(from);
            h.Drag(start, new Point(start.X + 120, start.Y + 260));

            Assert.Same(from, dropped);
            Assert.Empty(h.Vm.Connections);
            h.Window.Close();
        }

        [AvaloniaFact]
        public void ClickOnPin_WithoutDragging_DoesNotOpenPaletteOrConnect()
        {
            // ピンを押して離しただけ(ドラッグなし)で追加パレットが出ると、選択のつもりのクリックが邪魔になる。
            Harness h = Open();
            ConnectorViewModel pin = h.Output.Input[0];
            bool opened = false;
            h.Vm.PinDroppedOnEmpty += _ => opened = true;

            h.Click(h.Dot(pin));

            Assert.False(opened);
            Assert.Empty(h.Vm.Connections);
            h.Window.Close();
        }

        [AvaloniaFact]
        public void DragOntoNodeBody_ConnectsToFirstCompatiblePin_OrOpensPalette()
        {
            // ノード本体(ピン以外)に落としたとき、何も起きない(無反応)のは不可。
            // 繋がるか、少なくとも追加パレットが出る(ユーザーに結果が見える)こと。
            Harness h = Open(vm =>
            {
                vm.SpawnNodeCommand.Execute(Entry("Saturate"));
                vm.Nodes.Last().Location = new Point(300, 420);
            });
            ConnectorViewModel from = h.Node<ConstantNode>().Output[0];
            MaterialNodeViewModel sat = h.Node<SaturateNode>();
            bool palette = false;
            h.Vm.PinDroppedOnEmpty += _ => palette = true;

            ItemContainer container = h.Editor.GetVisualDescendants().OfType<ItemContainer>()
                .First(c => ReferenceEquals(c.DataContext, sat));
            Point header = container.TranslatePoint(new Point(container.Bounds.Width / 2, 8), h.Window)!.Value;
            h.Drag(h.Dot(from), header);

            Assert.True(h.Vm.Connections.Count == 1 || palette, "ノード本体へのドロップが無反応");
            h.Window.Close();
        }

        // ===== 型 =====

        [AvaloniaFact]
        public void Drag_MismatchedVectorWidths_ConnectsAndFlagsError()
        {
            // Float2(UV)→ Float3(Base Color)。UE と同じく配線は張り、型エラーはノードの赤表示で知らせる。
            // (以前は黙って拒否していた = 「繋がらない」と感じる原因)
            Harness h = Open(vm =>
            {
                vm.SpawnNodeCommand.Execute(Entry("Texture Coordinate"));
                vm.Nodes.Last().Location = new Point(60, 400);
            });
            ConnectorViewModel uv = h.Node<TextureCoordinateNode>().Output[0];
            ConnectorViewModel baseColor = h.Output.Input[0];

            h.Drag(h.Dot(uv), h.Dot(baseColor));

            Assert.True(h.IsWired(uv, baseColor));
            Assert.Contains(h.Vm.Nodes, n => n.IsError);
            h.Window.Close();
        }
    }
}
