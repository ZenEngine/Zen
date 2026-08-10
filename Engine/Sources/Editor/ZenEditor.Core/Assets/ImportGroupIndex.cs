using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// FBX 1 ソース由来のアセット群(Skeleton / AnimClip / SkinnedMesh)の関係を記録する
    /// エディタ専用索引。AnimClip product は joint pathHash しか持たない(骨格再 cook 耐性のための
    /// 意図的な疎結合)ため、「このクリップの既定 Skeleton」はここが唯一の真実になる。
    /// product payload / ランタイム ImportMap には依存を追加しない。
    /// 永続化は Saved/ImportGroups.json(<see cref="FavoritesStore"/> と同じ流儀・best-effort)。
    /// </summary>
    public interface IImportGroupIndex
    {
        /// <summary>
        /// シーンインポート 1 回分の骨格グループを記録する(同一ソースの再インポートは上書き)。
        /// clips が空でも骨格だけのグループとして記録する。
        /// </summary>
        void RecordGroup(string sourcePath, AssetId skeleton, IReadOnlyCollection<AssetId> clips);

        /// <summary>骨格グループへ SkinnedMesh 候補を追記する(メッシュは C# composer が後から組むため別口)。</summary>
        void AddSkinnedMeshes(AssetId skeleton, IReadOnlyCollection<AssetId> meshes);

        /// <summary>AnimClip の既定 Skeleton(同一 FBX 由来)。未記録(索引導入前の import 等)は false。</summary>
        bool TryGetDefaultSkeleton(AssetId clip, out AssetId skeleton);

        /// <summary>Skeleton に結合された SkinnedMesh 候補(プレビューメッシュの初期候補)。</summary>
        IReadOnlyList<AssetId> GetSkinnedMeshCandidates(AssetId skeleton);

        /// <summary>
        /// プロジェクト全体で SkinnedMesh 候補を持つ骨格グループが**ちょうど 1 つ**のとき、その先頭
        /// メッシュを返す。アニメ専用 FBX(骨+カーブのみ)のクリップは自グループにメッシュが無い —
        /// 曖昧でない場合に限りプレビューの見た目メッシュとして借りる(joint 結合は pathHash なので
        /// 同一骨格ヒエラルキーなら別 FBX 由来でも一致する)。複数グループある場合は false(誤マッチ防止。
        /// 将来: 明示選択 UI)。
        /// </summary>
        bool TryGetSoleSkinnedMeshCandidate(out AssetId mesh);
    }

    /// <summary>ソース 1 本ぶんの記録(JSON 行。AssetId は Guid 文字列で永続化)。</summary>
    public sealed class ImportGroupRecord
    {
        [JsonPropertyName("source")] public string Source { get; set; } = string.Empty;
        [JsonPropertyName("skeleton")] public string Skeleton { get; set; } = string.Empty;
        [JsonPropertyName("clips")] public List<string> Clips { get; set; } = new();
        [JsonPropertyName("skinnedMeshes")] public List<string> SkinnedMeshes { get; set; } = new();
    }

    public sealed class ImportGroupIndex : IImportGroupIndex
    {
        private readonly string _filePath;

        // ソースパス(正規化)→ 記録。逆引きは都度再構築(件数はソース数オーダーで小さい)。
        private readonly Dictionary<string, ImportGroupRecord> _bySource = new(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<AssetId, AssetId> _skeletonByClip = new();
        private readonly Dictionary<AssetId, List<AssetId>> _meshesBySkeleton = new();

        public ImportGroupIndex(string filePath)
        {
            _filePath = filePath;
            Load();
        }

        public void RecordGroup(string sourcePath, AssetId skeleton, IReadOnlyCollection<AssetId> clips)
        {
            if (string.IsNullOrEmpty(sourcePath) || !skeleton.IsValid)
            {
                return;
            }
            string key = PathHelper.Normalize(sourcePath);
            // 再インポートは上書き(SkinnedMesh 候補は骨格が同一なら引き継ぐ=compose 追記が別口のため)。
            _bySource.TryGetValue(key, out ImportGroupRecord? previous);
            var record = new ImportGroupRecord { Source = key, Skeleton = skeleton.ToString() };
            foreach (AssetId clip in clips)
            {
                if (clip.IsValid)
                {
                    record.Clips.Add(clip.ToString());
                }
            }
            if (previous != null && previous.Skeleton == record.Skeleton)
            {
                record.SkinnedMeshes.AddRange(previous.SkinnedMeshes);
            }
            _bySource[key] = record;
            Rebuild();
            Save();
        }

        public void AddSkinnedMeshes(AssetId skeleton, IReadOnlyCollection<AssetId> meshes)
        {
            if (!skeleton.IsValid || meshes.Count == 0)
            {
                return;
            }
            string skeletonText = skeleton.ToString();
            bool changed = false;
            foreach (ImportGroupRecord record in _bySource.Values)
            {
                if (record.Skeleton != skeletonText)
                {
                    continue;
                }
                foreach (AssetId mesh in meshes)
                {
                    string text = mesh.ToString();
                    if (mesh.IsValid && !record.SkinnedMeshes.Contains(text))
                    {
                        record.SkinnedMeshes.Add(text);
                        changed = true;
                    }
                }
            }
            if (changed)
            {
                Rebuild();
                Save();
            }
        }

        public bool TryGetDefaultSkeleton(AssetId clip, out AssetId skeleton) =>
            _skeletonByClip.TryGetValue(clip, out skeleton);

        public IReadOnlyList<AssetId> GetSkinnedMeshCandidates(AssetId skeleton) =>
            _meshesBySkeleton.TryGetValue(skeleton, out List<AssetId>? meshes)
                ? meshes
                : Array.Empty<AssetId>();

        public bool TryGetSoleSkinnedMeshCandidate(out AssetId mesh)
        {
            mesh = default;
            foreach (List<AssetId> meshes in _meshesBySkeleton.Values)
            {
                if (meshes.Count == 0)
                {
                    continue;
                }
                if (mesh.IsValid)
                {
                    mesh = default;
                    return false; // 候補持ちグループが複数 = 曖昧(誤マッチ防止)
                }
                mesh = meshes[0];
            }
            return mesh.IsValid;
        }

        private void Rebuild()
        {
            _skeletonByClip.Clear();
            _meshesBySkeleton.Clear();
            foreach (ImportGroupRecord record in _bySource.Values)
            {
                if (!AssetId.TryParse(record.Skeleton, out AssetId skeleton) || !skeleton.IsValid)
                {
                    continue;
                }
                foreach (string clipText in record.Clips)
                {
                    if (AssetId.TryParse(clipText, out AssetId clip) && clip.IsValid)
                    {
                        _skeletonByClip[clip] = skeleton;
                    }
                }
                if (record.SkinnedMeshes.Count > 0)
                {
                    List<AssetId> meshes = _meshesBySkeleton.TryGetValue(skeleton, out List<AssetId>? existing)
                        ? existing
                        : _meshesBySkeleton[skeleton] = new List<AssetId>();
                    foreach (string meshText in record.SkinnedMeshes)
                    {
                        if (AssetId.TryParse(meshText, out AssetId mesh) && mesh.IsValid && !meshes.Contains(mesh))
                        {
                            meshes.Add(mesh);
                        }
                    }
                }
            }
        }

        private void Load()
        {
            try
            {
                if (File.Exists(_filePath)
                    && JsonSerializer.Deserialize<List<ImportGroupRecord>>(File.ReadAllText(_filePath)) is { } records)
                {
                    foreach (ImportGroupRecord record in records)
                    {
                        if (!string.IsNullOrEmpty(record.Source))
                        {
                            _bySource[record.Source] = record;
                        }
                    }
                    Rebuild();
                }
            }
            catch (Exception ex) when (ex is JsonException or IOException)
            {
                // 索引は再インポートで再生できる補助情報。壊れていたら空で開始する。
            }
        }

        private void Save()
        {
            try
            {
                Directory.CreateDirectory(Path.GetDirectoryName(_filePath)!);
                var records = new List<ImportGroupRecord>(_bySource.Values);
                records.Sort((a, b) => string.Compare(a.Source, b.Source, StringComparison.OrdinalIgnoreCase));
                File.WriteAllText(_filePath,
                    JsonSerializer.Serialize(records, new JsonSerializerOptions { WriteIndented = true }));
            }
            catch (IOException)
            {
                // best-effort(次回保存で回復)。
            }
        }
    }
}
