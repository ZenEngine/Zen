using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Numerics;
using System.Text.Json.Nodes;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>
    /// EntityAsset(Prefab / Level)の cook の共通部: マージ済みツリー → 中間 JSON → ネイティブ cook host →
    /// ZPRB(PrefabProduct)封筒。Prefab と Level は「マージの起点」だけが違い、ここから先は同一。
    /// </summary>
    public static class EntityAssetCookCore
    {
        /// <summary>
        /// 配置/ネストしている Prefab(推移的)を SourceDependency として記録する。**中身が cooked へ
        /// 焼き込まれる**ため、内側の編集はマニフェスト照合で再 cook になる(AssetSystemV2 §6 自動記録)。
        /// </summary>
        public static void RecordNestedPrefabSources(IPrefabSource source, AssetId rootId, AssetCookContext context)
        {
            var visited = new HashSet<AssetId>();
            void Walk(AssetId id)
            {
                if (!visited.Add(id) || source.Load(id) is not { } prefab)
                {
                    return; // 循環はここでも止める(cook 本体でもエラーになる)
                }
                RecordInstances(PrefabLevelExtension.Read(prefab).Instances);
            }
            void RecordInstances(IEnumerable<PrefabInstanceRecord> instances)
            {
                foreach (PrefabInstanceRecord nested in instances)
                {
                    _ = context.OpenDependencySource(nested.Prefab); // 解決+ハッシュ記録(未解決は cook 側が検出)
                    Walk(nested.Prefab);
                }
            }
            Walk(rootId);
        }

        /// <summary>レベル直下に配置された Prefab インスタンス群(とそのネスト)を SourceDependency として記録する。</summary>
        public static void RecordPlacedPrefabSources(
            IPrefabSource source, IEnumerable<PrefabInstanceRecord> placed, AssetCookContext context)
        {
            var visited = new HashSet<AssetId>();
            void Walk(AssetId id)
            {
                if (!visited.Add(id) || source.Load(id) is not { } prefab)
                {
                    return;
                }
                foreach (PrefabInstanceRecord nested in PrefabLevelExtension.Read(prefab).Instances)
                {
                    _ = context.OpenDependencySource(nested.Prefab);
                    Walk(nested.Prefab);
                }
            }
            foreach (PrefabInstanceRecord instance in placed)
            {
                _ = context.OpenDependencySource(instance.Prefab);
                Walk(instance.Prefab);
            }
        }

        /// <summary>
        /// マージ済みツリーを cook する。中間 JSON → <c>Zen-PrefabCookHost.dll</c>(cooked エンティティ列 'ZPFB'。値は ZTFS v2)→
        /// ZPRB 封筒で <see cref="AssetCookContext.OutputPath"/> へ書く。封筒の AssetId/AssetTypeId はソースのもの。
        /// <paramref name="level"/> = null なら Prefab(<c>PrefabProduct</c>)、非 null ならレベル(<c>LevelProduct</c> =
        /// エンティティ列 + レベル設定。Docs/Design/GameFramework.md §3。読み手は ResLevel)。
        /// </summary>
        public static AssetCookResult CookMerged(
            PrefabMergeResult merged, AssetFileHeader source, AssetCookContext context, TypeRegistry registry, string kindLabel,
            LevelSettings? level = null, LevelPartitionInput? partition = null)
        {
            if (!NativePrefabCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (merged.Errors.Count > 0)
            {
                return AssetCookResult.Fail(merged.Errors.ToArray()); // 循環参照など
            }
            if (merged.Roots.Count == 0)
            {
                return AssetCookResult.Fail($"{kindLabel} にエンティティがありません。");
            }

            IReadOnlyDictionary<AssetId, AssetRefUsage> referenceUsages = PrefabJsonWriter.CollectAssetReferenceUsages(merged.Roots, registry);
            IReadOnlyList<AssetId> dependencies = referenceUsages.Keys.ToList();
            // スクリプトコンポーネントも cooked に入る(アンカー + ZTFS v2 blob)。参照アセットは CollectAssetReferences が
            // スクリプトのフィールドも歩くので dependencies/Imports に含まれる(現状は種別に関わらず Hard)。
            string json = PrefabJsonWriter.Write(merged.Roots, dependencies, registry);
            // レベル設定の参照(既定の Experience)は Play 開始時に必ず要る = Hard の依存(閉包に入る)。エンティティの参照ではないので
            // 中間 JSON には載せず、Imports と cook の依存にだけ足す。
            if (level is { ReferencedExperience.IsValid: true } && !dependencies.Contains(level.ReferencedExperience))
            {
                dependencies = dependencies.Append(level.ReferencedExperience).ToList();
            }
            string[] warnings = Array.Empty<string>();

            string tempDirectory = Path.Combine(Path.GetTempPath(), "ZenPrefabCook", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(tempDirectory);
            string jsonPath = Path.Combine(tempDirectory, "prefab.json");
            string binaryPath = Path.Combine(tempDirectory, "prefab.bin");
            try
            {
                File.WriteAllText(jsonPath, json);

                int code = NativePrefabCook.ZenCookPrefab(jsonPath, binaryPath);
                if (code != 0)
                {
                    // 診断用に中間 JSON を産物の隣へ残す(temp は finally で消える)。
                    string diagnosticPath = context.OutputPath + ".cook.json";
                    try { File.Copy(jsonPath, diagnosticPath, overwrite: true); } catch (IOException) { }
                    string detail = NativePrefabCook.LastError(); // どの型か等(native が最初の原因を残す)
                    return AssetCookResult.Fail(
                        $"ZenCookPrefab failed ({DescribeCode(code)}{(detail.Length > 0 ? ": " + detail : "")}). Intermediate JSON: {diagnosticPath}");
                }

                // native cook が吐いたエンティティ列('ZPFB')を ZPRB で包む(ロード時の version
                // 照合=fail-loud。他の product と同じ保証)。封筒の SchemaVersion も layout ハッシュへ統一。
                byte[] entities = File.ReadAllBytes(binaryPath);
                byte[] manifest = Array.Empty<byte>();
                HashSet<AssetId> streamedOnly = new(); // セルだけが使う資産(ImportMap で Streaming = 自動では読まない)
                if (level != null && partition is { Settings.Enabled: true })
                {
                    // World Partition(Docs/Design/WorldPartition.md §14.2): 常時常駐の列とセルの目録へ分ける(判定はネイティブで 1 回)。
                    AssetCookResult? failed = PartitionLevel(binaryPath, tempDirectory, dependencies, merged.Roots, registry, partition, context,
                        out entities, out manifest, out string[] partitionWarnings, out streamedOnly);
                    if (failed != null)
                    {
                        return failed;
                    }
                    warnings = partitionWarnings;
                }
                byte[] payload;
                uint schemaVersion;
                if (level != null)
                {
                    var product = new ZenEditor.Generated.Cpp.LevelProductWriter
                    {
                        DefaultExperience = level.ReferencedExperience,
                        DefaultExperienceChoice = (byte)level.Experience,
                    };
                    product.Entities.AddRange(entities);
                    product.Partition.AddRange(manifest);
                    payload = product.Build();
                    schemaVersion = ZenEditor.Generated.Cpp.LevelProductWriter.ProductVersion;
                }
                else
                {
                    var product = new ZenEditor.Generated.Cpp.PrefabProductWriter();
                    product.Entities.AddRange(entities);
                    payload = product.Build();
                    schemaVersion = ZenEditor.Generated.Cpp.PrefabProductWriter.ProductVersion;
                }
                var header = new AssetFileHeader
                {
                    AssetId = source.AssetId,
                    AssetTypeId = source.AssetTypeId,
                    SchemaVersion = schemaVersion,
                    IsProduct = true,
                };
                // ★ 参照アセットをコンテナの ImportMap へ宣言する(cooked=Hard)。ランタイムの汎用ローダが
                //   これを見て被参照アセットを自動ロードし、ホットリロードの逆引き(DetachDependents)も効く。
                //   参照の使われ方(ZNPROPERTY(FullMipResidency) 等)も行へ書く = ランタイムは依存解決の時点で要求を出す。
                header.Imports.AddRange(dependencies.Select(d => new AssetImport(d, streamedOnly.Contains(d) ? AssetRefKind.Streaming : AssetRefKind.Hard)
                {
                    Usage = referenceUsages.TryGetValue(d, out AssetRefUsage usage) ? usage : AssetRefUsage.None,
                }));

                string? directory = Path.GetDirectoryName(context.OutputPath);
                if (!string.IsNullOrEmpty(directory))
                {
                    Directory.CreateDirectory(directory);
                }
                File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));

                // cook-on-resolve はこれを辿って依存の RegisterAssetPath も送る(ランタイムの Guid 解決に必要)。
                return AssetCookResult.Ok(dependencies, warnings);
            }
            catch (IOException ex)
            {
                return AssetCookResult.Fail($"{kindLabel} cook I/O failed: {ex.Message}");
            }
            finally
            {
                try
                {
                    Directory.Delete(tempDirectory, recursive: true);
                }
                catch (IOException)
                {
                    // 一時ファイルの後始末失敗は cook の成否に影響させない。
                }
            }
        }

        /// <summary>
        /// 格子の既定(レベルの cellSize S から): 細かい格子 = S・ロード距離 2S / 粗い格子 = 4S・ロード距離 6S。
        /// 試験の初期値で、予算から決めた値ではない(Docs/Design/WorldPartition.md §14.1)。
        /// </summary>
        private static JsonArray DefaultGrids(WorldPartitionLevelSettings settings)
        {
            double s = Math.Max(settings.CellSize, 1.0);
            return new JsonArray(
                new JsonObject { ["name"] = "Main", ["cellSize"] = s, ["loadingRange"] = 2 * s, ["block"] = true },
                new JsonObject { ["name"] = "Large", ["cellSize"] = 4 * s, ["loadingRange"] = 6 * s, ["block"] = false });
        }

        private static AssetCookResult? PartitionLevel(string cookedPath, string tempDirectory, IReadOnlyList<AssetId> dependencies,
            IReadOnlyList<Entity> roots, TypeRegistry registry, LevelPartitionInput partition, AssetCookContext context,
            out byte[] entities, out byte[] manifest, out string[] warnings, out HashSet<AssetId> streamedOnly)
        {
            entities = Array.Empty<byte>();
            manifest = Array.Empty<byte>();
            warnings = Array.Empty<string>();
            streamedOnly = new HashSet<AssetId>();
            // まとまり(ルート)ごとの参照資産(子孫・スクリプトの値を含む。PrefabJsonWriter と同じ集め方)。
            // ルートの id = cooked の local id(PrefabJsonWriter と同じ「親 → 子の通し番号」。1 から)。
            var rootAssets = new JsonArray();
            ulong nextLocalId = 1;
            static ulong SubtreeSize(Entity entity)
            {
                ulong size = 1;
                foreach (Entity child in entity.Children)
                {
                    size += SubtreeSize(child);
                }
                return size;
            }
            // 依存の閉包(マテリアル → テクスチャ …)を cook で平らにする = 実行時はセルの準備で 1 回にまとめて要求できる
            // (読んでから次の依存を知る、の往復を無くす。WorldPartition.md §15.5)。閉包はソース資産の ImportMap(Hard)を辿る。
            // これは「まとめて要求する一覧」で、取りこぼしても実行時の依存の展開(fan-out)が正しさを保つ。
            var closureCache = new Dictionary<AssetId, List<AssetId>>();
            List<AssetId> ClosureOf(AssetId id)
            {
                if (closureCache.TryGetValue(id, out List<AssetId>? cached))
                {
                    return cached;
                }
                var result = new List<AssetId>();
                closureCache[id] = result; // 循環の保険(途中の結果を返す)
                string? path = context.DependencyPathResolver?.Invoke(id);
                if (!string.IsNullOrEmpty(path) && AssetFile.TryReadHeader(path, out AssetFileHeader header))
                {
                    foreach (AssetImport import in header.Imports)
                    {
                        if (import.Kind != AssetRefKind.Hard || !import.Id.IsValid || result.Contains(import.Id))
                        {
                            continue;
                        }
                        result.Add(import.Id);
                        foreach (AssetId nested in ClosureOf(import.Id))
                        {
                            if (!result.Contains(nested))
                            {
                                result.Add(nested);
                            }
                        }
                    }
                }
                return result;
            }
            foreach (Entity root in roots)
            {
                var assets = new JsonArray();
                var seen = new HashSet<AssetId>();
                foreach (AssetId direct in PrefabJsonWriter.CollectAssetReferenceUsages(new[] { root }, registry).Keys)
                {
                    foreach (AssetId id in ClosureOf(direct).Prepend(direct))
                    {
                        if (seen.Add(id))
                        {
                            assets.Add(new JsonObject { ["low"] = id.Low, ["high"] = id.High });
                        }
                    }
                }
                rootAssets.Add(new JsonObject { ["id"] = nextLocalId, ["assets"] = assets });
                nextLocalId += SubtreeSize(root);
            }
            var meshBounds = new JsonArray();
            foreach (AssetId dependency in dependencies)
            {
                if (partition.BoundsOf(dependency, context) is not { } bounds)
                {
                    continue; // メッシュでない / 要約が無い(cook は位置の点で数える)
                }
                meshBounds.Add(new JsonObject
                {
                    ["low"] = dependency.Low,
                    ["high"] = dependency.High,
                    ["min"] = new JsonArray(bounds.Min.X, bounds.Min.Y, bounds.Min.Z),
                    ["max"] = new JsonArray(bounds.Max.X, bounds.Max.Y, bounds.Max.Z),
                });
            }
            var settingsJson = new JsonObject
            {
                ["originX"] = partition.Settings.OriginX,
                ["originZ"] = partition.Settings.OriginZ,
                ["staticGeometry"] = true,
                ["grids"] = DefaultGrids(partition.Settings),
                ["meshBounds"] = meshBounds,
                ["rootAssets"] = rootAssets,
            };
            string settingsPath = Path.Combine(tempDirectory, "partition.json");
            string entitiesPath = Path.Combine(tempDirectory, "always.bin");
            string manifestPath = Path.Combine(tempDirectory, "partition.bin");
            string reportPath = Path.Combine(tempDirectory, "partition-report.json");
            File.WriteAllText(settingsPath, settingsJson.ToJsonString());
            int code = NativePrefabCook.ZenPartitionLevel(cookedPath, settingsPath, entitiesPath, manifestPath, reportPath);
            // レポートは cook の産物の隣に残す(常時常駐にした理由を全件見られる)。
            if (File.Exists(reportPath))
            {
                try { File.Copy(reportPath, context.OutputPath + ".partition.json", overwrite: true); } catch (IOException) { }
            }
            if (code != 0)
            {
                string detail = File.Exists(reportPath) ? File.ReadAllText(reportPath) : string.Empty;
                return AssetCookResult.Fail($"ZenPartitionLevel failed (code {code}). {detail}");
            }
            entities = File.ReadAllBytes(entitiesPath);
            manifest = File.ReadAllBytes(manifestPath);
            if (JsonNode.Parse(File.ReadAllText(reportPath)) is JsonObject report)
            {
                // 常時常駐の個体が使う資産は Hard のまま。残り(セルだけが使う資産)は Streaming。
                var hard = new HashSet<AssetId>();
                if (report["alwaysLoadedDependencies"] is JsonArray always)
                {
                    foreach (JsonNode? node in always)
                    {
                        if (node is JsonObject g)
                        {
                            hard.Add(new AssetId((ulong)g["low"]!, (ulong)g["high"]!));
                        }
                    }
                }
                foreach (AssetId id in dependencies)
                {
                    if (!hard.Contains(id))
                    {
                        streamedOnly.Add(id);
                    }
                }
                int alwaysLoaded = report["alwaysLoaded"] is JsonArray list ? list.Count : 0;
                warnings = new[]
                {
                    $"World Partition: cells {report["cells"]}, static instances {report["staticInstances"]}, entity chunk roots {report["entityChunkRoots"]}, " +
                    $"always loaded {alwaysLoaded} (reasons: {Path.GetFileName(context.OutputPath)}.partition.json)",
                };
            }
            return null;
        }

        private static string DescribeCode(int code) => code switch
        {
            1 => "invalid arguments",
            2 => "could not read the intermediate JSON",
            3 => "invalid JSON or unknown component type",
            4 => "could not write the cooked payload",
            _ => $"code {code}",
        };
    }

    /// <summary>
    /// レベルを cook する: レベル直下のエンティティ + 配置済み Prefab(ネスト/上書き解決済み)→ cooked エンティティ列('ZPFB')。
    /// 産物はレベル専用の <c>LevelProduct</c>(エンティティ列 + レベル設定。Docs/Design/GameFramework.md §3)。スタンドアロン起動
    /// (<c>Zen-Entry --level=&lt;identity&gt;</c>)が <c>ResLevel</c> として読み、<c>SpawnLevel</c> で実体化する。
    /// エディタ接続時のレベルは SceneSync がエンティティ単位に流すので、この cook を通らない
    /// (= <see cref="AssetTypeDescriptor.RuntimeUsesCookedOutput"/> は false のまま。<c>zen cook --runtime</c> で明示的に焼く)。
    /// </summary>
    public sealed class LevelCooker : AssetCooker<LevelAsset>
    {
        private readonly IPrefabSource _source;
        private readonly IAssetTypeRegistry _types;
        private readonly EntityFactory _entities;

        public LevelCooker(IAssetTypeRegistry types, IPrefabSource source, EntityFactory entities)
            : base(types)
        {
            _types = types;
            _source = source;
            _entities = entities;
        }

        // 産物の形(LevelProduct の layout)も鍵に入れる(形が変われば旧 cooked を使わない)。
        public override string CacheStamp =>
            $"{EngineTools.ToolSourceStamp("Zen-PrefabCookHost.dll")}/level{ZenEditor.Generated.Cpp.LevelProductWriter.ProductVersion:X8}/zpfb{PrefabJsonWriter.CookedEntitiesVersion}";

        public override AssetCookResult Cook(LevelAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }
            IReadOnlyList<PrefabInstanceRecord> placed = PrefabLevelExtension.Read(asset).Instances;
            EntityAssetCookCore.RecordPlacedPrefabSources(_source, placed, context);
            ulong next = 0;
            PrefabMergeResult merged = new PrefabMerger(_source, _entities).MaterializeLevel(
                asset,
                () => new EntityId(++next),
                () => new ComponentId(++next));
            var partition = new LevelPartitionInput(WorldPartitionLevelSettings.Read(asset), new AssetSerializer(_types));
            return EntityAssetCookCore.CookMerged(
                merged, source, context, _entities.Registry, "Level", LevelSettingsExtension.Read(asset), partition);
        }
    }

    /// <summary>
    /// レベルの分割の入力(設定 + メッシュの bounds の引き方)。bounds はメッシュの要約から読み、読んだメッシュは
    /// cook の依存として記録する(bounds が変われば所属が変わる = 再 cook が要る)。
    /// </summary>
    public sealed class LevelPartitionInput
    {
        private static readonly AssetTypeId s_staticMesh = AssetTypeId.Hash("Zen.StaticMesh");
        private readonly AssetSerializer _serializer;

        public LevelPartitionInput(WorldPartitionLevelSettings settings, AssetSerializer serializer)
        {
            Settings = settings;
            _serializer = serializer;
        }

        public WorldPartitionLevelSettings Settings { get; }

        public (Vector3 Min, Vector3 Max)? BoundsOf(AssetId id, AssetCookContext context)
        {
            // 型はヘッダだけで見る(メッシュ以外は開かない = 依存にも記録しない)。
            string? path = context.DependencyPathResolver?.Invoke(id);
            if (string.IsNullOrEmpty(path) || !AssetFile.TryReadHeader(path, out AssetFileHeader header) || header.AssetTypeId != s_staticMesh)
            {
                return null;
            }
            string? opened = context.OpenDependencySource(id);
            if (opened == null || _serializer.Read(opened) is not IAssetLocalBounds bounds
                || !bounds.TryGetLocalBounds(out Vector3 min, out Vector3 max))
            {
                return null;
            }
            return (min, max);
        }
    }
}
