using System;
using System.Collections.Generic;
using System.IO;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Mesh;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Skeleton/AnimClip の source 化(三態モデル): ツールの authoring artifact('ZSKA' / 'ZANA')を bulk に包む →
    /// 編集プロパティが保存できる → 再インポートで artifact だけ差し替わる → 旧形式(product 直置き)の source は
    /// cook がそのまま通す。native cook(MeshCookHost)そのものは C++ 側(ImportedAnimationCodecTest)で検証する。
    /// </summary>
    public sealed class SkeletonAnimSourceTests : IDisposable
    {
        private static readonly AssetTypeId SkeletonTypeId = AssetTypeId.Hash("Zen.Skeleton"); // 'SKEL'
        private static readonly AssetTypeId AnimClipTypeId = AssetTypeId.Hash("Zen.AnimClip"); // 'ANIM'

        private readonly string _root;
        private readonly AssetTypeRegistry _types = new();
        private readonly AssetSerializer _serializer;
        private readonly SceneAnimationComposer _composer;

        public SkeletonAnimSourceTests()
        {
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(SkeletonAsset), DisplayName = "Skeleton" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(AnimClipAsset), DisplayName = "Anim Clip" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(SkinnedMeshAsset), DisplayName = "Skinned Mesh" });
            _serializer = new AssetSerializer(_types);
            _composer = new SceneAnimationComposer(_serializer);
            _root = Path.Combine(Path.GetTempPath(), "zen-skelsrc-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(_root);
        }

        public void Dispose()
        {
            try { Directory.Delete(_root, recursive: true); } catch (IOException) { }
        }

        // ---- artifact 生成(レイアウトは ImportedAnimation.h と同一。中身はここでは解釈しない=magic と長さだけ) ----

        /// <summary>'ZSKA' v1: joint 1 個(root)+名前 "root"。</summary>
        private static byte[] MakeSkeletonArtifact(byte salt = 0)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms);
            w.Write(0x414B535Au); w.Write((ushort)1); w.Write((ushort)0);
            w.Write(1u); w.Write(4u);
            w.Write(0x1234_5678_9ABC_DEF0UL + salt); w.Write(-1); w.Write(0u);
            w.Write(0f); w.Write(1f); w.Write(0f);
            w.Write(0f); w.Write(0f); w.Write(0f); w.Write(1f);
            w.Write(1f); w.Write(1f); w.Write(1f);
            w.Write((byte)'r'); w.Write((byte)'o'); w.Write((byte)'o'); w.Write((byte)'t');
            return ms.ToArray();
        }

        /// <summary>'ZANA' v1: joint 1 個 × frames フレーム(全 identity)。</summary>
        private static byte[] MakeClipArtifact(uint frames)
        {
            using var ms = new MemoryStream();
            using var w = new BinaryWriter(ms);
            w.Write(0x414E415Au); w.Write((ushort)1); w.Write((ushort)0);
            w.Write(1u); w.Write(frames); w.Write(30f); w.Write(0u);
            w.Write(0x1234_5678_9ABC_DEF0UL);
            for (uint f = 0; f < frames; ++f) { w.Write(0f); w.Write(0f); w.Write(0f); w.Write(1f); }
            for (uint f = 0; f < frames; ++f) { w.Write(0.1f * f); w.Write(0f); w.Write(0f); }
            for (uint f = 0; f < frames; ++f) { w.Write(1f); w.Write(1f); w.Write(1f); }
            return ms.ToArray();
        }

        private static byte[] MakeLegacyProduct(AssetTypeId typeId, AssetId id, byte[] payload)
        {
            var header = new AssetFileHeader { AssetId = id, AssetTypeId = typeId };
            return AssetFile.ToBytes(header, payload);
        }

        [Fact]
        public void Wrap_ProducesTaggedSource_WithArtifactBulk_AndEditableProperties()
        {
            byte[] artifact = MakeSkeletonArtifact();
            AssetId id = AssetId.New();
            byte[]? wrapped = _composer.Compose(SceneAnimationKind.Skeleton, artifact, "hero", id, editorMetadata: "{\"Source\":\"a.fbx\"}");
            Assert.NotNull(wrapped);

            string path = Path.Combine(_root, "hero.znasset");
            File.WriteAllBytes(path, wrapped!);
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.Equal(SkeletonTypeId, header.AssetTypeId);
            Assert.True(AssetFile.PayloadLooksTagged(path, header)); // source = ZTFS(C# が round-trip できる)
            Assert.Equal("{\"Source\":\"a.fbx\"}", header.EditorMetadata);
            Assert.Contains("Joints", header.BulkNames);

            var skeleton = Assert.IsType<SkeletonAsset>(_serializer.Read(path));
            Assert.Equal("hero", skeleton.Name);
            Assert.Equal(artifact, skeleton.Joints!.Load()); // artifact はバイト保存

            // 編集プロパティ(EditorOnly)が保存できる = source 化の目的。
            AssetId mesh = AssetId.New();
            skeleton.PreviewMesh = new HardAssetId<SkinnedMeshAsset>(mesh);
            File.WriteAllBytes(path, _serializer.Write(skeleton, id, header.EditorMetadata));
            var again = Assert.IsType<SkeletonAsset>(_serializer.Read(path));
            Assert.Equal(mesh, again.PreviewMesh.Value);
            Assert.Equal(artifact, again.Joints!.Load());
        }

        [Fact]
        public void Wrap_Clip_CarriesSkeletonReference_AndCookSetting()
        {
            AssetId skeleton = AssetId.New();
            AssetId id = AssetId.New();
            string path = Path.Combine(_root, "walk.znasset");
            File.WriteAllBytes(path, _composer.Compose(SceneAnimationKind.Clip, MakeClipArtifact(3), "walk", id, null, skeleton)!);
            var clip = Assert.IsType<AnimClipAsset>(_serializer.Read(path));
            Assert.Equal(skeleton, clip.Skeleton.Value);
            Assert.True(clip.ExtractRootMotion); // 既定 = 抽出(従来のツール挙動と同じ)
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            // Skeleton は EditorOnly = ImportMap に EditorOnly として載る(cook の閉包へは出ない)。
            Assert.Contains(header.Imports, import => import.Id == skeleton && import.Kind == AssetRefKind.EditorOnly);
        }

        [Fact]
        public void Wrap_RejectsWrongMagic_AndForeignType()
        {
            Assert.Null(_composer.Compose(SceneAnimationKind.Clip, MakeSkeletonArtifact(), "x", AssetId.New(), null)); // ZSKA を ANIM に
            Assert.Null(_composer.Compose(SceneAnimationKind.Skeleton, MakeClipArtifact(2), "x", AssetId.New(), null));    // ZANA を SKEL に
            Assert.Null(_composer.Compose(SceneAnimationKind.Skeleton, new byte[] { 1, 2, 3 }, "x", AssetId.New(), null)); // 短すぎ
            Assert.False(_composer.Owns(AssetTypeId.Hash("Zen.StaticMesh"))); // StaticMesh は対象外
        }

        [Fact]
        public void MergeReimport_ReplacesArtifact_KeepsIdentityAndEditorProperties()
        {
            AssetId id = AssetId.New();
            AssetId mesh = AssetId.New();
            string path = Path.Combine(_root, "hero.znasset");
            File.WriteAllBytes(path, _composer.Compose(SceneAnimationKind.Skeleton, MakeSkeletonArtifact(1), "hero", id, "{\"Source\":\"a.fbx\"}")!);
            var skeleton = Assert.IsType<SkeletonAsset>(_serializer.Read(path));
            skeleton.PreviewMesh = new HardAssetId<SkinnedMeshAsset>(mesh);
            File.WriteAllBytes(path, _serializer.Write(skeleton, id, "{\"Source\":\"a.fbx\"}"));

            byte[] artifact2 = MakeSkeletonArtifact(2);
            Assert.True(_composer.MergeReimport(SceneAnimationKind.Skeleton, path, artifact2, editorMetadata: null));

            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.Equal("{\"Source\":\"a.fbx\"}", header.EditorMetadata); // null 渡し = 既存の記録を保つ
            var merged = Assert.IsType<SkeletonAsset>(_serializer.Read(path));
            Assert.Equal(mesh, merged.PreviewMesh.Value); // ユーザーの編集は再インポートで消えない
            Assert.Equal(artifact2, merged.Joints!.Load());
        }

        [Fact]
        public void MergeReimport_MigratesLegacyProductFile_KeepingIdentity()
        {
            // 旧形式(product 直置き・ZTFS でない payload)の既存 → source 形式へ(AssetId 維持・骨格参照は今回の値)。
            AssetId id = AssetId.New();
            AssetId skeleton = AssetId.New();
            string path = Path.Combine(_root, "legacy.znasset");
            File.WriteAllBytes(path, MakeLegacyProduct(AnimClipTypeId, id, new byte[] { 1, 2, 3, 4 }));

            byte[] artifact = MakeClipArtifact(2);
            Assert.True(_composer.MergeReimport(SceneAnimationKind.Clip, path, artifact, "{\"Source\":\"b.fbx\"}", skeleton));
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            Assert.Equal(id, header.AssetId);
            Assert.True(AssetFile.PayloadLooksTagged(path, header));
            var clip = Assert.IsType<AnimClipAsset>(_serializer.Read(path));
            Assert.Equal("legacy", clip.Name);
            Assert.Equal(skeleton, clip.Skeleton.Value);
            Assert.Equal(artifact, clip.Tracks!.Load());
        }

        [Fact]
        public void Cookers_PassLegacyProductFileThrough_WithoutNativeTool()
        {
            // 未移行の旧形式 source: cook はファイルをそのまま通す(移行前でも実行を止めない。native DLL 不要)。
            AssetId id = AssetId.New();
            byte[] legacy = MakeLegacyProduct(SkeletonTypeId, id, new byte[] { 3, 3, 3, 3 });
            string source = Path.Combine(_root, "legacy_skel.znasset");
            File.WriteAllBytes(source, legacy);
            string output = Path.Combine(_root, "legacy_skel.cooked.znasset");
            Assert.True(new SkeletonCooker().Cook(new AssetCookContext { AssetFilePath = source, OutputPath = output }).Success);
            Assert.Equal(legacy, File.ReadAllBytes(output));

            byte[] legacyClip = MakeLegacyProduct(AnimClipTypeId, id, new byte[] { 4, 4, 4, 4 });
            string clipSource = Path.Combine(_root, "legacy_clip.znasset");
            File.WriteAllBytes(clipSource, legacyClip);
            string clipOutput = Path.Combine(_root, "legacy_clip.cooked.znasset");
            IInProcessAssetCooker cooker = new AnimClipCooker(_types); // interface dispatch で旧形式分岐に入ること
            Assert.True(cooker.Cook(new AssetCookContext { AssetFilePath = clipSource, OutputPath = clipOutput }).Success);
            Assert.Equal(legacyClip, File.ReadAllBytes(clipOutput));
        }

        [Fact]
        public async Task SceneImport_AdoptsArtifactsAsSources_AndReimportKeepsEditedProperty()
        {
            // 取り込み: scene.json の skeleton/clips(artifact)→ source .znasset(封筒に取り込み記録・クリップに骨格参照)。
            // 再取り込み: 同名は merge(編集が残り artifact は新しい方)。「skeleton 2」は作られない。
            string contentRoot = Path.Combine(_root, "content");
            string outDir = Path.Combine(_root, "out");
            Directory.CreateDirectory(contentRoot);
            string source = Path.Combine(_root, "rig.fakefbx");
            File.WriteAllBytes(source, new byte[] { 0 });

            void WriteToolOutput(byte salt)
            {
                Directory.CreateDirectory(outDir); // 採用後に一時出力は消される
                File.WriteAllBytes(Path.Combine(outDir, "skeleton.zska"), MakeSkeletonArtifact(salt));
                File.WriteAllBytes(Path.Combine(outDir, "walk_clip.zana"), MakeClipArtifact(2u + salt));
                File.WriteAllText(Path.Combine(outDir, FbxSceneManifest.FileName),
                    "{\"skeleton\":\"skeleton.zska\",\"clips\":[{\"name\":\"walk\",\"file\":\"walk_clip.zana\"}],\"materials\":[],\"nodes\":[]}");
            }
            WriteToolOutput(1);

            var reg = new AssetImporterRegistry();
            reg.RegisterImporter(new ImportOverwriteTests.FakeExternalImporter(outDir));
            var mount = new ContentMount(new List<PathPair> { new() { RootPath = "/TestRoot", ContentPath = contentRoot } });
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            await db.ScanAsync();
            var manager = new AssetManager(_serializer, db, mount, db, new AssetSessionRegistry());
            var svc = new AssetImportService(reg, new SourceRootRegistry(), db, mount, _serializer, manager,
                animationComposer: _composer);

            Assert.NotNull(svc.ImportInto("/TestRoot", source));
            string skeletonReal = Path.Combine(contentRoot, "skeleton.znasset");
            string clipReal = Path.Combine(contentRoot, "walk_clip.znasset");
            Assert.True(File.Exists(skeletonReal));
            Assert.True(File.Exists(clipReal));
            Assert.True(AssetFile.TryReadHeader(skeletonReal, out AssetFileHeader skeletonHeader));
            Assert.True(AssetFile.PayloadLooksTagged(skeletonReal, skeletonHeader));
            Assert.Contains("rig.fakefbx", skeletonHeader.EditorMetadata);
            AssetId skeletonId = skeletonHeader.AssetId;
            var clip = Assert.IsType<AnimClipAsset>(_serializer.Read(clipReal));
            Assert.Equal(skeletonId, clip.Skeleton.Value); // クリップ → 骨格の参照が取り込みで確定する
            Assert.Equal(MakeClipArtifact(3), clip.Tracks!.Load());

            AssetId mesh = AssetId.New();
            var skeleton = Assert.IsType<SkeletonAsset>(_serializer.Read(skeletonReal));
            skeleton.PreviewMesh = new HardAssetId<SkinnedMeshAsset>(mesh);
            File.WriteAllBytes(skeletonReal, _serializer.Write(skeleton, skeletonId, skeletonHeader.EditorMetadata));

            WriteToolOutput(2);
            Assert.NotNull(svc.ImportInto("/TestRoot", source));

            Assert.Single(Directory.GetFiles(contentRoot, "skeleton*.znasset"));
            Assert.Single(Directory.GetFiles(contentRoot, "walk_clip*.znasset"));
            Assert.True(AssetFile.TryReadHeader(skeletonReal, out AssetFileHeader after));
            Assert.Equal(skeletonId, after.AssetId);
            var merged = Assert.IsType<SkeletonAsset>(_serializer.Read(skeletonReal));
            Assert.Equal(mesh, merged.PreviewMesh.Value);
            Assert.Equal(MakeSkeletonArtifact(2), merged.Joints!.Load());
            var mergedClip = Assert.IsType<AnimClipAsset>(_serializer.Read(clipReal));
            Assert.Equal(MakeClipArtifact(4), mergedClip.Tracks!.Load());
            Assert.Equal(skeletonId, mergedClip.Skeleton.Value);
        }
    }
}
