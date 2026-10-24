using System;
using System.Collections.Generic;
using ZenEditor.Core.Assets;

namespace ZenEditor.Material
{
    /// <summary>
    /// マテリアルインスタンスの親チェーン解決(instance-of-instance 対応)。
    /// cooker(チェーン全員を source 依存として開く)とエディタ UI(実効パラメータ表示)の両方が使う
    /// **単一の遡上/マージ規則** — 2 箇所で別実装すると leaf-wins の解釈がズレるのでここに集約する。
    /// </summary>
    public static class MaterialInstanceChain
    {
        /// <summary>遡上の上限。実用のネストは 2〜3 段で、これを超えるのは循環かデータ破損。</summary>
        public const int MaxDepth = 16;

        /// <summary>
        /// leaf から親を遡上し、根の <see cref="MaterialAsset"/> と、根に近い順のインスタンス列
        /// (末尾が leaf)を返す。失敗条件: 親未設定/解決不能/型不正/循環/深さ超過。
        /// </summary>
        /// <param name="leaf">解決の起点(チェーンの末端)。</param>
        /// <param name="selfId">leaf 自身の AssetId(自己参照/循環検出用。source ヘッダから読む)。</param>
        /// <param name="loadAsset">
        /// AssetId → デシリアライズ済みアセット。cooker は <c>OpenDependencySource</c>+serializer を包んで
        /// **チェーン全員を source 依存化**する(どの祖先を編集しても cook が無効化される)。
        /// UI は自分のアセットロードサービスを包む。
        /// </param>
        public static bool TryResolve(
            MaterialInstanceAsset leaf,
            AssetId selfId,
            Func<AssetId, object?> loadAsset,
            out MaterialAsset? root,
            out IReadOnlyList<MaterialInstanceAsset> chainRootToLeaf,
            out string? error)
        {
            root = null;
            error = null;

            var chain = new List<MaterialInstanceAsset> { leaf };
            var visited = new HashSet<AssetId>();
            if (selfId.IsValid)
            {
                visited.Add(selfId);
            }

            AssetId parentId = leaf.Parent;
            MaterialInstanceAsset current = leaf;
            while (true)
            {
                if (!parentId.IsValid)
                {
                    error = ReferenceEquals(current, leaf)
                        ? "Material instance に親マテリアルが設定されていません。"
                        : $"チェーン中のインスタンス '{parentId}' に親マテリアルが設定されていません。";
                    break;
                }
                if (!visited.Add(parentId))
                {
                    error = $"親マテリアルのチェーンが循環しています('{parentId}')。";
                    break;
                }
                if (chain.Count > MaxDepth)
                {
                    error = $"親マテリアルのチェーンが深すぎます(上限 {MaxDepth})。";
                    break;
                }

                object? loaded = loadAsset(parentId);
                switch (loaded)
                {
                    case MaterialAsset material:
                        root = material;
                        chain.Reverse(); // 収集は leaf→根方向なので、根に近い順へ
                        chainRootToLeaf = chain;
                        return true;
                    case MaterialInstanceAsset instance:
                        chain.Add(instance);
                        current = instance;
                        parentId = instance.Parent;
                        continue;
                    case null:
                        error = $"親マテリアル '{parentId}' のソースが解決できません。";
                        break;
                    default:
                        error = $"親 '{parentId}' は Material / Material Instance ではありません({loaded.GetType().Name})。";
                        break;
                }
                break;
            }

            chainRootToLeaf = Array.Empty<MaterialInstanceAsset>();
            return false;
        }

        /// <summary>マージ済み override(キー=ParameterId)。root→leaf の順次適用と等価(leaf が勝つ)。</summary>
        public sealed class MergedOverrides
        {
            public Dictionary<Guid, MaterialScalarOverride> Scalars { get; } = new();
            public Dictionary<Guid, MaterialVectorOverride> Vectors { get; } = new();
            public Dictionary<Guid, MaterialTextureOverride> Textures { get; } = new();

            /// <summary>サブサーフェスのプロファイルの上書き(無効 = チェーンの誰も上書きしていない = 根の指定のまま)。</summary>
            public AssetId SubsurfaceProfile { get; set; }
        }

        /// <summary>
        /// チェーン(根に近い順)の override を leaf-wins でマージする。kind ごとに独立なので、
        /// 祖先のスカラ override と leaf のベクタ override が同じ Guid を指す場合は両方残る
        /// (どちらを効かせるかは cooker の kind 照合が決める)。
        /// </summary>
        public static MergedOverrides MergeOverrides(IReadOnlyList<MaterialInstanceAsset> chainRootToLeaf)
        {
            var merged = new MergedOverrides();
            foreach (MaterialInstanceAsset instance in chainRootToLeaf)
            {
                foreach (MaterialScalarOverride over in instance.ScalarOverrides)
                {
                    merged.Scalars[over.ParameterId] = over;
                }
                foreach (MaterialVectorOverride over in instance.VectorOverrides)
                {
                    merged.Vectors[over.ParameterId] = over;
                }
                foreach (MaterialTextureOverride over in instance.TextureOverrides)
                {
                    merged.Textures[over.ParameterId] = over;
                }
                // プロファイル: 有効な参照だけが上書き(無効 = 親の指定を引き継ぐ)。葉に近いほど後に来るので葉が勝つ。
                if (instance.SubsurfaceProfile.Value.IsValid)
                {
                    merged.SubsurfaceProfile = instance.SubsurfaceProfile.Value;
                }
            }
            return merged;
        }
    }
}
