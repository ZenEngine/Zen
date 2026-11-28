using System;
using System.Collections.Generic;
using System.Text.Json;

namespace ZenEditor.Diagnostics.GpuMemory
{
    /// <summary>用途別の割当量(JSON の categories)。</summary>
    public sealed record GpuMemoryCategory(string Id, string Label, long AllocatedBytes, int Count);

    /// <summary>常駐リソース 1 個(テクスチャ・バッファ・加速構造)。Detail は表示用の補足(寸法・形式など)。</summary>
    public sealed record GpuMemoryResource(string Name, string Category, long SizeBytes, string Detail);

    /// <summary>RenderGraph の一時リソースのヒープ 1 枚。</summary>
    public sealed record GpuMemoryTransientHeap(int Index, long SizeBytes, long PeakUsedBytes, int LiveAllocations, int IdleFrames);

    /// <summary>直近に終わったフレームで一時ヒープに置いたテクスチャ(取得 1 回 = 1 件。論理サイズ。同じヒープの中で重なる)。</summary>
    public sealed record GpuMemoryTransientTexture(string Name, int HeapIndex, long OffsetBytes, long SizeBytes);

    /// <summary>
    /// ストリーミング中のテクスチャ 1 枚(JSON の streaming.textures。版 2 から)。FullBytes = 全 mip を置いた場合、
    /// ResidentBytes = 今置いている分(どちらもタイル単位)。Demanded = false は「どのビューからも要求が無い」。
    /// </summary>
    public sealed record GpuMemoryStreamedTexture(string Name, int Width, int Height, int Mips, string Format,
        long FullBytes, long ResidentBytes, int ResidentMip, int TailMip, int WantedMip, bool Demanded)
    {
        /// <summary>表示用の補足(寸法・形式・常駐 mip・要求 mip・全 mip の量)。</summary>
        public string Detail =>
            $"{Width}x{Height} {Format} mip {Mips} / 常駐 mip {ResidentMip}〜(全 mip なら {GpuMemoryFormat.Bytes(FullBytes)})/ "
            + (Demanded ? $"要求 mip {WantedMip}" : "要求なし");
    }

    /// <summary>ブロック量(実際に作ったヒープ・ブロックの大きさ)。名前はバックエンドに依らない(Docs/Design/GpuMemoryView.md §4)。</summary>
    public sealed record GpuMemoryBlocks(
        long GeneralBlockBytes, long GeneralAllocatedBytes,
        long RenderTargetBlockBytes, long RenderTargetAllocatedBytes,
        long UploadReadbackBlockBytes,
        long AliasingHeapBytes, int AliasingHeapCount,
        long TileHeapBytes, int TileHeapCount);

    /// <summary>GPU メモリのダンプ(形式 "zen.gpu-memory")を読んだもの。ランタイムの型には依らない。</summary>
    public sealed class GpuMemorySnapshot
    {
        public required string CapturedAt { get; init; }
        public required long FrameIndex { get; init; }
        public required string Backend { get; init; }
        public required long OsBudgetBytes { get; init; }
        public required long OsUsageBytes { get; init; }
        public required IReadOnlyList<GpuMemoryCategory> Categories { get; init; }
        public required GpuMemoryBlocks Blocks { get; init; }
        public required long AccountedBytes { get; init; }
        public required long UnaccountedBytes { get; init; }
        public required IReadOnlyList<GpuMemoryResource> Textures { get; init; }
        public required IReadOnlyList<GpuMemoryResource> Buffers { get; init; }
        public required IReadOnlyList<GpuMemoryTransientHeap> TransientHeaps { get; init; }
        public required IReadOnlyList<GpuMemoryTransientTexture> TransientTextures { get; init; }
        /// <summary>ストリーミング中のテクスチャ(今置いている量の大きい順)。版 1 のダンプには無い = 空。</summary>
        public required IReadOnlyList<GpuMemoryStreamedTexture> StreamedTextures { get; init; }

        /// <summary>用途 id の割当量(無ければ 0)。</summary>
        public long CategoryBytes(string id)
        {
            foreach (GpuMemoryCategory category in Categories)
            {
                if (category.Id == id)
                {
                    return category.AllocatedBytes;
                }
            }
            return 0;
        }
    }

    /// <summary>
    /// ダンプの読み手。形式と版を検査する(知らない版は拒否 = 欄の意味が変わったのに黙って読み違えない)。
    /// 書き手は Engine/Sources/Renderer/Private/Diagnostics/GpuMemoryDump.cpp。版を上げるときは両方を同時に直す。
    /// </summary>
    public static class GpuMemoryDumpParser
    {
        public const string Format = "zen.gpu-memory";
        /// <summary>読める最新の版。版 2 = streaming.textures(ストリーミング中のテクスチャの一覧)を追加。</summary>
        public const int SupportedVersion = 2;
        /// <summary>読める最古の版(保存済みの古いダンプを開けるように残す。版 1 はストリーミングの一覧が無い)。</summary>
        public const int OldestSupportedVersion = 1;

        /// <summary>読む。形式・版が違う、必須の欄が無い・型が違う場合は <see cref="FormatException"/>(JSON の構文誤りは <see cref="JsonException"/>)。</summary>
        public static GpuMemorySnapshot Parse(string json)
        {
            using JsonDocument document = JsonDocument.Parse(json);
            try
            {
                return ParseRoot(document.RootElement);
            }
            catch (InvalidOperationException e)
            {
                // JsonElement は型の違う読み出し(数値の欄が文字列・配列の欄がオブジェクト等)で InvalidOperationException を投げる。
                throw new FormatException($"ダンプの欄の型が違います: {e.Message}", e);
            }
        }

