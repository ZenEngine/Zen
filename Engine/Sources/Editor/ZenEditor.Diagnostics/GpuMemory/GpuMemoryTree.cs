using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>VRAM ビューの節の種類(色分けと説明に使う)。</summary>
    public enum GpuMemoryNodeKind
    {
        Root,
        Group,
        ReadOnlyTexture,
        GpuWrittenTexture,
        Buffer,
        UploadReadback,
        AccelStruct,
        TransientHeap,
        TransientPeak,
        TransientUnused,
        StreamingTiles,
        FreeInBlocks,
        Unaccounted,
        Other,
    }

    /// <summary>VRAM ビューの木の節。面積 = <see cref="Bytes"/>(子があれば子の合計)。</summary>
    public sealed class GpuMemoryNode
    {
        private readonly List<GpuMemoryNode> _children = new();

        public GpuMemoryNode(string name, long bytes, GpuMemoryNodeKind kind, string detail = "")
        {
            Name = name;
            Bytes = Math.Max(0, bytes);
            Kind = kind;
            Detail = detail;
        }

        public string Name { get; }
        public long Bytes { get; private set; }
        public GpuMemoryNodeKind Kind { get; }
        /// <summary>表示用の補足(寸法・形式・ヒープのピークなど)。</summary>
        public string Detail { get; }
        public GpuMemoryNode? Parent { get; private set; }
        public IReadOnlyList<GpuMemoryNode> Children => _children;
        /// <summary>一時ヒープに置いたテクスチャ(論理サイズ。重なるので面積にしない = 選んだときの一覧に出す)。</summary>
        public IReadOnlyList<GpuMemoryTransientTexture> TransientTextures { get; init; } = Array.Empty<GpuMemoryTransientTexture>();

        /// <summary>子を足す(0 バイトの子は足さない = 面積の無い矩形を作らない)。親の Bytes は子の合計へ揃える。</summary>
        internal void Add(GpuMemoryNode child)
        {
            if (child.Bytes <= 0 && child.Children.Count == 0)
            {
                return;
            }
            child.Parent = this;
            _children.Add(child);
            Bytes = _children.Sum(c => c.Bytes);
        }

        /// <summary>ルートからこの節までの道(パンくず)。</summary>
        public IReadOnlyList<GpuMemoryNode> PathFromRoot()
        {
            var path = new List<GpuMemoryNode>();
            for (GpuMemoryNode? node = this; node != null; node = node.Parent)
            {
                path.Insert(0, node);
            }
            return path;
        }
    }

    /// <summary>
    /// ダンプから VRAM ビューの木を組む(Docs/Design/GpuMemoryView.md §5)。面積はどれも「確保した量」で、
    /// 一時ヒープは「ピーク使用」と「未使用」に分ける。ルート = 確保した量の合計 + 内訳外(OS の使用量 − 確保した量)。
    /// </summary>
    public static class GpuMemoryTreeBuilder
    {
        /// <summary>この割合(ルートに対して)より小さいリソースは、グループの中で「その他」にまとめる。</summary>
        public const double DefaultOtherFraction = 0.002;

        public static GpuMemoryNode Build(GpuMemorySnapshot snapshot, double otherFraction = DefaultOtherFraction)
        {
            var root = new GpuMemoryNode("VRAM", 0, GpuMemoryNodeKind.Root);
            // 「その他」へまとめる閾値はルートの大きさで決める(先に合計を見積もる)。
            long estimatedTotal = Math.Max(snapshot.AccountedBytes + snapshot.UnaccountedBytes, 1);
            long otherThreshold = (long)(estimatedTotal * otherFraction);

            root.Add(ResourceGroup("テクスチャ(読み取り専用)", GpuMemoryNodeKind.ReadOnlyTexture,
                snapshot.Textures.Where(t => t.Category == "readOnlyTexture"), otherThreshold));
            root.Add(ResourceGroup("テクスチャ(RT/深度/UAV)", GpuMemoryNodeKind.GpuWrittenTexture,
                snapshot.Textures.Where(t => t.Category == "gpuWrittenTexture"), otherThreshold));
            root.Add(ResourceGroup("バッファ", GpuMemoryNodeKind.Buffer,
                snapshot.Buffers.Where(b => b.Category == "buffer"), otherThreshold));
            root.Add(ResourceGroup("Upload/Readback", GpuMemoryNodeKind.UploadReadback,
                snapshot.Buffers.Where(b => b.Category == "uploadReadback"), otherThreshold));
            root.Add(ResourceGroup("加速構造", GpuMemoryNodeKind.AccelStruct,
                snapshot.Buffers.Where(b => b.Category is "accelStruct" or "accelStructScratch"), otherThreshold));

            // ブロックの割当量のうち、個別の一覧に出ない分(GPU の使用終了を待って解放する途中のもの・転送用のチャンク等)。
            // 用途別の集計と個別の一覧は同じ生存リソースから作るので、この差はブロック側でしか見えない。
            // GPU が書くテクスチャは RT/深度/UAV のブロック(無ければ汎用)、それ以外の既定ヒープのリソースは汎用のブロックにある。
            GpuMemoryBlocks blocks = snapshot.Blocks;
            long listedGpuWritten = snapshot.Textures.Where(t => t.Category == "gpuWrittenTexture").Sum(t => t.SizeBytes);
            long listedGeneral = snapshot.Textures.Where(t => t.Category == "readOnlyTexture").Sum(t => t.SizeBytes)
                + snapshot.Buffers.Where(b => b.Category is "buffer" or "accelStruct" or "accelStructScratch").Sum(b => b.SizeBytes);
            if (blocks.RenderTargetBlockBytes == 0)
            {
                listedGeneral += listedGpuWritten;
                listedGpuWritten = 0;
            }
            var unlisted = new GpuMemoryNode("個別内訳のない割当", 0, GpuMemoryNodeKind.Group);
            unlisted.Add(new GpuMemoryNode("汎用ブロック", blocks.GeneralAllocatedBytes - listedGeneral, GpuMemoryNodeKind.Unaccounted,
                "汎用ブロックの割当量 − 個別に出たリソースの合計(解放待ち・転送用のチャンク等)"));
            unlisted.Add(new GpuMemoryNode("RT/深度/UAV ブロック", blocks.RenderTargetAllocatedBytes - listedGpuWritten, GpuMemoryNodeKind.Unaccounted,
                "RT/深度/UAV ブロックの割当量 − 個別に出たテクスチャの合計(解放待ち等)"));
            root.Add(unlisted);

            // RenderGraph の一時ヒープ: ヒープごとに「ピーク使用」と「未使用(確保しているが使っていない)」。
            var transient = new GpuMemoryNode("RenderGraph 一時ヒープ", 0, GpuMemoryNodeKind.Group);
            foreach (GpuMemoryTransientHeap heap in snapshot.TransientHeaps)
            {
                List<GpuMemoryTransientTexture> placed = snapshot.TransientTextures.Where(t => t.HeapIndex == heap.Index)
                    .OrderByDescending(t => t.SizeBytes).ToList();
                long logical = placed.Sum(t => t.SizeBytes);
                long peak = Math.Min(heap.PeakUsedBytes, heap.SizeBytes);
                var heapNode = new GpuMemoryNode($"ヒープ #{heap.Index}", 0, GpuMemoryNodeKind.TransientHeap,
                    $"大きさ {GpuMemoryFormat.Bytes(heap.SizeBytes)} / ピーク {GpuMemoryFormat.Bytes(peak)} / "
                    + $"論理サイズの合計 {GpuMemoryFormat.Bytes(logical)}({placed.Count} 枚)")
                {
                    TransientTextures = placed,
                };
                heapNode.Add(new GpuMemoryNode("ピーク使用", peak, GpuMemoryNodeKind.TransientPeak,
                    "そのフレームで同時に生きていたテクスチャの最大(寿命を重ねて詰めた後)"));
                heapNode.Add(new GpuMemoryNode("未使用", heap.SizeBytes - peak, GpuMemoryNodeKind.TransientUnused,
                    "確保しているが、そのフレームでは使っていない(使われないヒープは一定フレームで破棄されるが、使われているヒープは縮まない)"));
                transient.Add(heapNode);
            }
            // エイリアス用ヒープの合計がプールの内訳より大きい(プール以外の利用者がいる)なら、差を出す。
            long transientListed = snapshot.TransientHeaps.Sum(h => h.SizeBytes);
            if (snapshot.Blocks.AliasingHeapBytes > transientListed)
            {
                transient.Add(new GpuMemoryNode("その他のエイリアス用ヒープ", snapshot.Blocks.AliasingHeapBytes - transientListed,
                    GpuMemoryNodeKind.TransientHeap, "RenderGraph のプール以外が作ったエイリアス用ヒープ"));
            }
            root.Add(transient);

            // ストリーミングのタイルヒープ: 一覧があれば(版 2)テクスチャごとの「今置いている量」に分け、残りを空きとして出す
            // (合計 = タイルヒープの大きさ。全 mip の量・常駐 mip・要求 mip は補足に出す)。一覧が無ければ 1 つの矩形。
            string tileDetail = $"タイルヒープ {snapshot.Blocks.TileHeapCount} 個(予約テクスチャのマップ中のタイルの置き場)";
            if (snapshot.StreamedTextures.Count == 0)
            {
                root.Add(new GpuMemoryNode("ストリーミングのタイル", snapshot.Blocks.TileHeapBytes, GpuMemoryNodeKind.StreamingTiles, tileDetail));
            }
            else
            {
                GpuMemoryNode tiles = ResourceGroup("ストリーミングのタイル", GpuMemoryNodeKind.StreamingTiles,
                    snapshot.StreamedTextures.Select(t => new GpuMemoryResource(t.Name, "streamedTexture", t.ResidentBytes, t.Detail)),
                    otherThreshold, tileDetail);
                tiles.Add(new GpuMemoryNode("タイルヒープの空き",
                    snapshot.Blocks.TileHeapBytes - snapshot.StreamedTextures.Sum(t => t.ResidentBytes), GpuMemoryNodeKind.FreeInBlocks,
                    "確保済みのタイルヒープのうち、どのテクスチャにもマップしていない分(端数・GPU の使用終了を待つ解放待ち)"));
                root.Add(tiles);
            }

            // ブロック内の空き(割当量とブロック量の差)。Upload/Readback はリング等の個別に出ない分も含む。
            var free = new GpuMemoryNode("ブロック内の空き", 0, GpuMemoryNodeKind.Group);
            free.Add(new GpuMemoryNode("汎用ブロックの空き", snapshot.Blocks.GeneralBlockBytes - snapshot.Blocks.GeneralAllocatedBytes,
                GpuMemoryNodeKind.FreeInBlocks, "サブアロケータのブロック内の空き(断片化を含む)"));
            free.Add(new GpuMemoryNode("RT/深度/UAV ブロックの空き",
                snapshot.Blocks.RenderTargetBlockBytes - snapshot.Blocks.RenderTargetAllocatedBytes,
                GpuMemoryNodeKind.FreeInBlocks, "RT・深度・UAV テクスチャ用のブロック内の空き"));
            free.Add(new GpuMemoryNode("Upload/Readback の残り",
                snapshot.Blocks.UploadReadbackBlockBytes - snapshot.CategoryBytes("uploadReadback"),
                GpuMemoryNodeKind.FreeInBlocks, "CPU から見えるブロックのうち、個別のバッファとして出ない分(転送用のリング・空き)"));
            root.Add(free);

            root.Add(new GpuMemoryNode("内訳外", snapshot.UnaccountedBytes, GpuMemoryNodeKind.Unaccounted,
                "OS の使用量 − 確保した量(スワップチェーン・PSO・ディスクリプタヒープ等、内訳に出ない分)"));
            return root;
        }

        private static GpuMemoryNode ResourceGroup(string name, GpuMemoryNodeKind kind, IEnumerable<GpuMemoryResource> resources,
            long otherThreshold, string detail = "")
        {
            var group = new GpuMemoryNode(name, 0, GpuMemoryNodeKind.Group, detail);
            var other = new List<GpuMemoryResource>();
            foreach (GpuMemoryResource resource in resources.OrderByDescending(r => r.SizeBytes))
            {
                if (resource.SizeBytes < otherThreshold)
                {
                    other.Add(resource);
                    continue;
                }
                group.Add(new GpuMemoryNode(DisplayName(resource.Name), resource.SizeBytes, kind, resource.Detail));
            }
            if (other.Count > 0)
            {
                var otherNode = new GpuMemoryNode($"その他({other.Count} 件)", 0, GpuMemoryNodeKind.Other);
                foreach (GpuMemoryResource resource in other)
                {
                    otherNode.Add(new GpuMemoryNode(DisplayName(resource.Name), resource.SizeBytes, kind, resource.Detail));
                }
                group.Add(otherNode);
            }
            return group;
        }

        private static string DisplayName(string name) => string.IsNullOrEmpty(name) ? "(名前なし)" : name;
    }

    /// <summary>表示用の数値の書式。</summary>
    public static class GpuMemoryFormat
    {
        public static string Bytes(long bytes)
        {
            const double kb = 1024.0;
            if (bytes >= kb * kb * kb)
            {
                return $"{bytes / (kb * kb * kb):0.00} GB";
            }
            if (bytes >= kb * kb)
            {
                return $"{bytes / (kb * kb):0.0} MB";
            }
            if (bytes >= kb)
            {
                return $"{bytes / kb:0.0} KB";
            }
            return $"{bytes} B";
        }
    }
}
