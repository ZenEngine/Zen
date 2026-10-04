using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.CLI.Handlers
{
    /// <summary>
    /// <c>assets.verify-hashes</c> の headless 実装(AssetSystemV2.md §6 の 5・6)。全バイトを読んで計算し直すので遅い
    /// (毎回の読み込みでは行わない検査)。食い違い(記録が嘘)は <c>--fix</c> の有無にかかわらず非ゼロ終了にする
    /// (書き出し API を通らない書き込みがあった証拠なので、直しても報告する)。
    /// </summary>
    internal sealed class VerifyAssetHashesHandler(IContentStore content, IContentMount mount)
        : IOperationHandler<VerifyAssetHashesRequest, VerifyAssetHashesResponse>
    {
        public Task<VerifyAssetHashesResponse> HandleAsync(VerifyAssetHashesRequest request, OperationContext context)
        {
            string scope = request.Folder ?? "/";
            int checkedCount = 0, recorded = 0, unrecorded = 0, fixedCount = 0;
            var mismatched = new List<string>();
            var failures = new List<string>();
            Span<byte> computed = stackalloc byte[SourceContentHash.HashSize];
            Span<byte> stored = stackalloc byte[SourceContentHash.HashSize];

            foreach (string virtualPath in EnumerateAssets(scope))
            {
                context.Cancellation.ThrowIfCancellationRequested();
                if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real))
                {
                    failures.Add($"{virtualPath}: unresolved path");
                    continue;
                }
                byte[] bytes;
                try
                {
                    bytes = File.ReadAllBytes(real);
                    SourceContentHash.Compute(bytes, computed);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    failures.Add($"{virtualPath}: {e.Message}");
                    continue;
                }
                checkedCount++;
                bool hasRecord = SourceContentHash.TryReadStamped(bytes, stored);
                if (hasRecord && stored.SequenceEqual(computed))
                {
                    recorded++;
                    continue;
                }
                if (hasRecord)
                {
                    mismatched.Add(virtualPath);
                    context.Warning($"mismatched (the recorded hash is stale; written outside the asset writer?): {virtualPath}");
                }
                else
                {
                    unrecorded++;
                }
                if (request.Fix)
                {
                    try
                    {
                        RewriteHashField(real, bytes);
                        fixedCount++;
                    }
                    catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                    {
                        failures.Add($"{virtualPath}: fix failed: {e.Message}");
                    }
                }
            }

            foreach (string failure in failures)
            {
                context.Warning("failed: " + failure);
            }
            var response = new VerifyAssetHashesResponse(scope, checkedCount, recorded, unrecorded, mismatched.Count, fixedCount,
                failures.Count, mismatched, failures);
            if (failures.Count > 0 || mismatched.Count > 0)
            {
                throw new OperationException(response.Summary);
            }
            return Task.FromResult(response);
        }

        /// <summary>ハッシュ欄と印だけを書き換えた写しを同じフォルダの temp に作り、atomic に置き換える。</summary>
        private static void RewriteHashField(string path, byte[] bytes)
        {
            SourceContentHash.Stamp(bytes);
            string temp = path + ".hash.tmp";
            try
            {
                File.WriteAllBytes(temp, bytes);
                File.Move(temp, path, overwrite: true);
            }
            finally
            {
                if (File.Exists(temp))
                {
                    try { File.Delete(temp); } catch (IOException) { } catch (UnauthorizedAccessException) { }
                }
            }
        }

        private IEnumerable<string> EnumerateAssets(string folder)
        {
            foreach (string f in AssetsIn(folder))
            {
                yield return f;
            }
            foreach (string sub in content.EnumerateSubPaths(folder, SearchOption.AllDirectories))
            {
                foreach (string f in AssetsIn(sub))
                {
                    yield return f;
                }
            }
        }

        private IEnumerable<string> AssetsIn(string folder)
        {
            foreach (string f in content.EnumerateFiles(folder))
            {
                if (f.EndsWith(AssetFile.Extension, StringComparison.OrdinalIgnoreCase))
                {
                    yield return f;
                }
            }
        }
    }
}