        private static GpuMemorySnapshot ParseRoot(JsonElement root)
        {
            if (root.ValueKind != JsonValueKind.Object)
            {
                throw new FormatException("ダンプの最上位がオブジェクトではありません");
            }
            string format = String(root, "format");
            if (format != Format)
            {
                throw new FormatException($"GPU メモリのダンプではありません(format = \"{format}\")");
            }
            long version = Long(root, "version");
            if (version < OldestSupportedVersion || version > SupportedVersion)
            {
                throw new FormatException(
                    $"知らない版のダンプです(version = {version}、対応 = {OldestSupportedVersion}〜{SupportedVersion})");
            }

            JsonElement os = Required(root, "os");
            JsonElement blocks = Required(root, "blocks");
            JsonElement summary = Required(root, "summary");

            var categories = new List<GpuMemoryCategory>();
            foreach (JsonElement c in Required(root, "categories").EnumerateArray())
            {
                categories.Add(new GpuMemoryCategory(String(c, "id"), String(c, "label"), Long(c, "allocatedBytes"), (int)Long(c, "count")));
            }

            var textures = new List<GpuMemoryResource>();
            foreach (JsonElement t in Required(root, "textures").EnumerateArray())
            {
                string detail = $"{Long(t, "width")}x{Long(t, "height")}"
                    + (Long(t, "depthOrArraySize") > 1 ? $"x{Long(t, "depthOrArraySize")}" : string.Empty)
                    + $" {String(t, "format")} mip {Long(t, "mips")}";
                textures.Add(new GpuMemoryResource(String(t, "name"), String(t, "category"), Long(t, "sizeBytes"), detail));
            }

            var buffers = new List<GpuMemoryResource>();
            foreach (JsonElement b in Required(root, "buffers").EnumerateArray())
            {
                buffers.Add(new GpuMemoryResource(String(b, "name"), String(b, "category"), Long(b, "sizeBytes"), string.Empty));
            }

            var heaps = new List<GpuMemoryTransientHeap>();
            var transientTextures = new List<GpuMemoryTransientTexture>();
            if (root.TryGetProperty("transient", out JsonElement transient))
            {
                foreach (JsonElement h in Required(transient, "heaps").EnumerateArray())
                {
                    heaps.Add(new GpuMemoryTransientHeap((int)Long(h, "index"), Long(h, "sizeBytes"), Long(h, "peakUsedBytes"),
                        (int)Long(h, "liveAllocations"), (int)Long(h, "idleFrames")));
                }
                foreach (JsonElement t in Required(transient, "textures").EnumerateArray())
                {
                    transientTextures.Add(new GpuMemoryTransientTexture(String(t, "name"), (int)Long(t, "heapIndex"),
                        Long(t, "offsetBytes"), Long(t, "sizeBytes")));
                }
            }

            // 版 2 から: ストリーミング中のテクスチャ(streaming は書き手が省くことがある。あれば textures は必須)。
            var streamedTextures = new List<GpuMemoryStreamedTexture>();
            if (version >= 2 && root.TryGetProperty("streaming", out JsonElement streaming))
            {
                foreach (JsonElement t in Required(streaming, "textures").EnumerateArray())
                {
                    streamedTextures.Add(new GpuMemoryStreamedTexture(String(t, "name"), (int)Long(t, "width"), (int)Long(t, "height"),
                        (int)Long(t, "mips"), String(t, "format"), Long(t, "fullBytes"), Long(t, "residentBytes"),
                        (int)Long(t, "residentMip"), (int)Long(t, "tailMip"), (int)Long(t, "wantedMip"),
                        Required(t, "demanded").GetBoolean()));
                }
            }

            return new GpuMemorySnapshot
            {
                CapturedAt = String(root, "capturedAt"),
                FrameIndex = Long(root, "frameIndex"),
                Backend = String(root, "backend"),
                OsBudgetBytes = Long(os, "budgetBytes"),
                OsUsageBytes = Long(os, "usageBytes"),
                Categories = categories,
                Blocks = new GpuMemoryBlocks(
                    Long(blocks, "generalBlockBytes"), Long(blocks, "generalAllocatedBytes"),
                    Long(blocks, "renderTargetBlockBytes"), Long(blocks, "renderTargetAllocatedBytes"),
                    Long(blocks, "uploadReadbackBlockBytes"),
                    Long(blocks, "aliasingHeapBytes"), (int)Long(blocks, "aliasingHeapCount"),
                    Long(blocks, "tileHeapBytes"), (int)Long(blocks, "tileHeapCount")),
                AccountedBytes = Long(summary, "accountedBytes"),
                UnaccountedBytes = Long(summary, "unaccountedBytes"),
                Textures = textures,
                Buffers = buffers,
                TransientHeaps = heaps,
                TransientTextures = transientTextures,
                StreamedTextures = streamedTextures,
            };
        }

        private static JsonElement Required(JsonElement parent, string name) =>
            parent.TryGetProperty(name, out JsonElement value)
                ? value
                : throw new FormatException($"ダンプに必須の欄 \"{name}\" がありません");

        private static string String(JsonElement parent, string name) =>
            Required(parent, name).GetString() ?? string.Empty;

        private static long Long(JsonElement parent, string name) =>
            Required(parent, name).GetInt64();
    }
}
