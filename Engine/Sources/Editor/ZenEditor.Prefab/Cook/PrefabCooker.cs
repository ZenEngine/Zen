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
    /// <item><b>BakedSources</b>(ネストした Prefab): cooked は**中身を焼き込む**。内側を編集しても自分の
    /// ソースは不変なので、宣言しないと cook キャッシュが静かに stale になる</item>
    /// </list>
    /// </summary>
    public sealed class PrefabCooker : AssetCooker<PrefabAsset>
    {
        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;

        public PrefabCooker(
            IAssetTypeRegistry types,
            IPrefabSource source,
            EntityFactory entities,
            IAssetRegistry registry,
            IContentMount mount)
            : base(types)
        {
            _source = source;
            _entities = entities;
            _registry = registry;
            _mount = mount;
        }

        // 変換はネイティブ側 → DLL の内容ハッシュがそのまま cook キャッシュの無効化キーになる
        // (コンポーネントにプロパティを足して再ビルドすると、全 Prefab が自動で再 cook される)。
        public override string CacheStamp => EngineTools.ToolStamp("Zen-PrefabCookHost.dll");

        /// <summary>
        /// ネストしている Prefab のソースファイル(推移的)。**中身が cooked へ焼き込まれる**ので、
        /// これが変われば再 cook が要る(cook キーに内容ハッシュが混ざる)。
        /// </summary>
        public override IReadOnlyList<string> BakedSources(string assetFilePath)
        {
            if (!AssetFile.TryReadHeader(assetFilePath, out AssetFileHeader header))
            {
                return Array.Empty<string>();
            }

            var files = new List<string>();
            var visited = new HashSet<AssetId>();

            void Walk(AssetId id)
            {
                if (!visited.Add(id) || _source.Load(id) is not { } prefab)
                {
                    return; // 循環はここでも止める(cook 本体でもエラーになる)
                }
                foreach (PrefabInstanceRecord nested in PrefabLevelExtension.Read(prefab).Instances)
                {
                    if (TryResolvePath(nested.Prefab, out string path))
                    {
                        files.Add(path);
                    }
                    Walk(nested.Prefab);
                }
            }

            Walk(header.AssetId);
            return files;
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

                byte[] payload = File.ReadAllBytes(binaryPath);
                var header = new AssetFileHeader
                {
                    AssetId = source.AssetId,
                    AssetTypeId = source.AssetTypeId,
                    SchemaVersion = (uint)asset.Version,
                };
                // ★ 参照アセットをコンテナの Imports へ宣言する。ランタイムの汎用ローダがこれを見て
                //   被参照アセットを自動ロードし、ホットリロードの逆引き(DetachDependents)も効く。
                header.Imports.AddRange(dependencies);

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

        private bool TryResolvePath(AssetId id, out string path)
        {
            path = string.Empty;
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string real)
                || string.IsNullOrEmpty(real))
            {
                return false;
            }
            path = Path.GetFullPath(real);
            return true;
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
