using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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
        /// マージ済みツリーを cook する。中間 JSON → <c>Zen-PrefabCookHost.dll</c>(タグ付きバイナリ)→
        /// ZPRB 封筒で <see cref="AssetCookContext.OutputPath"/> へ書く。封筒の AssetId/AssetTypeId はソースのもの。
        /// <paramref name="level"/> = null なら Prefab(<c>PrefabProduct</c>)、非 null ならレベル(<c>LevelProduct</c> =
        /// エンティティ列 + レベル設定。Docs/Design/GameFramework.md §3。読み手は ResLevel)。
        /// </summary>
        public static AssetCookResult CookMerged(
            PrefabMergeResult merged, AssetFileHeader source, AssetCookContext context, TypeRegistry registry, string kindLabel,
            LevelSettings? level = null)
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

                // native cook が吐いたタグ付きバイナリを ZPRB で包む(ロード時の version
                // 照合=fail-loud。他の product と同じ保証)。封筒の SchemaVersion も layout ハッシュへ統一。
                byte[] entities = File.ReadAllBytes(binaryPath);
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
                header.Imports.AddRange(dependencies.Select(d => new AssetImport(d, AssetRefKind.Hard)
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
    /// レベルを cook する: レベル直下のエンティティ + 配置済み Prefab(ネスト/上書き解決済み)→ タグ付きバイナリ。
    /// 産物はレベル専用の <c>LevelProduct</c>(エンティティ列 + レベル設定。Docs/Design/GameFramework.md §3)。スタンドアロン起動
    /// (<c>Zen-Entry --level=&lt;identity&gt;</c>)が <c>ResLevel</c> として読み、<c>SpawnLevel</c> で実体化する。
    /// エディタ接続時のレベルは SceneSync がエンティティ単位に流すので、この cook を通らない
    /// (= <see cref="AssetTypeDescriptor.RuntimeUsesCookedOutput"/> は false のまま。<c>zen cook --runtime</c> で明示的に焼く)。
    /// </summary>
    public sealed class LevelCooker : AssetCooker<LevelAsset>
    {
        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;

        public LevelCooker(IAssetTypeRegistry types, IPrefabSource source, EntityFactory entities)
            : base(types)
        {
            _source = source;
            _entities = entities;
        }

        // 産物の形(LevelProduct の layout)も鍵に入れる(形が変われば旧 cooked を使わない)。
        public override string CacheStamp =>
            $"{EngineTools.ToolSourceStamp("Zen-PrefabCookHost.dll")}/level{ZenEditor.Generated.Cpp.LevelProductWriter.ProductVersion:X8}";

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
            return EntityAssetCookCore.CookMerged(
                merged, source, context, _entities.Registry, "Level", LevelSettingsExtension.Read(asset));
        }
    }
}
