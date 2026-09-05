using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 「参照を別のアセットへ付け替える」サービス(削除ダイアログの「参照を置換」)。
    /// 参照元アセットの .znasset を開き、payload の AssetRef と ImportMap を <see cref="AssetReferenceRewriter"/> で
    /// バイト書き換えして<b>その場で上書き</b>する(型解決なし・bulk/サムネはバイト保存)。
    /// 上書き後は <see cref="IAssetManager.NotifyExternalOverwrite"/> でロード済みキャッシュ/セッション/
    /// ホットリロードに通知する。
    ///
    /// 置換できない参照元は<b>黙って壊さず</b>結果に列挙する:
    ///   - 未保存編集(dirty)がある: ディスク書き換えとメモリ上の編集が食い違うので触らない
    ///   - payload が非 ZTFS(native writer の不透明 payload): 参照の位置が分からない
    ///   - ContentHash 参照の bulk(CAS)を持つ: loose 書き戻し非対応
    /// </summary>
    public sealed class AssetReferenceReplacer
    {
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IContentStore _store;
        private readonly IAssetManager _assets;
        private readonly AssetSerializer _serializer;

        public AssetReferenceReplacer(
            IAssetRegistry registry, IContentMount mount, IContentStore store,
            IAssetManager assets, AssetSerializer serializer)
        {
            _registry = registry;
            _mount = mount;
            _store = store;
            _assets = assets;
            _serializer = serializer;
        }

        /// <summary>置換できなかった参照元とその理由(表示用)。</summary>
        public readonly record struct Skipped(AssetId Referencer, string Path, string Reason);

        public sealed class Result
        {
            public Result(IReadOnlyList<AssetId> rewritten, IReadOnlyList<Skipped> skipped)
            {
                Rewritten = rewritten;
                SkippedReferencers = skipped;
            }

            /// <summary>書き換えて保存した参照元。</summary>
            public IReadOnlyList<AssetId> Rewritten { get; }

            /// <summary>触らなかった参照元(参照は元のまま残る)。</summary>
            public IReadOnlyList<Skipped> SkippedReferencers { get; }

            public bool AllReplaced => SkippedReferencers.Count == 0;
        }

        /// <summary>
        /// <paramref name="referencers"/> の各アセット内で、<paramref name="map"/>(旧 id → 新 id)に一致する
        /// 参照を差し替えて保存する。ファイル IO は背景スレッド、通知は呼び出し元コンテキスト。
        /// </summary>
        public async Task<Result> ReplaceAsync(
            IReadOnlyDictionary<AssetId, AssetId> map, IReadOnlyCollection<AssetId> referencers)
        {
            var rewritten = new List<AssetId>();
            var skipped = new List<Skipped>();
            foreach (AssetId referencer in referencers.Distinct())
            {
                if (!_registry.TryGetAsset(referencer, out AssetRecord record))
                {
                    skipped.Add(new Skipped(referencer, referencer.ToString(), "索引に無い"));
                    continue;
                }
                if (_assets.IsDirty(referencer))
                {
                    skipped.Add(new Skipped(referencer, record.Path, "未保存の編集がある(先に保存してください)"));
                    continue;
                }
                if (!_mount.TryResolve(record.Path, out string realPath) || !File.Exists(realPath))
                {
                    skipped.Add(new Skipped(referencer, record.Path, "ファイルが見つからない"));
                    continue;
                }

                byte[]? bytes;
                string? reason;
                try
                {
                    (bytes, reason) = await Task.Run(() => RewriteFile(realPath, map)).ConfigureAwait(true);
                }
                catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException)
                {
                    skipped.Add(new Skipped(referencer, record.Path, ex.Message));
                    continue;
                }
                if (bytes == null)
                {
                    if (reason != null)
                    {
                        skipped.Add(new Skipped(referencer, record.Path, reason));
                    }
                    // reason == null: 索引が古く、実際には参照していなかった(何もしない=成功扱い)
                    continue;
                }

                await _store.OverwriteAsync(record.Path, bytes);
                // ロード済みなら新しい実体へ差し替え(未ロードなら Read 結果は捨てられる)。未知の型は null。
                Asset? reloaded = null;
                try
                {
                    reloaded = _serializer.Read(realPath);
                }
                catch (Exception ex) when (ex is IOException or InvalidDataException)
                {
                    System.Diagnostics.Debug.WriteLine($"[AssetReferenceReplacer] reload failed: {ex}");
                }
                _assets.NotifyExternalOverwrite(referencer, reloaded);
                rewritten.Add(referencer);
            }
            return new Result(rewritten, skipped);
        }

        /// <summary>1 ファイルを書き換えた新バイト列(変更なしは null)。skip 理由があれば返す。</summary>
        private static (byte[]? Bytes, string? Reason) RewriteFile(string realPath, IReadOnlyDictionary<AssetId, AssetId> map)
        {
            if (!AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
            {
                return (null, "ヘッダが読めない");
            }
            if (!AssetFile.PayloadLooksTagged(realPath, header))
            {
                return (null, "ネイティブ形式の payload(参照を書き換えられない)");
            }
            if (header.BulkChunks.Any(c => c.Kind != BulkChunkKind.InlineOffset))
            {
                return (null, "CAS 参照の bulk を持つ(書き戻し非対応)");
            }

            byte[] payload = AssetFile.ReadPayload(realPath, header);
            byte[]? newPayload = AssetReferenceRewriter.Rewrite(payload, map, out _);
            bool importsChanged = RewriteImports(header, map);
            if (newPayload == null && !importsChanged)
            {
                return (null, null);
            }
            return (AssetFile.RebuildWithHeader(realPath, header, newPayload ?? payload), null);
        }

        /// <summary>ImportMap の id を差し替える(同 id・同 kind の重複は 1 行にまとめる)。</summary>
        private static bool RewriteImports(AssetFileHeader header, IReadOnlyDictionary<AssetId, AssetId> map)
        {
            bool changed = false;
            var seen = new HashSet<(AssetId, AssetRefKind)>();
            var imports = new List<AssetImport>(header.Imports.Count);
            foreach (AssetImport import in header.Imports)
            {
                AssetImport entry = import;
                if (map.TryGetValue(import.Id, out AssetId target))
                {
                    entry = import with { Id = target };
                    changed = true;
                }
                if (seen.Add((entry.Id, entry.Kind)))
                {
                    imports.Add(entry);
                }
                else
                {
                    changed = true;
                }
            }
            if (changed)
            {
                header.Imports.Clear();
                header.Imports.AddRange(imports);
            }
            return changed;
        }
    }
}
