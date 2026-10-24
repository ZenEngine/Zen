using System;
using System.Collections.Generic;
using ZenEditor.Placement.Model;
using ZenEditor.Placement.Reference;
using ZenEditor.Terrain;

namespace ZenEditor.Placement.Compile
{
    /// <summary>グラフが命令列に落ちないとき(循環・未接続・レジスタ超過・不正パラメータ)。</summary>
    public sealed class PlacementGraphCompileException : Exception
    {
        public PlacementGraphCompileException(string message) : base(message) { }
    }

    /// <summary>
    /// 配置グラフ(DAG)→ native 命令列。Output から到達できるノードだけを後行順(トポロジカル)で発行し、
    /// レジスタは「入力の最終使用で解放 → 最小番号を再利用」で ≤ 16 に収める。到達不能ノードは無視。
    /// 同じグラフからは常に同じ命令列(ノードの走査順 = ピン番号順の深さ優先)。
    /// </summary>
    public static class PlacementGraphCompiler
    {
        /// <param name="attributes">名前付き属性の解決に使う表(null = プロジェクトの <see cref="TerrainAttributes.Current"/>)。</param>
        public static PlacementProgram Compile(PlacementGraphAsset graph, TerrainAttributeTable? attributes = null)
        {
            TerrainAttributeTable table = attributes ?? TerrainAttributes.Current;
            PlacementGraphNode? output = null;
            foreach (PlacementGraphNode node in graph.Nodes)
            {
                if (node.Kind != PlacementNodeKind.Output) continue;
                if (output != null) throw new PlacementGraphCompileException("Output node must be unique.");
                output = node;
            }
            if (output == null) throw new PlacementGraphCompileException("Graph has no Output node.");

            // 後行順(入力 → 自分)。循環は訪問中マークで検出。
            var order = new List<PlacementGraphNode>();
            var state = new Dictionary<Guid, int>(); // 1 = 訪問中, 2 = 済
            var uses = new Dictionary<Guid, int>();
            Visit(graph, output, order, state, uses);

            var program = new PlacementProgram();
            var register = new Dictionary<Guid, byte>();
            var free = new bool[PlacementProgram.RegisterCount];
            Array.Fill(free, true);
            Span<byte> src = stackalloc byte[3];

            foreach (PlacementGraphNode node in order)
            {
                int inputCount = PlacementGraphNode.InputCountOf(node.Kind);
                src.Clear();
                for (int pin = 0; pin < inputCount; pin++)
                {
                    Guid sourceId = node.SourceOf(pin)!.Value; // Visit で接続済みを保証
                    src[pin] = register[sourceId];
                }
                // 入力の最終使用ならここで解放(dst が入力レジスタを再利用できる = native は読んでから書く)。
                for (int pin = 0; pin < inputCount; pin++)
                {
                    Guid sourceId = node.SourceOf(pin)!.Value;
                    if (--uses[sourceId] == 0)
                    {
                        free[register[sourceId]] = true;
                    }
                }
                if (node.Kind == PlacementNodeKind.Output)
                {
                    program.Instructions.Add(new PlacementInstruction(PlacementOpCode.Output, A: src[0]));
                    continue;
                }
                byte dst = Allocate(free);
                register[node.Id] = dst;
                program.Instructions.Add(Emit(node, dst, src, program, table));
            }
            return program;
        }

        private static void Visit(PlacementGraphAsset graph, PlacementGraphNode node, List<PlacementGraphNode> order,
            Dictionary<Guid, int> state, Dictionary<Guid, int> uses)
        {
            if (state.TryGetValue(node.Id, out int s))
            {
                if (s == 1) throw new PlacementGraphCompileException($"Cycle through node {node.Id} ({node.Kind}).");
                return;
            }
            state[node.Id] = 1;
            int inputCount = PlacementGraphNode.InputCountOf(node.Kind);
            for (int pin = 0; pin < inputCount; pin++)
            {
                Guid? sourceId = node.SourceOf(pin);
                if (sourceId == null)
                {
                    throw new PlacementGraphCompileException($"Node {node.Id} ({node.Kind}) input pin {pin} is not connected.");
                }
                PlacementGraphNode? source = graph.FindNode(sourceId.Value)
                    ?? throw new PlacementGraphCompileException($"Node {node.Id} ({node.Kind}) input pin {pin} refers to missing node {sourceId}.");
                if (source.Kind == PlacementNodeKind.Output)
                {
                    throw new PlacementGraphCompileException("Output node cannot feed another node.");
                }
                Visit(graph, source, order, state, uses);
                uses[source.Id] = uses.TryGetValue(source.Id, out int u) ? u + 1 : 1;
            }
            state[node.Id] = 2;
            order.Add(node);
        }

        private static byte Allocate(bool[] free)
        {
            for (int i = 0; i < free.Length; i++)
            {
                if (free[i])
                {
                    free[i] = false;
                    return (byte)i;
                }
            }
            throw new PlacementGraphCompileException($"Graph needs more than {PlacementProgram.RegisterCount} registers.");
        }

