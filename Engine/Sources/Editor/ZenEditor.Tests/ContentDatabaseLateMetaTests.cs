using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Primitives;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 書き込み途中のファイルを索引が先に見た場合(headless では Watcher の作成通知が即座に索引へ入る)。
    /// メタ無しで載ったノードが、書き終えた後の通知/索引追加で埋まらないと TryGetAsset が永久に false になり、
    /// 取り込み直後のアセットが「見つからない」扱いになっていた(FBX のテクスチャ取り込み・material.instance → mesh.set-materials)。
    /// </summary>
    public sealed class ContentDatabaseLateMetaTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenLateMeta_" + Guid.NewGuid().ToString("N"));

        public ContentDatabaseLateMetaTests() => Directory.CreateDirectory(_root);

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        [Fact]
        public async Task NodeSeenWhileBeingWritten_GetsItsMetaOnceTheFileIsComplete()
        {
            var mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _root } });
            using var content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            await content.ScanAsync();
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            var serializer = new AssetSerializer(types);

            string real = Path.Combine(_root, "T_Late.znasset");
            File.WriteAllBytes(real, Array.Empty<byte>()); // 書き込み開始直後(ヘッダがまだ無い)
            content.ApplyCreated(real);
            Assert.False(content.TryGetAsset("/Game/T_Late.znasset", out _));

            AssetId id = AssetId.New();
            File.WriteAllBytes(real, serializer.Write(new Texture2DAsset(), id, null)); // 書き終えた
            content.ApplyCreated(real); // 遅れて届く通知(または書き手側の索引追加)

            Assert.True(content.TryGetAsset("/Game/T_Late.znasset", out AssetRecord record));
            Assert.Equal(id, record.AssetId);
            Assert.Equal(AssetTypeId.Of(typeof(Texture2DAsset)), record.TypeId);
            Assert.True(content.TryGetAsset(id, out _));
        }
    }
}
