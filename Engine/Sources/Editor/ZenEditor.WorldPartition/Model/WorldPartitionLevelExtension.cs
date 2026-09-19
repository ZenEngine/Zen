using System;
using System.Runtime.CompilerServices;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core.Assets;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>レベルに載る World Partition 設定(セルサイズ/グリッド原点)。ロード領域はここに入れない(ユーザー状態)。</summary>
    public sealed class WorldPartitionLevelSettings
    {
        [JsonPropertyName("cellSize")] public double CellSize { get; set; } = WorldPartitionGrid.Default.CellSize;
        [JsonPropertyName("originX")] public double OriginX { get; set; }
        [JsonPropertyName("originZ")] public double OriginZ { get; set; }

        public WorldPartitionGrid ToGrid() => new WorldPartitionGrid(CellSize, OriginX, OriginZ).Sanitized();

        public static WorldPartitionLevelSettings FromGrid(WorldPartitionGrid grid)
        {
            grid = grid.Sanitized();
            return new WorldPartitionLevelSettings { CellSize = grid.CellSize, OriginX = grid.OriginX, OriginZ = grid.OriginZ };
        }
    }

    /// <summary>
    /// レベル(EntityAsset.Extensions)へ World Partition 設定を JSON ブロブ(Kind="worldpartition")で往復させる。
    /// ドキュメントごとの現在値を持ち、変更は <see cref="Update"/> 経由(document を dirty にする。Undo には載せない)。
    /// </summary>
    public sealed class WorldPartitionLevelExtension : IEntityDocumentExtension
    {
        public const string ExtensionKind = "worldpartition";

        private static readonly JsonSerializerOptions s_json = new() { WriteIndented = false };

        private readonly ConditionalWeakTable<EntityDocument, WorldPartitionLevelSettings> _settings = new();

        public string Kind => ExtensionKind;

        /// <summary>設定が変わったとき(引数 = 対象ドキュメント)。</summary>
        public event Action<EntityDocument>? Changed;

        public WorldPartitionLevelSettings Get(EntityDocument document) =>
            _settings.GetValue(document, _ => new WorldPartitionLevelSettings());

        public WorldPartitionGrid GridOf(EntityDocument document) => Get(document).ToGrid();

        /// <summary>設定を差し替えて保存対象にする。同値なら何もしない。</summary>
        public bool Update(EntityDocument document, WorldPartitionGrid grid)
        {
            grid = grid.Sanitized();
            WorldPartitionLevelSettings current = Get(document);
            if (current.ToGrid() == grid)
            {
                return false;
            }
            current.CellSize = grid.CellSize;
            current.OriginX = grid.OriginX;
            current.OriginZ = grid.OriginZ;
            document.MarkDirty();
            Changed?.Invoke(document);
            return true;
        }

        public void Hydrate(EntityDocument document, byte[]? data)
        {
            WorldPartitionLevelSettings settings = Decode(data) ?? new WorldPartitionLevelSettings();
            _settings.AddOrUpdate(document, settings);
        }

        public byte[]? Capture(EntityDocument document)
        {
            if (!_settings.TryGetValue(document, out WorldPartitionLevelSettings? settings))
            {
                return null;
            }
            // 既定値のままなら書かない(拡張ブロブを持たないレベルと同じ形に保つ)。
            return settings.ToGrid() == WorldPartitionGrid.Default ? null : Encode(settings);
        }

        internal static byte[] Encode(WorldPartitionLevelSettings settings) =>
            JsonSerializer.SerializeToUtf8Bytes(settings, s_json);

        internal static WorldPartitionLevelSettings? Decode(byte[]? data)
        {
            if (data is not { Length: > 0 })
            {
                return null;
            }
            try
            {
                return JsonSerializer.Deserialize<WorldPartitionLevelSettings>(data, s_json);
            }
            catch (JsonException)
            {
                return null; // 壊れたブロブは既定値で開く(レベル自体は開ける)
            }
        }
    }
}
