using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;

namespace ZenEditor.App
{
    /// <summary>
    /// アセット参照 Guid → **ランタイムが読める**実ファイル絶対パスの解決(SceneSync の <c>RegisterAssetPath</c> 送出用)。
    /// 索引(IAssetRegistry)で仮想パスへ、マウント(IContentMount)で実パスへ(AssetManager のロード経路と同型)。
    ///
    /// ランタイムがソース .znasset を直接読めない型(<see cref="AssetTypeDescriptor.RuntimeUsesCookedOutput"/>、
    /// 例: material=グラフ payload / texture=TextureSource payload)は、その場で cooker を駆動して
    /// <c>Intermediate/Cooked/&lt;guid&gt;.znasset</c> を生成し(**cook-on-resolve**)、そのパスを返す。
    /// cooked が参照する他アセット(material→albedo テクスチャ等)は cooker の宣言
    /// (<see cref="AssetCookResult.Dependencies"/>)をそのまま報告し、SceneSync が依存の RegisterAssetPath も送る。
    /// 型の特判はしない(descriptor のデータ駆動)。
    ///
    /// dev 前提: エディタ組込みランタイムは同一マシン/同一 FS なので絶対パスをそのまま使える。
    /// </summary>
    internal sealed class AssetPathResolver : ISyncAssetPathResolver
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IAssetTypeRegistry _types;

        // cook-on-resolve のキャッシュ。ソースの書込時刻が変わらない限り再 cook しない
        // (依存宣言も cook 結果ごと保持するので、再接続時の再送でも cook をスキップできる)。
        private sealed record CookedEntry(string OutputPath, IReadOnlyList<AssetId> Dependencies, DateTime SourceWriteTimeUtc);
        private readonly Dictionary<AssetId, CookedEntry> _cooked = new();

        public AssetPathResolver(IAssetRegistry registry, IContentMount mount, IAssetTypeRegistry types)
        {
            _registry = registry;
            _mount = mount;
            _types = types;
        }

        public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
        {
            absolutePath = string.Empty;
            dependencies = Array.Empty<AssetId>();
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return false;
            }
            string sourcePath = Path.GetFullPath(realPath);

            // ランタイムがソースを読める型(メッシュ等)はそのまま登録する(従来経路)。
            if (!TryGetRuntimeCookedDescriptor(record.TypeId, out AssetTypeDescriptor? descriptor))
            {
                absolutePath = sourcePath;
                return true;
            }

            // cook-on-resolve: ソース不変ならキャッシュした cooked を返す。
            DateTime sourceWrite = File.GetLastWriteTimeUtc(sourcePath);
            if (_cooked.TryGetValue(id, out CookedEntry? cached)
                && cached.SourceWriteTimeUtc == sourceWrite && File.Exists(cached.OutputPath))
            {
                absolutePath = cached.OutputPath;
                dependencies = cached.Dependencies;
                return true;
            }

            string outDir = Path.Combine(EditorPaths.IntermediateDir, "Cooked");
            Directory.CreateDirectory(outDir);
            string outputPath = Path.GetFullPath(Path.Combine(outDir, id.ToString() + ".znasset"));
            var context = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = outputPath,
                Options = descriptor!.Cooker!.CreateDefaultOptions(),
            };
            AssetCookResult result = AssetCookDriver.Cook(descriptor.Cooker, context);
            if (!result.Success)
            {
                System.Diagnostics.Debug.WriteLine(
                    $"[AssetPathResolver] cook-on-resolve failed for {record.Path}: {string.Join("; ", result.Errors)}");
                return false; // 未解決扱い(RegisterAssetPath を送らない。dedupe に汚染されない)
            }

            _cooked[id] = new CookedEntry(outputPath, result.Dependencies, sourceWrite);
            absolutePath = outputPath;
            dependencies = result.Dependencies;
            return true;
        }

        // 「ランタイムは cook 出力を読む」型なら descriptor を返す(cooker 必須)。
        private bool TryGetRuntimeCookedDescriptor(uint typeId, out AssetTypeDescriptor? descriptor)
        {
            descriptor = null;
            if (!_types.TryGetTypeByWireId(typeId, out Type? clrType) || clrType == null
                || !_types.TryGetType(clrType, out AssetTypeDescriptor found)
                || !found.RuntimeUsesCookedOutput || found.Cooker == null)
            {
                return false;
            }
            descriptor = found;
            return true;
        }
    }
}
