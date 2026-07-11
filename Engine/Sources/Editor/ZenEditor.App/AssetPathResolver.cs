using System;
using System.Collections.Generic;
using System.IO;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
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
        private readonly ILogService _log;

        // cook-on-resolve のキャッシュ。キーは **ソース内容の SHA-256 + cooker スタンプ**
        // (タイムスタンプはコピー/チェックアウトで嘘をつくため使わない。スタンプはネイティブ cooker なら
        // ツールバイナリの内容ハッシュ=実装変更で全対象が自動再 cook)。ディスク側の正当性は cooked の隣の
        // サイドカー(.cookmeta = キー文字列)で検証する(外部 cooker でも機能する)。
        // RequiresCook(UI スレッド)と TryResolve(バックグラウンド解決チェーン)の両方から触るためロック保護。
        private sealed record CookedEntry(string OutputPath, IReadOnlyList<AssetId> Dependencies, string CookKey);
        private readonly Dictionary<AssetId, CookedEntry> _cooked = new();
        private readonly object _gate = new();

        private static string HashFileHex(string path)
        {
            using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            return Convert.ToHexString(System.Security.Cryptography.SHA256.HashData(stream));
        }

        public AssetPathResolver(IAssetRegistry registry, IContentMount mount, IAssetTypeRegistry types, ILogService log)
        {
            _registry = registry;
            _mount = mount;
            _types = types;
            _log = log;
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

            // cook-on-resolve: ソース内容と cooker 実装が不変ならキャッシュした cooked を返す。
            string cookKey = $"{HashFileHex(sourcePath)}-{descriptor!.Cooker!.CacheStamp}";
            lock (_gate)
            {
                if (_cooked.TryGetValue(id, out CookedEntry? cached)
                    && cached.CookKey == cookKey && File.Exists(cached.OutputPath))
                {
                    absolutePath = cached.OutputPath;
                    dependencies = cached.Dependencies;
                    return true;
                }
            }

            string outDir = Path.Combine(EditorPaths.IntermediateDir, "Cooked");
            Directory.CreateDirectory(outDir);
            string outputPath = Path.GetFullPath(Path.Combine(outDir, id.ToString() + ".znasset"));
            string metaPath = outputPath + ".cookmeta";

            // ディスクキャッシュ: サイドカーのキー(ソースハッシュ+cooker バージョン)が一致すれば再 cook しない
            // (エディタ再起動を跨いで有効。BC7/Slang の初回 cook は数十秒規模)。依存リストは cooked コンテナの
            // Imports 宣言から復元する。
            if (File.Exists(outputPath) && File.Exists(metaPath)
                && string.Equals(File.ReadAllText(metaPath).Trim(), cookKey, StringComparison.OrdinalIgnoreCase)
                && AssetFile.TryReadHeader(outputPath, out AssetFileHeader cookedHeader))
            {
                var cachedDeps = (IReadOnlyList<AssetId>)cookedHeader.Imports.ToArray();
                lock (_gate)
                {
                    _cooked[id] = new CookedEntry(outputPath, cachedDeps, cookKey);
                }
                absolutePath = outputPath;
                dependencies = cachedDeps;
                return true;
            }
            var context = new AssetCookContext
            {
                AssetFilePath = sourcePath,
                OutputPath = outputPath,
                Options = descriptor.Cooker.CreateDefaultOptions(),
            };
            // cook の進捗/警告は外部ツールの stdout/stderr を Output Log へ流す(Source="Cook")。
            _log.Log(LogLevel.Info, $"Cooking {record.Path}...", "Cook", "Editor");
            AssetCookResult result = AssetCookDriver.Cook(
                descriptor.Cooker, context, line => _log.Log(LogLevel.Info, line, "Cook", "Editor"));
            if (!result.Success)
            {
                _log.Log(LogLevel.Error,
                    $"cook-on-resolve failed for {record.Path}: {string.Join("; ", result.Errors)}", "Cook", "Editor");
                return false; // 未解決扱い(RegisterAssetPath を送らない。dedupe に汚染されない)
            }

            // ディスクキャッシュ用のサイドカー(キー=ソース SHA-256 + cooker バージョン)。書けなくても cook 自体は成立している。
            try { File.WriteAllText(metaPath, cookKey); } catch (IOException) { }

            lock (_gate)
            {
                _cooked[id] = new CookedEntry(outputPath, result.Dependencies, cookKey);
            }
            absolutePath = outputPath;
            dependencies = result.Dependencies;
            return true;
        }

        /// <summary>
        /// 重い cook が必要か(= UI スレッドで解決してはいけないか)。メッシュ等のソース直読み型と、
        /// cook キャッシュが有効なものは false(TryResolve は索引引きだけで返る)。
        /// </summary>
        public bool RequiresCook(AssetId id)
        {
            if (!_registry.TryGetAsset(id, out AssetRecord record)
                || !_mount.TryResolve(record.Path, out string realPath)
                || string.IsNullOrEmpty(realPath))
            {
                return false; // 解決不能 → TryResolve も即 false で返る(軽量)ので同期経路でよい
            }
            if (!TryGetRuntimeCookedDescriptor(record.TypeId, out _))
            {
                return false; // ソース直読み型(メッシュ等)
            }
            // UI スレッドではハッシュ計算(数 MB の読み込み)をしない。メモリキャッシュ命中時だけ「cook 不要」
            // (= セッション内で一度ハッシュ検証済み)。未検証はバックグラウンド経路に回し、そちらで
            // ディスクキャッシュ(サイドカーのハッシュ照合)により即返す。
            lock (_gate)
            {
                return !(_cooked.TryGetValue(id, out CookedEntry? cached) && File.Exists(cached.OutputPath));
            }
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
