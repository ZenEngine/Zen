using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
// ZenEditor.AssetTools という名前空間があるので、型の方は別名で指す。
using CoreAssetTools = ZenEditor.Core.Assets.AssetTools;

namespace ZenEditor.Tests
{
    /// <summary>
    /// アセットを増やす操作は<b>必ず新しい AssetId を振る</b>こと。id はアセットの永続的な同一性で、
    /// 参照(TResourcePtr / ZTFS の参照書き換え)も cook 済み成果物も id を鍵にしている。複製が元の id を
    /// 引き継ぐと、2 つのファイルが同じアセットを名乗って参照の解決先が不定になる。
    ///
    /// ここで見るのはコンテンツブラウザの「Duplicate」が通る <see cref="IAssetTools.DuplicateAsset"/> と、
    /// もう 1 つのコピー相当経路 <see cref="IAssetTools.SaveAsNewAsset"/>(名前を付けて保存)。
    /// なおコンテンツブラウザに「貼り付け」は無い(クリップボードは現在のパスを文字列でコピーするだけ)。
    /// 追加するときはこのファイルに同じ観点のテストを足すこと。
    /// </summary>
    public sealed class AssetDuplicateIdentityTests : IDisposable
    {
        private readonly string _root;
        private readonly ContentMount _mount;
        private readonly ContentDatabase _content;
        private readonly AssetSerializer _serializer;
        private readonly CoreAssetTools _tools;

        public AssetDuplicateIdentityTests()
        {
            _root = Path.Combine(Path.GetTempPath(), "zen-dup-id-tests-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);

            var roots = new List<PathPair> { new() { RootPath = "/Game", ContentPath = _root } };
            _mount = new ContentMount(roots);
            _content = new ContentDatabase(_mount, new ManagedDirectoryEnumerator(), sync: null);

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            _serializer = new AssetSerializer(types);
            _tools = new CoreAssetTools(_serializer, _content, _mount, types);
        }

        public void Dispose()
        {
            _content.Dispose();
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        /// <summary>索引を作ってから、既知の id を持つアセットを 1 つ置く。戻りは仮想パス。</summary>
        private async Task<string> WriteSourceAssetAsync(AssetId id, string? editorMetadata = null)
        {
            await _content.ScanAsync(); // TryWriteAsset は索引にあるフォルダにしか書かない
            var asset = new Texture2DAsset
            {
                Compression = TextureCompression.NormalMap,
                MaxTextureSize = 512,
            };
            byte[] bytes = _serializer.Write(asset, id, editorMetadata);
            Assert.True(_content.TryWriteAsset("/Game", "Source" + AssetFile.Extension, bytes, out string virtualPath));
            return virtualPath;
        }

        private AssetFileHeader ReadHeader(string virtualPath)
        {
            Assert.True(_mount.TryResolve(virtualPath, out string real));
            Assert.True(AssetFile.TryReadHeader(real, out AssetFileHeader header));
            return header;
        }

        // ---- 基準: 複製は別の id を持つ。 ----
        [Fact]
        public async Task DuplicateAsset_GivesTheCopyANewAssetId()
        {
            AssetId sourceId = AssetId.New();
            string source = await WriteSourceAssetAsync(sourceId);

            string? copy = _tools.DuplicateAsset(source);

            Assert.NotNull(copy);
            Assert.NotEqual(source, copy);
            AssetId copyId = ReadHeader(copy!).AssetId;
            Assert.NotEqual(sourceId, copyId);
            Assert.NotEqual(default, copyId);
            Assert.Equal(sourceId, ReadHeader(source).AssetId); // 元は動かない
        }

        // ---- 複製の複製も含めて、全部が別の id。 ----
        // 「1 回目だけ新しい id」「コピー元の id を引き継ぐ」実装に戻ったらここで落ちる。
        [Fact]
        public async Task DuplicateAsset_KeepsEveryCopyDistinct()
        {
            AssetId sourceId = AssetId.New();
            string source = await WriteSourceAssetAsync(sourceId);

            string? first = _tools.DuplicateAsset(source);
            string? second = _tools.DuplicateAsset(source);
            Assert.NotNull(first);
            Assert.NotNull(second);
            string? copyOfCopy = _tools.DuplicateAsset(first!);
            Assert.NotNull(copyOfCopy);

            var ids = new HashSet<AssetId>
            {
                sourceId,
                ReadHeader(first!).AssetId,
                ReadHeader(second!).AssetId,
                ReadHeader(copyOfCopy!).AssetId,
            };
            Assert.Equal(4, ids.Count);
        }

        // ---- 変わるのは id だけ: 中身と import 情報(editorMetadata)は引き継ぐ。 ----
        [Fact]
        public async Task DuplicateAsset_ChangesOnlyTheIdentity()
        {
            const string metadata = "{\"source\":\"art/hero.tga\"}";
            string source = await WriteSourceAssetAsync(AssetId.New(), metadata);

            string? copy = _tools.DuplicateAsset(source);
            Assert.NotNull(copy);

            Assert.True(_mount.TryResolve(copy!, out string real));
            var loaded = _serializer.Read(real) as Texture2DAsset;
            Assert.NotNull(loaded);
            Assert.Equal(TextureCompression.NormalMap, loaded!.Compression);
            Assert.Equal(512, loaded.MaxTextureSize);
            Assert.Equal(metadata, ReadHeader(copy!).EditorMetadata);
        }

        // ---- もう 1 つのコピー相当経路(名前を付けて保存)も新しい id を振る。 ----
        [Fact]
        public async Task SaveAsNewAsset_GivesANewAssetId()
        {
            AssetId sourceId = AssetId.New();
            string source = await WriteSourceAssetAsync(sourceId);
            Assert.True(_mount.TryResolve(source, out string sourceReal));
            Asset? loaded = _serializer.Read(sourceReal);
            Assert.NotNull(loaded);

            string? saved = _tools.SaveAsNewAsset(loaded!, "/Game", "SavedAs", editorMetadata: null, out AssetId newId);

            Assert.NotNull(saved);
            Assert.NotEqual(default, newId);
            Assert.NotEqual(sourceId, newId);
            Assert.Equal(newId, ReadHeader(saved!).AssetId); // 返り値とファイルの id が一致する
        }
    }
}
