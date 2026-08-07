using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using ZenEditor.Core.Services;

namespace ZenEditor.Core.Assets
{
    /// <summary>シーン(FBX)1 本ぶんのアセット合成の成果(geometry ファイル名/マテリアル名 → AssetId)。</summary>
    public sealed class SceneAssetComposeResult
    {
        public Dictionary<string, AssetId> MeshIdsByGeometryFile { get; } =
            new(StringComparer.OrdinalIgnoreCase);

        public Dictionary<string, AssetId> MaterialIdsByName { get; } = new(StringComparer.Ordinal);
    }

    /// <summary>
    /// シーンインポート(FBX)の**アセット合成**パイプライン: マニフェスト(scene.json)から
    /// テクスチャ取り込み → MaterialAsset 復元 → StaticMesh/SkinnedMesh 組み立て(composer)までを行う。
    /// エンティティ配置は含まない — Import Into Level はこの結果に配置を足し、コンテンツブラウザの
    /// FBX インポートは結果をそのまま使う(アセットだけインポート)。
    /// 実装はマテリアルグラフ生成に依存するため App 側(<see cref="ISceneMeshComposer"/> と同じ流儀)。
    /// </summary>
    public interface ISceneAssetPipeline
    {
        /// <summary>
        /// マテリアル復元+メッシュ組み立てを行う(採用済み skeleton/clip は outcome.AdoptedAssets 前提)。
        /// progress は任意(null = 進捗表示なし)。
        /// </summary>
        Task<SceneAssetComposeResult> ComposeAsync(
            SceneImportOutcome outcome, string sourceAbsolutePath, string folderVirtual,
            IProgressHandle? progress);
    }
}
