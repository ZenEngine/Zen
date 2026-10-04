using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;

namespace ZenEditor.Operations.Headless.Handlers
{
    /// <summary>
    /// <c>resave-assets</c> の headless 実装。オフラインの一括再保存なのでエディタキャッシュを経ない(AssetManager 不使用)。
    /// native writer(Fbx2Asset 等)の opaque payload は C# で round-trip できないためスキップし、reimport-scene で移行する。
    /// </summary>
    internal sealed class ResaveAssetsHandler(IContentStore content, IContentMount mount, AssetSerializer serializer)
        : IOperationHandler<ResaveAssetsRequest, ResaveAssetsResponse>
    {
        public Task<ResaveAssetsResponse> HandleAsync(ResaveAssetsRequest request, OperationContext context)
        {
            string scope = request.Folder ?? "/";
            int saved = 0;
            int skippedNative = 0;
            var failures = new List<string>();

            foreach (string virtualPath in EnumerateAssets(scope))
            {
                context.Cancellation.ThrowIfCancellationRequested();

                if (!mount.TryResolve(virtualPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                    || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
                {
                    failures.Add($"{virtualPath}: unreadable header/path");
                    continue;
                }
                if (!AssetFile.PayloadLooksTagged(real, header))
                {
                    skippedNative++;
                    continue;
                }

                Asset? asset;
                string? reason = null;
                try
                {
                    asset = serializer.Read(real);
                }
                catch (Exception exception) when (exception is IOException or InvalidDataException or InvalidOperationException)
                {
                    asset = null;
                    reason = exception.Message;
                }
                if (asset == null)
                {
                    failures.Add($"{virtualPath}: {reason ?? $"unknown asset type 0x{header.AssetTypeId:X8}"}");
                    continue;
                }

                byte[] bytes = serializer.Write(asset, header.AssetId, header.EditorMetadata);
                File.WriteAllBytes(real, bytes);
                saved++;
            }

            foreach (string failure in failures)
            {
                context.Warning("failed: " + failure);
            }
            var response = new ResaveAssetsResponse(scope, saved, skippedNative, failures.Count, failures);
            if (failures.Count > 0)
            {
                // 部分失敗は結果を返しつつ終了コード 1(旧 CLI と同じ)。
                throw new OperationException(response.Summary);
            }
            return Task.FromResult(response);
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