        private static byte LayerParam(PlacementGraphNode node, TerrainAttributeTable table)
        {
            if (!string.IsNullOrEmpty(node.Attribute))
            {
                // 名前付き属性(§13.11)= 属性表でペイントスロットへ解決(Vector2 は Parameters[1] = 成分)。
                int component = (int)Math.Round(node.Param(1));
                if (!table.TryResolveLayer(node.Attribute, component, out int resolved))
                {
                    throw new PlacementGraphCompileException($"Node {node.Id} ({node.Kind}) attribute \"{node.Attribute}\" is not in the project's attribute table.");
                }
                return (byte)resolved;
            }
            int layer = (int)Math.Round(node.Param(0));
            if (layer < 0 || layer >= PlacementViabilityReference.LayerCount)
            {
                throw new PlacementGraphCompileException($"Node {node.Id} ({node.Kind}) layer {layer} is out of range.");
            }
            return (byte)layer;
        }

        private static PlacementInstruction Emit(PlacementGraphNode node, byte dst, ReadOnlySpan<byte> src, PlacementProgram program, TerrainAttributeTable table)
        {
            int F(int index, float fallback = 0.0f) => PlacementQuantize.ToFixed(node.Param(index, fallback));
            switch (node.Kind)
            {
                case PlacementNodeKind.WorldData:
                case PlacementNodeKind.Distance:
                    return new PlacementInstruction(PlacementOpCode.WorldData, Dst: dst, Layer: LayerParam(node, table));
                case PlacementNodeKind.Range:
                    return new PlacementInstruction(PlacementOpCode.Range, Dst: dst, A: src[0], P0: F(0), P1: F(1), P2: F(2));
                case PlacementNodeKind.Curve:
                {
                    int count = node.CurvePoints.Count / 2;
                    if (count == 0 || (node.CurvePoints.Count & 1) != 0 || count > PlacementProgram.MaxCurvePoints)
                    {
                        throw new PlacementGraphCompileException($"Curve node {node.Id} needs 1..{PlacementProgram.MaxCurvePoints} (x, y) pairs.");
                    }
                    int first = program.CurvePoints.Count;
                    foreach (float v in node.CurvePoints)
                    {
                        program.CurvePoints.Add(PlacementQuantize.ToFixed(v));
                    }
                    return new PlacementInstruction(PlacementOpCode.Curve, Dst: dst, A: src[0], P0: first, P1: count);
                }
                case PlacementNodeKind.Noise:
                    return new PlacementInstruction(PlacementOpCode.Noise, Dst: dst, P0: F(0, 1.0f), P1: (int)Math.Round(node.Param(1)));
                case PlacementNodeKind.ParentDistance:
                    return new PlacementInstruction(PlacementOpCode.ParentDistance, Dst: dst);
                case PlacementNodeKind.BiomeWeight:
                    return new PlacementInstruction(PlacementOpCode.BiomeWeight, Dst: dst);
                case PlacementNodeKind.Multiply:
                    return new PlacementInstruction(PlacementOpCode.Mul, Dst: dst, A: src[0], B: src[1]);
                case PlacementNodeKind.Add:
                    return new PlacementInstruction(PlacementOpCode.Add, Dst: dst, A: src[0], B: src[1]);
                case PlacementNodeKind.Max:
                    return new PlacementInstruction(PlacementOpCode.Max, Dst: dst, A: src[0], B: src[1]);
                case PlacementNodeKind.Min:
                    return new PlacementInstruction(PlacementOpCode.Min, Dst: dst, A: src[0], B: src[1]);
                case PlacementNodeKind.Lerp:
                    return new PlacementInstruction(PlacementOpCode.Lerp, Dst: dst, A: src[0], B: src[1], C: src[2]);
                case PlacementNodeKind.Remap:
                    return new PlacementInstruction(PlacementOpCode.Remap, Dst: dst, A: src[0], P0: F(0), P1: F(1, 1.0f), P2: F(2), P3: F(3, 1.0f));
                case PlacementNodeKind.Invert:
                    return new PlacementInstruction(PlacementOpCode.Invert, Dst: dst, A: src[0]);
                case PlacementNodeKind.Const:
                    return new PlacementInstruction(PlacementOpCode.Const, Dst: dst, P0: F(0));
                case PlacementNodeKind.Smoothstep:
                    return new PlacementInstruction(PlacementOpCode.Smoothstep, Dst: dst, A: src[0], P0: F(0), P1: F(1, 1.0f));
                case PlacementNodeKind.Threshold:
                    return new PlacementInstruction(PlacementOpCode.Threshold, Dst: dst, A: src[0], P0: F(0));
                default:
                    throw new PlacementGraphCompileException($"Unsupported node kind {node.Kind}.");
            }
        }
    }
}
