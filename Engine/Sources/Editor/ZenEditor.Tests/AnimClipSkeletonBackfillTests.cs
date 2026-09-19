using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Mesh;
using static ZenEditor.Mesh.AnimClipSkeletonBackfillRunner;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AnimClip の骨格参照バックフィルの候補選択(純関数)。固定するのは「同一ソースの骨格がちょうど 1 つ → それ」
    /// 「同一ソースに複数 → 結ばない(フォルダへ後退しない)」「記録なし → 同一フォルダにちょうど 1 つ → それ」。
    /// </summary>
    public sealed class AnimClipSkeletonBackfillTests
    {
        private static readonly AssetId SkelA = new(1, 1);
        private static readonly AssetId SkelB = new(2, 2);

        [Fact]
        public void SameSource_ExactlyOne_Binds()
        {
            var skeletons = new List<SkeletonCandidate>
            {
                new("/Game/Hero/SK_Hero.znasset", SkelA, "../Raw/hero.fbx"),
                new("/Game/Hero/SK_Other.znasset", SkelB, "../Raw/other.fbx"),
            };
            Assert.Equal(SkelA, ChooseSkeleton("/Game/Hero/Anims/Run.znasset", "../Raw/hero.fbx", skeletons));
        }

        [Fact]
        public void SameSource_Multiple_DoesNotBind()
        {
            var skeletons = new List<SkeletonCandidate>
            {
                new("/Game/Hero/SK_A.znasset", SkelA, "../Raw/hero.fbx"),
                new("/Game/Hero/SK_B.znasset", SkelB, "../Raw/hero.fbx"),
            };
            Assert.False(ChooseSkeleton("/Game/Hero/Run.znasset", "../Raw/hero.fbx", skeletons).IsValid);
        }

        [Fact]
        public void NoSourceRecord_FallsBackToSameFolder_ExactlyOne()
        {
            var skeletons = new List<SkeletonCandidate>
            {
                new("/Game/Hero/SK_Hero.znasset", SkelA, null),
                new("/Game/Villain/SK_Villain.znasset", SkelB, null),
            };
            Assert.Equal(SkelA, ChooseSkeleton("/Game/Hero/Run.znasset", null, skeletons));
            Assert.False(ChooseSkeleton("/Game/Neutral/Idle.znasset", null, skeletons).IsValid);
        }

        [Fact]
        public void PreviewMesh_OnlyMeshesUsingThisSkeleton_ExactlyOne()
        {
            var skeleton = new SkeletonCandidate("/Game/Hero/skeleton.znasset", SkelA, "../Raw/hero.fbx");
            var meshes = new List<MeshCandidate>
            {
                new("/Game/Hero/Mannequin.znasset", new AssetId(10, 10), "../Raw/hero.fbx", SkelA),
                new("/Game/Hero/Prop.znasset", new AssetId(11, 11), "../Raw/hero.fbx", SkelB), // 別骨格 = 対象外
            };
            Assert.Equal(new AssetId(10, 10), ChoosePreviewMesh(skeleton, meshes));

            meshes.Add(new("/Game/Hero/Mannequin2.znasset", new AssetId(12, 12), "../Raw/hero.fbx", SkelA));
            Assert.False(ChoosePreviewMesh(skeleton, meshes).IsValid); // 同一ソースに 2 つ = 結ばない
        }

        [Fact]
        public void PreviewMesh_NoSourceRecord_SameFolder()
        {
            var skeleton = new SkeletonCandidate("/Game/Hero/skeleton.znasset", SkelA, null);
            var meshes = new List<MeshCandidate>
            {
                new("/Game/Hero/Mannequin.znasset", new AssetId(10, 10), null, SkelA),
                new("/Game/Other/Body.znasset", new AssetId(11, 11), null, SkelA), // 別フォルダ
            };
            Assert.Equal(new AssetId(10, 10), ChoosePreviewMesh(skeleton, meshes));
        }

        [Fact]
        public void SourceMismatch_FallsBackToFolder()
        {
            // 記録はあるが同一ソースの骨格が無い(骨格だけ別 FBX から取り込んだ等)→ フォルダ規則。
            var skeletons = new List<SkeletonCandidate> { new("/Game/Hero/SK_Hero.znasset", SkelA, "../Raw/skeleton.fbx") };
            Assert.Equal(SkelA, ChooseSkeleton("/Game/Hero/Run.znasset", "../Raw/run.fbx", skeletons));
        }
    }
}
