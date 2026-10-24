using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// バイオーム = 空間の意味(森・湿地・草原…。Docs/Design/ProceduralLandscape.md §5.1)。何が生えるか(植生セット)とは別物で、
    /// 植生セットは「どのバイオームに生えるか」を名前で指す。値は WorldData の u8 に ID で塗る(0 = どのバイオームでもない)。
    /// </summary>
    public sealed class BiomeDefinition
    {
        [DisplayName("名前")]
        [Description("植生セットが参照する名前(一意)")]
        public string Name { get; set; } = string.Empty;

        [DisplayName("ID")]
        [Description("格納層に塗る値 1..254(0 = どのバイオームでもない / 255 = 予約)")]
        public int Id { get; set; } = 1;

        [DisplayName("色")]
        [Description("熱図・凡例の色(#RRGGBB)")]
        public string Color { get; set; } = "#6FA35A";

        [DisplayName("説明")]
        public string Description { get; set; } = string.Empty;

        public BiomeDefinition Clone() => (BiomeDefinition)MemberwiseClone();
    }

    /// <summary>植生セットのバイオーム指定を解決した結果(焼き recipe / 実行時生成へ渡す)。</summary>
    /// <param name="Layer">格納層(PlacementWorldDataLayer の番号 = GPU 行。専用 BiomeId = 14 / Id 属性 = 10..13)。</param>
    /// <param name="Id">一致させる値(255 = 指定なし = どこでも)。</param>
    public readonly record struct BiomeBinding(int Layer, int Id)
    {
        /// <summary>専用のバイオーム ID 層(TerrainAsset.BiomeIds → WorldData 14)。</summary>
        public const int DedicatedLayer = 14;
        public const int AnyId = 255;

        /// <summary>指定なし(どのバイオームでも生える)。</summary>
        public static BiomeBinding Any => new(DedicatedLayer, AnyId);

        public bool IsAny => Id == AnyId;
    }

    /// <summary>
    /// バイオーム表 = プロジェクトで 1 つ(属性表と同じく地形ごとに持たない。植生セットが名前で参照するため)。
    /// <see cref="Attribute"/> = バイオームを塗る Id 属性(<see cref="TerrainAttributes"/> の名前)。空 = 専用の BiomeId 層
    /// (エディタの塗る道具が無い層なので、実用上は Id 属性を指す = ブラシ・ボリューム・terrain paint がそのまま使える)。
    /// </summary>
    public sealed class TerrainBiomeTable
    {
        public const int MinId = 1;
        public const int MaxId = 254;

        [DisplayName("格納する属性")]
        [Description("バイオーム ID を塗る Id 型の属性(属性表の名前)。空 = 専用の BiomeId 層")]
        public string Attribute { get; set; } = string.Empty;

        public List<BiomeDefinition> Biomes { get; set; } = new();

        public BiomeDefinition? Find(string? name)
        {
            if (string.IsNullOrEmpty(name))
            {
                return null;
            }
            foreach (BiomeDefinition b in Biomes)
            {
                if (string.Equals(b.Name, name, StringComparison.Ordinal))
                {
                    return b;
                }
            }
            return null;
        }

        public BiomeDefinition? FindById(int id)
        {
            foreach (BiomeDefinition b in Biomes)
            {
                if (b.Id == id)
                {
                    return b;
                }
            }
            return null;
        }

        /// <summary>格納層(GPU 行 / PlacementWorldDataLayer)。属性が解決できなければ false。</summary>
        public bool TryResolveStorage(TerrainAttributeTable attributes, out int layer)
        {
            if (string.IsNullOrWhiteSpace(Attribute))
            {
                layer = BiomeBinding.DedicatedLayer;
                return true;
            }
            TerrainAttribute? a = attributes.Find(Attribute);
            if (a == null || !a.IsValid || a.Kind != TerrainAttributeKind.Id)
            {
                layer = -1;
                return false;
            }
            layer = TerrainAttributeTable.GpuSlotBase + a.Slot;
            return true;
        }

        /// <summary>
        /// 植生セットのバイオーム名 → 格納層 + ID。空 = 指定なし(どこでも)。無い名前 / 格納属性が解決できない = 例外
        /// (黙って「どこでも」に落とさない = 配置グラフの名前参照と同じ規則)。
        /// </summary>
        public BiomeBinding Resolve(string? biomeName, TerrainAttributeTable attributes)
        {
            if (string.IsNullOrWhiteSpace(biomeName))
            {
                return BiomeBinding.Any;
            }
            BiomeDefinition biome = Find(biomeName)
                ?? throw new InvalidOperationException($"バイオーム \"{biomeName}\" がバイオーム表にありません(terrain.biomes で確認)");
            if (biome.Id < MinId || biome.Id > MaxId)
            {
                throw new InvalidOperationException($"バイオーム \"{biomeName}\" の ID {biome.Id} が {MinId}..{MaxId} の外です");
            }
            if (!TryResolveStorage(attributes, out int layer))
            {
                throw new InvalidOperationException($"バイオーム表の格納属性 \"{Attribute}\" が属性表に無いか Id 型ではありません");
            }
            return new BiomeBinding(layer, biome.Id);
        }

        /// <summary>矛盾の一覧(名前の空・重複・ID の範囲外と重複・格納属性)。空 = 正常。</summary>
        public List<string> Validate(TerrainAttributeTable attributes)
        {
            var errors = new List<string>();
            var names = new HashSet<string>(StringComparer.Ordinal);
            var ids = new Dictionary<int, string>();
            foreach (BiomeDefinition b in Biomes)
            {
                if (string.IsNullOrWhiteSpace(b.Name))
                {
                    errors.Add("名前が空のバイオームがあります");
                    continue;
                }
                if (!names.Add(b.Name))
                {
                    errors.Add($"バイオーム名 \"{b.Name}\" が重複しています");
                }
                if (b.Id < MinId || b.Id > MaxId)
                {
                    errors.Add($"バイオーム \"{b.Name}\" の ID {b.Id} が {MinId}..{MaxId} の外です(0 = なし / 255 = 予約)");
                }
                else if (ids.TryGetValue(b.Id, out string? other))
                {
                    errors.Add($"ID {b.Id} を \"{other}\" と \"{b.Name}\" が取り合っています");
                }
                else
                {
                    ids[b.Id] = b.Name;
                }
            }
            if (!TryResolveStorage(attributes, out _))
            {
                errors.Add($"格納属性 \"{Attribute}\" が属性表に無いか Id 型ではありません");
            }
            return errors;
        }

        public TerrainBiomeTable Clone()
        {
            var copy = new TerrainBiomeTable { Attribute = Attribute };
            foreach (BiomeDefinition b in Biomes)
            {
                copy.Biomes.Add(b.Clone());
            }
            return copy;
        }
    }

    /// <summary>
    /// プロジェクトのバイオーム表の置き場(<c>&lt;Project&gt;/Config/Biomes.json</c>)。無い = 空の表(バイオーム指定なし = どこでも)。
    /// 読み手(植生セットの cook・焼き・ブラシの値の選択)は <see cref="Current"/>。cook の CLI も同じファイルを読む。
    /// </summary>
    public static class TerrainBiomes
    {
        public const string FileName = "Biomes.json";
        private static readonly object Gate = new();
        private static readonly JsonSerializerOptions Json = new() { WriteIndented = true };
        private static TerrainBiomeTable? _current;
        private static string? _loadedFrom;

        /// <summary>表が差し替わった / 保存された。</summary>
        public static event Action? Changed;

        public static TerrainBiomeTable Current
        {
            get
            {
                lock (Gate)
                {
                    string? path = FilePath;
                    if (_current == null || !string.Equals(_loadedFrom, path, StringComparison.OrdinalIgnoreCase))
                    {
                        _current = Load(path);
                        _loadedFrom = path;
                    }
                    return _current;
                }
            }
        }

        public static string? FilePath =>
            EditorPaths.HasProject ? PathHelper.Combine(PathHelper.Combine(EditorPaths.ProjectDir, "Config"), FileName) : null;

        /// <summary>表を差し替えて保存する(属性表に対して検証し、通らなければ例外)。</summary>
        public static void Save(TerrainBiomeTable table)
        {
            List<string> errors = table.Validate(TerrainAttributes.Current);
            if (errors.Count > 0)
            {
                throw new InvalidOperationException(string.Join("; ", errors));
            }
            string? path = FilePath;
            lock (Gate)
            {
                if (path != null)
                {
                    Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                    File.WriteAllText(path, JsonSerializer.Serialize(table, Json));
                }
                _current = table;
                _loadedFrom = path;
            }
            Changed?.Invoke();
        }

        /// <summary>テスト / 一時的な差し替え(ファイルには書かない)。null = 次のアクセスで読み直す。</summary>
        public static void Override(TerrainBiomeTable? table)
        {
            lock (Gate)
            {
                _current = table;
                _loadedFrom = table != null ? FilePath : null;
            }
            Changed?.Invoke();
        }

        public static void Reload() => Override(null);

        public static TerrainBiomeTable Load(string? path)
        {
            if (path == null || !File.Exists(path))
            {
                return new TerrainBiomeTable();
            }
            try
            {
                return JsonSerializer.Deserialize<TerrainBiomeTable>(File.ReadAllText(path), Json) ?? new TerrainBiomeTable();
            }
            catch (JsonException)
            {
                return new TerrainBiomeTable();
            }
        }

        public static string Serialize(TerrainBiomeTable table) => JsonSerializer.Serialize(table, Json);
    }
}
