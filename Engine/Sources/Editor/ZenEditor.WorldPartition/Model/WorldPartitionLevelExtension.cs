using System;
using System.Runtime.CompilerServices;
using ZenEditor.Core.Assets;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>設定の型(<see cref="WorldPartitionLevelSettings"/>)は cook も読むので Core にある。ここは格子との相互変換だけ。</summary>
    internal static class WorldPartitionLevelSettingsGrid
    {
        public static WorldPartitionGrid ToGrid(this WorldPartitionLevelSettings settings) =>
            new WorldPartitionGrid(settings.CellSize, settings.OriginX, settings.OriginZ).Sanitized();
    }

    /// <summary>
    /// レベル(EntityAsset.Extensions)へ World Partition 設定を JSON ブロブ(Kind="worldpartition")で往復させる。
    /// ドキュメントごとの現在値を持ち、変更は <see cref="Update"/> 経由(document を dirty にする。Undo には載せない)。
    /// </summary>
    public sealed class WorldPartitionLevelExtension : IEntityDocumentExtension
    {
        public const string ExtensionKind = WorldPartitionLevelSettings.ExtensionKind;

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

        /// <summary>セルに分けて流すか(opt-in)。変えたら保存対象にする。同値なら何もしない。</summary>
        public bool SetStreamingEnabled(EntityDocument document, bool enabled)
        {
            WorldPartitionLevelSettings current = Get(document);
            if (current.Enabled == enabled)
            {
                return false;
            }
            current.Enabled = enabled;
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
            return settings.IsDefault ? null : Encode(settings);
        }

        internal static byte[] Encode(WorldPartitionLevelSettings settings) => WorldPartitionLevelSettings.Encode(settings);

        internal static WorldPartitionLevelSettings? Decode(byte[]? data) => WorldPartitionLevelSettings.Decode(data);
    }
}
