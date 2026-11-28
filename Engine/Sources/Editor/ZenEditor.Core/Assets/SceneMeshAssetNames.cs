using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Assets
{
    /// <summary>シーンの取り込みで、メッシュ資産の名前を何から取るか(<see cref="SceneImportOptions.MeshAssetNames"/>)。</summary>
    public enum SceneMeshAssetNaming
    {
        /// <summary>そのメッシュを最初に使ったノード(配置)の名前。既定。DCC ツール由来のソースはメッシュ名が自動名のことが多い。</summary>
        NodeName,

        /// <summary>ソースのメッシュの名前(無ければノードの名前)。同じメッシュを多数のノードが使うシーン(別のツールが書き出したもの)向け。</summary>
        MeshName,
    }

    /// <summary>
    /// シーンの取り込みで作るメッシュ資産の名前を決める(1 回の取り込みにつき 1 個。ジオメトリ 1 つ = 資産 1 つ)。
    /// ノードの名前はインポータ(外部ツール)が一意にしてあるが、メッシュの名前はソースのままなので、同じ名前の別のジオメトリには
    /// <c>_2</c>, <c>_3</c> … を付ける(ファイル名の衝突 = 別の資産への上書きを起こさない)。
    /// </summary>
    public sealed class SceneMeshAssetNames
    {
        private readonly SceneMeshAssetNaming _naming;
        // 資産名(ファイル名として比べるので大文字小文字を区別しない)→ その名前を取ったジオメトリ。
        private readonly Dictionary<string, string> _geometryByName = new(StringComparer.OrdinalIgnoreCase);

        public SceneMeshAssetNames(SceneMeshAssetNaming naming)
        {
            _naming = naming;
        }

        /// <summary>
        /// <paramref name="node"/> のジオメトリの資産名(拡張子なし・ファイル名に使える形へ直す前)。同じジオメトリに 2 回呼ばない
        /// (呼び出し側がジオメトリごとに 1 回だけ組み立てる)。
        /// </summary>
        public string Resolve(FbxSceneNode node)
        {
            string geometry = node.Geometry?.File ?? string.Empty;
            if (_naming != SceneMeshAssetNaming.MeshName || string.IsNullOrWhiteSpace(node.MeshName))
            {
                // ノードの名前(従来どおり)。メッシュ名で付けた別のジオメトリと衝突しうるので、同じ表に記録して避ける。
                return Reserve(node.Name, geometry);
            }
            return Reserve(node.MeshName, geometry);
        }

        private string Reserve(string baseName, string geometry)
        {
            string name = baseName;
            for (int suffix = 2; _geometryByName.TryGetValue(name, out string? owner) && !string.Equals(owner, geometry, StringComparison.Ordinal); ++suffix)
            {
                name = baseName + "_" + suffix.ToString(System.Globalization.CultureInfo.InvariantCulture);
            }
            _geometryByName[name] = geometry;
            return name;
        }
    }
}
