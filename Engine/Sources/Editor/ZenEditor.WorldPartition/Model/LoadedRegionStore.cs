using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;
using ZenEditor.Core;

namespace ZenEditor.WorldPartition.Model
{
    /// <summary>
    /// ロード領域のユーザー状態(レベルごと)。レベル資産には入れず <c>Saved/WorldPartition/&lt;levelId&gt;.json</c> に持つ
    /// (UE がエディタのロード状態をマップに保存しないのと同じ考え)。id の無い未保存レベルは記憶しない。
    /// </summary>
    public sealed class LoadedRegionStore
    {
        private static readonly JsonSerializerOptions s_json = new() { WriteIndented = true };

        private readonly Func<string> _directory;

        public LoadedRegionStore() : this(() => EditorPaths.SavedSubDir("WorldPartition")) { }

        /// <summary>保存先ディレクトリを差し替える(テスト用)。</summary>
        public LoadedRegionStore(Func<string> directory) => _directory = directory;

        private sealed class RegionDto
        {
            [JsonPropertyName("minX")] public int MinX { get; set; }
            [JsonPropertyName("minZ")] public int MinZ { get; set; }
            [JsonPropertyName("maxX")] public int MaxX { get; set; }
            [JsonPropertyName("maxZ")] public int MaxZ { get; set; }
        }

        private sealed class FileDto
        {
            [JsonPropertyName("regions")] public List<RegionDto> Regions { get; set; } = new();
        }

        public string PathFor(AssetId level) => Path.Combine(_directory(), level.ToString() + ".json");

        public IReadOnlyList<CellRect> Load(AssetId level)
        {
            if (!level.IsValid)
            {
                return Array.Empty<CellRect>();
            }
            string path = PathFor(level);
            if (!File.Exists(path))
            {
                return Array.Empty<CellRect>();
            }
            try
            {
                FileDto? dto = JsonSerializer.Deserialize<FileDto>(File.ReadAllBytes(path), s_json);
                if (dto == null)
                {
                    return Array.Empty<CellRect>();
                }
                var result = new List<CellRect>(dto.Regions.Count);
                foreach (RegionDto r in dto.Regions)
                {
                    result.Add(CellRect.FromCorners(r.MinX, r.MinZ, r.MaxX, r.MaxZ));
                }
                return result;
            }
            catch (Exception ex) when (ex is IOException or JsonException or UnauthorizedAccessException)
            {
                return Array.Empty<CellRect>();
            }
        }

        public void Save(AssetId level, IReadOnlyList<CellRect> regions)
        {
            if (!level.IsValid)
            {
                return;
            }
            string path = PathFor(level);
            try
            {
                if (regions.Count == 0)
                {
                    if (File.Exists(path))
                    {
                        File.Delete(path);
                    }
                    return;
                }
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                var dto = new FileDto();
                foreach (CellRect r in regions)
                {
                    dto.Regions.Add(new RegionDto { MinX = r.MinX, MinZ = r.MinZ, MaxX = r.MaxX, MaxZ = r.MaxZ });
                }
                File.WriteAllBytes(path, JsonSerializer.SerializeToUtf8Bytes(dto, s_json));
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
            {
                // ユーザー状態の保存失敗で編集を止めない(次回開いたときに領域が無いだけ)。
            }
        }
    }
}
