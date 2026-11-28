using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Diagnostics.GpuMemory;

namespace ZenEditor.Tests
{
    /// <summary>
    /// VRAM ビュー(Docs/Design/GpuMemoryView.md)の純関数部分と VM。ダンプの読み手(形式・版の検査)、木(合計・内訳外・その他へのまとめ・
    /// 一時ヒープのピークと未使用)、Treemap の配置(面積比・はみ出さない・重ならない・ヒットテスト)、VM(取得・クリックで入る・戻る)。
    /// </summary>
    public class GpuMemoryViewTests
    {
        private const long MB = 1L << 20;

        // ランタイムの書き手(GpuMemoryDump.cpp)と同じ形の最小のダンプ。
        private static string SampleJson(int version = 2, string format = "zen.gpu-memory") => $$"""
            {
              "format": "{{format}}", "version": {{version}}, "capturedAt": "2026-10-08T01:02:03", "frameIndex": 200, "backend": "d3d12",
              "os": { "budgetBytes": {{8000 * MB}}, "usageBytes": {{700 * MB}} },
              "categories": [
                { "id": "readOnlyTexture", "label": "ro", "allocatedBytes": {{60 * MB}}, "count": 3 },
                { "id": "gpuWrittenTexture", "label": "rt", "allocatedBytes": {{100 * MB}}, "count": 1 },
                { "id": "buffer", "label": "buf", "allocatedBytes": {{300 * MB}}, "count": 1 },
                { "id": "uploadReadback", "label": "up", "allocatedBytes": {{4 * MB}}, "count": 1 },
                { "id": "accelStruct", "label": "as", "allocatedBytes": 0, "count": 0 },
                { "id": "accelStructScratch", "label": "ass", "allocatedBytes": 0, "count": 0 }
              ],
              "blocks": { "generalBlockBytes": {{380 * MB}}, "generalAllocatedBytes": {{360 * MB}},
                          "renderTargetBlockBytes": {{120 * MB}}, "renderTargetAllocatedBytes": {{100 * MB}},
                          "uploadReadbackBlockBytes": {{10 * MB}}, "aliasingHeapBytes": {{128 * MB}}, "aliasingHeapCount": 1,
                          "tileHeapBytes": {{32 * MB}}, "tileHeapCount": 1, "reservedTextureCount": 0, "placedTextureCount": 2,
                          "externalTextureCount": 3 },
              "summary": { "accountedBytes": {{670 * MB}}, "unaccountedBytes": {{30 * MB}},
                           "readOnlyTextureSavingDropOneMipBytes": 0, "readOnlyTextureSavingDropTwoMipsBytes": 0 },
              "textures": [
                { "name": "Big", "category": "readOnlyTexture", "sizeBytes": {{59 * MB + MB / 2}}, "width": 4096, "height": 4096,
                  "depthOrArraySize": 1, "mips": 13, "format": "BC7", "dimension": "2d", "savingDropOneMipBytes": 0 },
                { "name": "Tiny1", "category": "readOnlyTexture", "sizeBytes": {{MB / 4}}, "width": 64, "height": 64,
                  "depthOrArraySize": 1, "mips": 1, "format": "RGBA8", "dimension": "2d", "savingDropOneMipBytes": 0 },
                { "name": "Tiny2", "category": "readOnlyTexture", "sizeBytes": {{MB / 4}}, "width": 64, "height": 64,
                  "depthOrArraySize": 1, "mips": 1, "format": "RGBA8", "dimension": "2d", "savingDropOneMipBytes": 0 },
                { "name": "History", "category": "gpuWrittenTexture", "sizeBytes": {{100 * MB}}, "width": 1920, "height": 1080,
                  "depthOrArraySize": 1, "mips": 1, "format": "RGBA16F", "dimension": "2d", "savingDropOneMipBytes": 0 }
              ],
              "buffers": [
                { "name": "MeshPool", "category": "buffer", "sizeBytes": {{300 * MB}} },
                { "name": "Upload", "category": "uploadReadback", "sizeBytes": {{4 * MB}} }
              ],
              "transient": {
                "framesUntilHeapRelease": 64, "framesUntilEviction": 16,
                "heaps": [ { "index": 0, "sizeBytes": {{128 * MB}}, "peakUsedBytes": {{120 * MB}}, "liveAllocations": 0, "idleFrames": 0 } ],
                "textures": [
                  { "name": "SceneColor", "heapIndex": 0, "offsetBytes": 0, "sizeBytes": {{100 * MB}}, "framesSinceUse": 1 },
                  { "name": "Bloom", "heapIndex": 0, "offsetBytes": {{100 * MB}}, "sizeBytes": {{99 * MB}}, "framesSinceUse": 1 }
                ],
                "buffers": []
              },
              "streaming": { "streamedTextures": 0, "requestedTextures": 0, "committedBytes": 0, "residentBytes": 0,
                             "tileHeapBytes": {{32 * MB}}, "tileHeapCount": 1, "pendingReleases": 0, "textures": [] }
            }
            """;

