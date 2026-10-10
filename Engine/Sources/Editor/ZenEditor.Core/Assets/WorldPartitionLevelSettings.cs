using System;
using System.Linq;
using System.Numerics;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// レベルに載る World Partition 設定(EntityAsset.Extensions の JSON ブロブ。Kind="worldpartition")。
    /// 編集(WorldPartition エディタ)と cook(LevelCooker)の両方が読むので Core に置く。ロード領域はここに入れない(ユーザー状態)。
    /// <see cref="Enabled"/> = セルに分けて流す(opt-in。既定は分けない = 全部常時常駐。Docs/Design/WorldPartition.md §14.1)。
    /// </summary>
    public sealed class WorldPartitionLevelSettings
    {
        public const string ExtensionKind = "worldpartition";
        public const double DefaultCellSize = 64.0;

        private static readonly JsonSerializerOptions s_json = new() { WriteIndented = false };

        [JsonPropertyName("enabled")] public bool Enabled { get; set; }
        [JsonPropertyName("cellSize")] public double CellSize { get; set; } = DefaultCellSize;
        [JsonPropertyName("originX")] public double OriginX { get; set; }
        [JsonPropertyName("originZ")] public double OriginZ { get; set; }

        /// <summary>既定値のまま(拡張ブロブを持たないレベルと同じ)。</summary>
        [JsonIgnore]
        public bool IsDefault => !Enabled && CellSize == DefaultCellSize && OriginX == 0 && OriginZ == 0;

        public static byte[] Encode(WorldPartitionLevelSettings settings) => JsonSerializer.SerializeToUtf8Bytes(settings, s_json);

        /// <summary>壊れた・空のブロブは null(呼び出し側が既定値で開く。レベル自体は開ける)。</summary>
        public static WorldPartitionLevelSettings? Decode(byte[]? data)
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
                return null;
            }
        }

        /// <summary>保存済みのレベルから読む(cook 用)。無ければ既定値。</summary>
        public static WorldPartitionLevelSettings Read(EntityAsset asset)
        {
            DocumentExtensionRecord? record = asset.Extensions
                .FirstOrDefault(static e => string.Equals(e.Kind, ExtensionKind, StringComparison.Ordinal));
            return Decode(record?.Data) ?? new WorldPartitionLevelSettings();
        }
    }

    /// <summary>
    /// 資産のローカルの bounds(cook が World Partition のセルの所属と格子を決めるのに使う)。メッシュ資産が実装する。
    /// 要約(import 時に機械生成)から返し、bulk は開かない。
    /// </summary>
    public interface IAssetLocalBounds
    {
        bool TryGetLocalBounds(out Vector3 min, out Vector3 max);
    }
}
