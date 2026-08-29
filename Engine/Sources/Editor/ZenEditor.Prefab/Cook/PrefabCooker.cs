using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>
    /// Prefab を cook する: **ネストと上書きを解決したフラットなエンティティ列** → タグ付きバイナリ。
    ///
    /// <para>
    /// 解決(マージ)は C# 側(<see cref="PrefabMerger"/>)、**形式の変換はネイティブ**
    /// (<c>Zen-PrefabCookHost.dll</c>)。cooked の意味論の真実は C++ の TypeInfo ただ 1 つなので、
    /// C# でタグ付き形式を書かない(書くと二つ目の真実になる)。UI レイアウトと同じ規則。
    /// </para>
    ///
    /// <para>参照関係の扱いが要点:</para>
    /// <list type="bullet">
    /// <item><b>Imports / Dependencies</b>(mesh/material 等): cooked は **Guid を焼く**だけ。ヘッダの Imports に
    /// 宣言すると、ランタイムの汎用ローダが被参照アセットを自動ロードし、ホットリロードの逆引き
    /// (<c>DetachDependents</c>)も効く。cook-on-resolve は <see cref="AssetCookResult.Dependencies"/> を辿って
    /// 依存の <c>RegisterAssetPath</c> を**先に**送る</item>
    /// <item><b>焼き込み(ネストした Prefab)</b>: cooked は**中身を焼き込む**。cook 中に
    /// <see cref="AssetCookContext.OpenDependencySource"/> で自動記録され(手動申告なし)、
    /// 内側の編集はマニフェストの依存ハッシュ照合で再 cook を誘発する</item>
    /// </list>
    /// </summary>
    public sealed class PrefabCooker : AssetCooker<PrefabAsset>
    {
        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;

        public PrefabCooker(
            IAssetTypeRegistry types,
            IPrefabSource source,
            EntityFactory entities)
            : base(types)
        {
            _source = source;
            _entities = entities;
        }

        // 変換はネイティブ側 → DLL のリンク閉包のソース内容ハッシュが cook キャッシュの無効化キーになる
        // (コンポーネントにプロパティを足すと全 Prefab が自動で再 cook される)。
        public override string CacheStamp => EngineTools.ToolSourceStamp("Zen-PrefabCookHost.dll");

        /// <summary>
        /// ネストしている Prefab(推移的)を SourceDependency として記録する。**中身が cooked へ
        /// 焼き込まれる**ため、内側の編集はマニフェスト照合で再 cook になる(AssetSystemV2 §6 自動記録)。
        /// マージ(PrefabMerger)は IPrefabSource 経由で読むので、記録はこの走査が担う。
        /// </summary>
        private void RecordNestedPrefabSources(AssetId rootId, AssetCookContext context)
        {
            var visited = new HashSet<AssetId>();

            void Walk(AssetId id)
            {
                if (!visited.Add(id) || _source.Load(id) is not { } prefab)
                {
                    return; // 循環はここでも止める(cook 本体でもエラーになる)
                }
                foreach (PrefabInstanceRecord nested in PrefabLevelExtension.Read(prefab).Instances)
                {
                    _ = context.OpenDependencySource(nested.Prefab); // 解決+ハッシュ記録(未解決は cook 側が検出)
                    Walk(nested.Prefab);
                }
            }

            Walk(rootId);
        }

        public override AssetCookResult Cook(PrefabAsset asset, AssetCookContext context)
        {
            if (!NativePrefabCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            // 自分自身を 1 インスタンスとして実体化する = ネストも内部の上書きも解決済みのツリーになる。
            _source.Invalidate(source.AssetId);
            RecordNestedPrefabSources(source.AssetId, context); // 焼き込みソースの自動記録(マニフェスト行き)
            ulong next = 0;
            PrefabMergeResult merged = new PrefabMerger(_source, _entities).Materialize(
                new PrefabInstanceRecord
                {
                    InstanceId = 1,
                    PrefabLow = source.AssetId.Low,
                    PrefabHigh = source.AssetId.High,
                },
                () => new EntityId(++next),
                () => new ComponentId(++next));

            if (merged.Errors.Count > 0)
            {
                return AssetCookResult.Fail(merged.Errors.ToArray()); // 循環参照など
            }
            if (merged.Roots.Count == 0)
            {
                return AssetCookResult.Fail("Prefab にエンティティがありません。");
            }

            IReadOnlyList<AssetId> dependencies =
                PrefabJsonWriter.CollectAssetReferences(merged.Roots, _entities.Registry);
            string json = PrefabJsonWriter.Write(merged.Roots, dependencies, _entities.Registry);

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
                    return AssetCookResult.Fail($"ZenCookPrefab failed ({DescribeCode(code)}).");
                }

                // native cook が吐いたタグ付きバイナリを ZPRB(PrefabProduct)で包む(ロード時の version
                // 照合=fail-loud。他の product と同じ保証)。封筒の SchemaVersion も layout ハッシュへ統一。
                var product = new ZenEditor.Generated.Cpp.PrefabProductWriter();
                product.Entities.AddRange(File.ReadAllBytes(binaryPath));
                byte[] payload = product.Build();
                var header = new AssetFileHeader
                {
                    AssetId = source.AssetId,
                    AssetTypeId = source.AssetTypeId,
                    SchemaVersion = ZenEditor.Generated.Cpp.PrefabProductWriter.ProductVersion,
                    IsProduct = true,
                };
                // ★ 参照アセットをコンテナの ImportMap へ宣言する(cooked=Hard)。ランタイムの汎用ローダが
                //   これを見て被参照アセットを自動ロードし、ホットリロードの逆引き(DetachDependents)も効く。
                header.Imports.AddRange(dependencies.Select(d => new AssetImport(d, AssetRefKind.Hard)));

                string? directory = Path.GetDirectoryName(context.OutputPath);
                if (!string.IsNullOrEmpty(directory))
                {
                    Directory.CreateDirectory(directory);
                }
                File.WriteAllBytes(context.OutputPath, AssetFile.ToBytes(header, payload));

                // cook-on-resolve はこれを辿って依存の RegisterAssetPath も送る(ランタイムの Guid 解決に必要)。
                return AssetCookResult.Ok(dependencies);
            }
            catch (IOException ex)
            {
                return AssetCookResult.Fail($"Prefab cook I/O failed: {ex.Message}");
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
}