        // ストリーミング中のテクスチャ 2 枚(タイルヒープ 32 MB のうち 21 MB + 3 MB をマップ中)。
        private static string StreamedTexturesJson() => $$"""
            "textures": [
              { "name": "Wall_n", "width": 4096, "height": 4096, "mips": 13, "format": "BC5", "fullBytes": {{22 * MB}},
                "residentBytes": {{21 * MB}}, "residentMip": 0, "tailMip": 5, "demanded": true, "wantedMip": 0 },
              { "name": "Far_bc", "width": 4096, "height": 4096, "mips": 13, "format": "BC7", "fullBytes": {{22 * MB}},
                "residentBytes": {{3 * MB}}, "residentMip": 3, "tailMip": 5, "demanded": false, "wantedMip": 5 }
            ]
            """;

        private static GpuMemoryNode Child(GpuMemoryNode node, string name) => node.Children.Single(c => c.Name == name);

        [Fact]
        public void Parser_ReadsTheRuntimeFormat_AndRejectsOtherFormatsAndVersions()
        {
            GpuMemorySnapshot snapshot = GpuMemoryDumpParser.Parse(SampleJson());
            Assert.Equal(700 * MB, snapshot.OsUsageBytes);
            Assert.Equal(4, snapshot.Textures.Count);
            Assert.Equal("4096x4096 BC7 mip 13", snapshot.Textures[0].Detail);
            Assert.Single(snapshot.TransientHeaps);
            Assert.Equal(120 * MB, snapshot.TransientHeaps[0].PeakUsedBytes);
            Assert.Equal(2, snapshot.TransientTextures.Count);
            Assert.Equal(300 * MB, snapshot.CategoryBytes("buffer"));

            Assert.Empty(snapshot.StreamedTextures);

            // 版 1(ストリーミングの一覧が無い古いダンプ)は読める。知らない版は拒否する。
            Assert.Empty(GpuMemoryDumpParser.Parse(SampleJson(version: 1).Replace(", \"textures\": [] }", " }")).StreamedTextures);
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(SampleJson(version: 0)));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(SampleJson(version: 3)));
            // 版 2 で streaming があるのに一覧が無いのは形式違反。
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(SampleJson().Replace(", \"textures\": [] }", " }")));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(SampleJson(format: "something-else")));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse("""{ "format": "zen.gpu-memory", "version": 1 }"""));
        }

        [Fact]
        public void Tree_SumsToAccountedPlusUnaccounted_AndSplitsTransientHeapIntoPeakAndUnused()
        {
            GpuMemorySnapshot snapshot = GpuMemoryDumpParser.Parse(SampleJson());
            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(snapshot);

            // ルート = リソース(割当量)+ ブロック内の空き + 一時ヒープ + タイル + 内訳外 = accounted + unaccounted。
            Assert.Equal(snapshot.AccountedBytes + snapshot.UnaccountedBytes, root.Bytes);
            foreach (GpuMemoryNode group in root.Children)
            {
                Assert.Equal(group.Children.Count == 0 ? group.Bytes : group.Children.Sum(c => c.Bytes), group.Bytes);
                Assert.Same(root, group.Parent);
            }

            GpuMemoryNode heap = Child(Child(root, "RenderGraph 一時ヒープ"), "ヒープ #0");
            Assert.Equal(128 * MB, heap.Bytes);
            Assert.Equal(120 * MB, Child(heap, "ピーク使用").Bytes);
            Assert.Equal(8 * MB, Child(heap, "未使用").Bytes);
            Assert.Equal(2, heap.TransientTextures.Count); // 論理サイズ(199 MB)は面積にせず一覧で持つ

            Assert.Equal(30 * MB, Child(root, "内訳外").Bytes);
            GpuMemoryNode free = Child(root, "ブロック内の空き");
            Assert.Equal(20 * MB, Child(free, "汎用ブロックの空き").Bytes);
            Assert.Equal(20 * MB, Child(free, "RT/深度/UAV ブロックの空き").Bytes);
            Assert.Equal(6 * MB, Child(free, "Upload/Readback の残り").Bytes);
            Assert.DoesNotContain(root.Children, c => c.Name == "加速構造"); // 0 バイトの節は作らない
        }

        [Fact]
        public void Parser_ReportsWrongFieldTypesAsFormatException()
        {
            // 数値の欄が文字列・配列の欄がオブジェクト・最上位が配列 = JsonElement が InvalidOperationException を投げる形。
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(
                SampleJson().Replace("\"frameIndex\": 200", "\"frameIndex\": \"200\"")));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(
                SampleJson().Replace("\"heaps\": [ {", "\"heaps\": { \"x\": [ {").Replace("\"idleFrames\": 0 } ],", "\"idleFrames\": 0 } ] },")));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse(
                SampleJson().Replace($"\"budgetBytes\": {8000 * MB}", "\"budgetBytes\": [1]")));
            Assert.Throws<FormatException>(() => GpuMemoryDumpParser.Parse("[1, 2]"));
        }

        [Fact]
        public void Tree_ShowsBlockAllocationsWithoutIndividualEntries()
        {
            // 解放待ち: リソースはスロットから外れる(用途別の集計にも個別の一覧にも出ない)が、ブロックの割当には残る。
            // = 汎用ブロックの割当だけ 20 MB 増える(ブロックの大きさ・accounted は同じ = 空きが 20 MB 減る)。
            string json = SampleJson().Replace($"\"generalAllocatedBytes\": {360 * MB}", $"\"generalAllocatedBytes\": {380 * MB}");
            GpuMemorySnapshot snapshot = GpuMemoryDumpParser.Parse(json);
            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(snapshot);

            GpuMemoryNode unlisted = Child(root, "個別内訳のない割当");
            Assert.Equal(20 * MB, Child(unlisted, "汎用ブロック").Bytes);
            Assert.DoesNotContain(unlisted.Children, c => c.Name == "RT/深度/UAV ブロック"); // 一覧と割当が一致するブロックは 0 = 節なし
            Assert.DoesNotContain(Child(root, "ブロック内の空き").Children, c => c.Name == "汎用ブロックの空き"); // 空きは 0 = 節なし
            Assert.Equal(snapshot.AccountedBytes + snapshot.UnaccountedBytes, root.Bytes);

            // 一覧と割当が一致するダンプでは節を作らない。
            Assert.DoesNotContain(GpuMemoryTreeBuilder.Build(GpuMemoryDumpParser.Parse(SampleJson())).Children, c => c.Name == "個別内訳のない割当");
        }

        [Fact]
        public void Tree_DoesNotCountMappedReservedTilesTwice()
        {
            // 予約テクスチャ: マップ中のタイル(16 MB)は読み取り専用テクスチャの用途別集計にだけ入り、個別の一覧には出ない。
            // 置き場はタイルヒープ(32 MB)なので、面積は「ストリーミングのタイル」の 1 回だけ。
            string json = SampleJson().Replace($"\"id\": \"readOnlyTexture\", \"label\": \"ro\", \"allocatedBytes\": {60 * MB}, \"count\": 3",
                $"\"id\": \"readOnlyTexture\", \"label\": \"ro\", \"allocatedBytes\": {76 * MB}, \"count\": 4");
            GpuMemorySnapshot snapshot = GpuMemoryDumpParser.Parse(json);
            Assert.Equal(76 * MB, snapshot.CategoryBytes("readOnlyTexture"));
            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(snapshot);

            Assert.Equal(snapshot.AccountedBytes + snapshot.UnaccountedBytes, root.Bytes);
            Assert.Equal(60 * MB, Child(root, "テクスチャ(読み取り専用)").Bytes);
            Assert.Equal(32 * MB, Child(root, "ストリーミングのタイル").Bytes);
            Assert.DoesNotContain(root.Children, c => c.Name == "個別内訳のない割当");
        }

        [Fact]
        public void Tree_SplitsStreamingTilesPerTexture_AndKeepsTheTileHeapTotal()
        {
            string json = SampleJson().Replace("\"textures\": [] }", StreamedTexturesJson() + " }");
            GpuMemorySnapshot snapshot = GpuMemoryDumpParser.Parse(json);
            Assert.Equal(2, snapshot.StreamedTextures.Count);
            GpuMemoryStreamedTexture far = snapshot.StreamedTextures[1];
            Assert.Equal(("Far_bc", 3 * MB, 22 * MB, 3, 5, false), (far.Name, far.ResidentBytes, far.FullBytes, far.ResidentMip, far.TailMip, far.Demanded));

            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(snapshot);
            // 面積の合計は変わらない(タイルヒープの大きさのまま = 一覧を足しても二重に数えない)。
            Assert.Equal(snapshot.AccountedBytes + snapshot.UnaccountedBytes, root.Bytes);
            GpuMemoryNode tiles = Child(root, "ストリーミングのタイル");
            Assert.Equal(32 * MB, tiles.Bytes);
            Assert.Equal(21 * MB, Child(tiles, "Wall_n").Bytes);
            Assert.Equal(GpuMemoryNodeKind.StreamingTiles, Child(tiles, "Wall_n").Kind);
            Assert.Equal(3 * MB, Child(tiles, "Far_bc").Bytes);
            Assert.Equal(8 * MB, Child(tiles, "タイルヒープの空き").Bytes);
            // 補足に常駐 mip・要求 mip・全 mip の量が出る。
            Assert.Contains("常駐 mip 0", Child(tiles, "Wall_n").Detail);
            Assert.Contains("要求 mip 0", Child(tiles, "Wall_n").Detail);
            Assert.Contains("22.0 MB", Child(tiles, "Far_bc").Detail);
            Assert.Contains("要求なし", Child(tiles, "Far_bc").Detail);
        }

        [Fact]
        public void Tree_GroupsSmallResourcesIntoOther()
        {
            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(GpuMemoryDumpParser.Parse(SampleJson()), otherFraction: 0.01);
            GpuMemoryNode textures = Child(root, "テクスチャ(読み取り専用)");
            Assert.Contains(textures.Children, c => c.Name == "Big");
            GpuMemoryNode other = Child(textures, "その他(2 件)");
            Assert.Equal(GpuMemoryNodeKind.Other, other.Kind);
            Assert.Equal(MB / 2, other.Bytes);
            Assert.Equal(new[] { "Tiny1", "Tiny2" }, other.Children.Select(c => c.Name).OrderBy(n => n).ToArray());
        }

        [Fact]
        public void Squarify_AreasAreProportional_InsideBounds_AndDoNotOverlap()
        {
            var weights = new List<double> { 6, 6, 4, 3, 2, 2, 1, 0 };
            var bounds = new TreemapRect(10, 20, 600, 400);
            IReadOnlyList<TreemapRect> rects = TreemapLayout.Squarify(weights, bounds);
            Assert.Equal(weights.Count, rects.Count);
            double total = weights.Sum();
            for (int i = 0; i < weights.Count; i++)
            {
                TreemapRect r = rects[i];
                Assert.Equal(bounds.Area * weights[i] / total, r.Area, 6);
                Assert.True(r.X >= bounds.X - 1e-9 && r.Y >= bounds.Y - 1e-9 && r.Right <= bounds.Right + 1e-9 && r.Bottom <= bounds.Bottom + 1e-9,
                    $"矩形 {i} がはみ出している: {r}");
            }
            for (int i = 0; i < rects.Count; i++)
            {
                for (int j = i + 1; j < rects.Count; j++)
                {
                    double overlapW = Math.Min(rects[i].Right, rects[j].Right) - Math.Max(rects[i].X, rects[j].X);
                    double overlapH = Math.Min(rects[i].Bottom, rects[j].Bottom) - Math.Max(rects[i].Y, rects[j].Y);
                    Assert.False(overlapW > 1e-6 && overlapH > 1e-6, $"矩形 {i} と {j} が重なっている");
                }
            }
            // squarified = 細長くしない(この入力では縦横比 4 以内に収まる)。
            for (int i = 0; i < weights.Count - 1; i++)
            {
                double ratio = Math.Max(rects[i].Width / rects[i].Height, rects[i].Height / rects[i].Width);
                Assert.True(ratio < 4, $"矩形 {i} が細長い({ratio:0.0})");
            }
        }

        [Fact]
        public void Treemap_NestsGroupsAndHitTestsTheDeepestNode()
        {
            GpuMemoryNode root = GpuMemoryTreeBuilder.Build(GpuMemoryDumpParser.Parse(SampleJson()));
            IReadOnlyList<TreemapItem> items = GpuMemoryTreemap.Layout(root, new TreemapRect(0, 0, 1200, 800));
            TreemapItem buffers = items.Single(i => i.Node.Name == "バッファ");
            Assert.Equal(1, buffers.Depth);
            Assert.True(buffers.HasLabelStrip);
            TreemapItem meshPool = items.Single(i => i.Node.Name == "MeshPool");
            Assert.Equal(2, meshPool.Depth);
            double cx = meshPool.Rect.X + meshPool.Rect.Width / 2;
            double cy = meshPool.Rect.Y + meshPool.Rect.Height / 2;
            Assert.Same(meshPool.Node, GpuMemoryTreemap.HitTest(items, cx, cy));
            // 見出しの帯はグループ自身に当たる。
            Assert.Same(buffers.Node, GpuMemoryTreemap.HitTest(items, buffers.Rect.X + 4, buffers.Rect.Y + 4));
        }

        private sealed class FakeSource : IGpuMemoryDumpSource
        {
            public string? Error { get; set; }
            public int Captures { get; private set; }
            public string DumpDirectory => "Saved/GpuMemory";

            public Task<GpuMemoryDumpResult> CaptureAsync(CancellationToken cancellationToken = default)
            {
                Captures++;
                return Task.FromResult(Error != null
                    ? new GpuMemoryDumpResult(null, null, Error)
                    : new GpuMemoryDumpResult(GpuMemoryDumpParser.Parse(SampleJson()), "Saved/GpuMemory/x.json", null));
            }

            public Task<GpuMemoryDumpResult> LoadAsync(string path, CancellationToken cancellationToken = default) => CaptureAsync(cancellationToken);
        }

        [Fact]
        public async Task ViewModel_CaptureBuildsTree_ClickZoomsIn_AndBackZoomsOut()
        {
            var source = new FakeSource();
            var vm = new GpuMemoryViewModel(source);
            Assert.Null(vm.Root);

            await vm.CaptureCommand.ExecuteAsync(null);
            Assert.Equal(1, source.Captures);
            Assert.NotNull(vm.Root);
            Assert.Same(vm.Root, vm.Focus);
            Assert.Contains("OS の使用量 700.0 MB", vm.Summary);
            Assert.False(vm.ZoomOutCommand.CanExecute(null));

            GpuMemoryNode transient = Child(vm.Root!, "RenderGraph 一時ヒープ");
            vm.ActivateCommand.Execute(transient);
            Assert.Same(transient, vm.Focus); // 子のある節はその中へ入る
            Assert.Equal("VRAM › RenderGraph 一時ヒープ", vm.Breadcrumb);
            GpuMemoryNode heap = Child(transient, "ヒープ #0");
            vm.ActivateCommand.Execute(heap);
            Assert.True(vm.HasSelectedTransientTextures);
            Assert.Equal(2, vm.SelectedTransientTextures.Count);
            GpuMemoryNode peak = Child(heap, "ピーク使用");
            vm.ActivateCommand.Execute(peak);
            Assert.Same(heap, vm.Focus); // 子の無い節は選ぶだけ
            Assert.Same(peak, vm.Selected);

            Assert.True(vm.ZoomOutCommand.CanExecute(null));
            vm.ZoomOutCommand.Execute(null);
            vm.ZoomOutCommand.Execute(null);
            Assert.Same(vm.Root, vm.Focus);

            source.Error = "未接続";
            await vm.CaptureCommand.ExecuteAsync(null);
            Assert.Equal("未接続", vm.Status);
            Assert.NotNull(vm.Root); // 失敗しても前のダンプは残す
        }
    }
}
