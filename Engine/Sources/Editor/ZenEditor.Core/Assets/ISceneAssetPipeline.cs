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

        /// <summary>
        /// 取り込めたがエンジンで表現できない・運べなかったもの(人が読む文。重複なし)。manifest の unsupported と、
        /// グラフ生成が寄せた・捨てたもの(glTF の UV1・U/V 別ラップ・Nearest・不透明のエミッシブ・AO・Unlit など)。
        /// Docs/Design/GltfFeatureTests.md §5。
        /// </summary>
        public List<string> KnownGaps { get; } = new();

        public void AddGap(string message)
        {
            if (!KnownGaps.Contains(message))
            {
                KnownGaps.Add(message);
            }
        }

        /// <summary>
        /// 運べなかったものを警告としてログへ出す(カテゴリ LogImport)。合成の結果を返さない取り込みの経路
        /// (<see cref="IAssetImportService.ImportIntoAsync"/>)でも、ログを拾う側(CLI の応答の診断・エディタのログ窓)へ届くようにする。
        /// </summary>
        public void LogGaps(ILogService log)
        {
            foreach (string gap in KnownGaps)
            {
                log.Log(LogLevel.Warning, $"import: not carried over: {gap}", category: "LogImport");
            }
        }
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
