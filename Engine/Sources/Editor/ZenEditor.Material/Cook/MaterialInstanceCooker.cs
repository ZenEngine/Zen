using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Material.Cook
{
    /// <summary>
    /// マテリアルインスタンス(.materialinstance)を cook する。
    ///
    /// <para>
    /// 親チェーン(instance-of-instance 可)を根の <see cref="MaterialAsset"/> まで遡上し
    /// (<see cref="MaterialInstanceChain"/>)、チェーンの override を leaf-wins でマージして、
    /// **根の Guid + 上書きだけ**の product(型 ID は根と同じ 'Zen.Material'・instanceRoot が有効)を書く
    /// (Docs/Design/MaterialInstance.md)。シェーダはコンパイルしない(根のグラフからはレイアウトだけを作り、
    /// 根の表に無い上書きを落とす)。ランタイムは根(Hard import)へ結び付け、根の表・シェーダ・既定ブロックを共有する。
    /// </para>
    /// <para>
    /// override の突き合わせは <b>parameterId(Guid)のみ</b>。表示名は照合に使わないので、親側で
    /// パラメータをリネームしても override は繋がったままで、名前修復のパスは存在しない。
    /// 親に存在しない Guid の override は「孤立」として警告し、無視する(黙って別パラメータへ
    /// 吸い込ませない — 名前キー方式で起きる誤爆をここで構造的に排除している)。
    /// </para>
    /// </summary>
    public sealed class MaterialInstanceCooker : AssetCooker<MaterialInstanceAsset>
    {
        // インスタンス cook の変換閉包は親と同一(同じアセンブリ群・同じ焼き工程・同じ外部ツール)なので、
        // 親の Tool Manifest ハッシュをそのまま使う。独自の版号は持たない(完全統一 = 手動版号廃止)。
        public override string CacheStamp => MaterialCooker.SharedCacheStamp;

        private readonly IAssetTypeRegistry _types;

        public MaterialInstanceCooker(IAssetTypeRegistry types) : base(types) => _types = types;

        public override AssetCookResult Cook(MaterialInstanceAsset asset, AssetCookContext context)
        {
            // 自身の header を先に読む(selfId = チェーンの自己参照/循環検出の起点)。
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader src))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            // 親チェーンを根まで遡上する。**全祖先を OpenDependencySource で開く** =
            // チェーン中のどのアセットを編集してもこの cook が無効化される(Include 依存の自動記録)。
            var serializer = new AssetSerializer(_types);
            if (!MaterialInstanceChain.TryResolve(
                    asset, src.AssetId,
                    id => context.OpenDependencySource(id) is { } path ? serializer.Read(path) : null,
                    out MaterialAsset? parent,
                    out IReadOnlyList<MaterialInstanceAsset> chain,
                    out string? chainError)
                || parent == null)
            {
                return AssetCookResult.Fail(chainError ?? "親マテリアルのチェーンを解決できません。");
            }

            // 根のグラフから**レイアウトだけ**を作る(シェーダはコンパイルしない)。根の表に無い・種別の違う上書きを落とすため。
            // 表は根の cook と同じ関数から作るので、ランタイムで根の product の表と突き合わせても一致する。
            if (!MaterialBake.TryBuildLayout(parent.ToGraph(),
                    out List<ZenEditor.Generated.Cpp.MaterialProductParameterData> parameters,
                    out List<ZenEditor.Generated.Cpp.MaterialProductTextureData> rootTextures,
                    out IReadOnlyList<string> errors))
            {
                return AssetCookResult.Fail(errors.ToArray());
            }
            AssetId root = chain[0].Parent; // 根 → 葉の並びの先頭のインスタンスの親 = 根

            // チェーンの override を leaf-wins でマージし、上書きだけを ID 付きで書く(根の既定値は持たない =
            // 根の既定値を変えても作り直し不要。ランタイムが根に結び付けるときに根の今の既定ブロックへ適用する)。
            MaterialInstanceChain.MergedOverrides merged = MaterialInstanceChain.MergeOverrides(chain);
            var warnings = new List<string>();
            List<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData> values = BuildValueOverrides(merged, parameters, warnings);
            List<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData> textures = BuildTextureOverrides(merged, rootTextures, warnings);

            // プロファイルの上書きは、根が枠番号の欄を持つ(Shading Model = SubsurfaceProfile で有効)ときだけ効く。
            // 欄の無い根に載せるとランタイムが書く場所が無いので、警告して落とす(黙って無視しない)。
            AssetId subsurfaceProfile = merged.SubsurfaceProfile;
            if (subsurfaceProfile.IsValid && !parent.ToGraph().Output.IsSubsurfaceProfileActive)
            {
                warnings.Add("Subsurface Profile の上書きは、親マテリアルの Shading Model が SubsurfaceProfile(Opaque / Masked)のときだけ効きます。上書きを無視しました。");
                subsurfaceProfile = default;
            }

            MaterialBake.WriteInstance(
                context.OutputPath,
                src.AssetId,
                // **産物の型 ID は親と同じ 'Zen.Material'**(ソースの 'Zen.MaterialInstance' ではない)。ランタイムの
                // ResourceManager はこの ID で ResMaterial を立てる(product の instanceRoot が有効 = インスタンス)。
                MaterialAssetTypeId,
                root,
                values,
                textures,
                subsurfaceProfile);
            return AssetCookResult.Ok(warnings.ToArray());
        }

        /// <summary>親と同じ "Zen.Material"(C++ ResMaterial::kTypeId)。</summary>
        private static readonly AssetTypeId MaterialAssetTypeId = AssetTypeId.Hash("Zen.Material");

        /// <summary>
        /// 値の上書きを ID 付きで並べる(根の表に無い ID・種別の違うものは警告して落とす)。
        ///
        /// <para>
        /// kind は厳格に照合する: スカラ override は componentCount==1 のパラメータへ、ベクタ override は
        /// componentCount>=2 へだけ効く。不一致は警告してスキップ — パラメータが別種で作り直され
        /// Guid が再利用された場合に、スカラ値がベクタの X 成分を黙って潰す(あるいはその逆)のを防ぐ。
        /// </para>
        /// </summary>
        private static List<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData> BuildValueOverrides(
            MaterialInstanceChain.MergedOverrides merged,
            List<ZenEditor.Generated.Cpp.MaterialProductParameterData> parameters,
            List<string> warnings)
        {
            Dictionary<Guid, ZenEditor.Generated.Cpp.MaterialProductParameterData> byId = parameters.ToDictionary(p => ToGuid(p.ParameterId));
            var values = new List<ZenEditor.Generated.Cpp.MaterialProductValueOverrideData>();

            foreach (MaterialScalarOverride over in merged.Scalars.Values)
            {
                if (!byId.TryGetValue(over.ParameterId, out ZenEditor.Generated.Cpp.MaterialProductParameterData? entry))
                {
                    warnings.Add(Orphan("スカラ", over.ParameterId, over.ParameterName));
                    continue;
                }
                if (entry.ComponentCount != 1)
                {
                    warnings.Add(KindMismatch("スカラ", over.ParameterId, over.ParameterName, entry.ComponentCount));
                    continue;
                }
                values.Add(new ZenEditor.Generated.Cpp.MaterialProductValueOverrideData
                {
                    ParameterId = entry.ParameterId,
                    ComponentCount = 1,
                    X = over.Value,
                });
            }

            foreach (MaterialVectorOverride over in merged.Vectors.Values)
            {
                if (!byId.TryGetValue(over.ParameterId, out ZenEditor.Generated.Cpp.MaterialProductParameterData? entry))
                {
                    warnings.Add(Orphan("ベクタ", over.ParameterId, over.ParameterName));
                    continue;
                }
                if (entry.ComponentCount < 2)
                {
                    warnings.Add(KindMismatch("ベクタ", over.ParameterId, over.ParameterName, entry.ComponentCount));
                    continue;
                }
                values.Add(new ZenEditor.Generated.Cpp.MaterialProductValueOverrideData
                {
                    ParameterId = entry.ParameterId,
                    ComponentCount = (byte)entry.ComponentCount, // 使う成分数は根の表のまま(ランタイムが同じ数を照合する)
                    X = over.Value.R,
                    Y = over.Value.G,
                    Z = over.Value.B,
                    W = over.Value.A,
                });
            }
            return values;
        }

        /// <summary>
        /// テクスチャの上書きを ID 付きで並べる(根の表に無い ID は警告して落とす)。行がある = 上書き(無効 Guid = 明示的な解除)、
        /// 行が無い = 根の値を継承。
        /// </summary>
        private static List<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData> BuildTextureOverrides(
            MaterialInstanceChain.MergedOverrides merged,
            List<ZenEditor.Generated.Cpp.MaterialProductTextureData> rootTextures,
            List<string> warnings)
        {
            var textures = new List<ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData>();
            foreach (MaterialTextureOverride over in merged.Textures.Values)
            {
                ZenEditor.Generated.Cpp.MaterialProductTextureData? slot = rootTextures.Find(t => ToGuid(t.ParameterId) == over.ParameterId);
                if (slot == null)
                {
                    warnings.Add(Orphan("テクスチャ", over.ParameterId, over.ParameterName));
                    continue;
                }
                textures.Add(new ZenEditor.Generated.Cpp.MaterialProductTextureOverrideData
                {
                    ParameterId = slot.ParameterId,
                    Texture = (AssetId)over.Texture,
                });
            }
            return textures;
        }

        // 親に無い Guid = パラメータが削除された(あるいは作り直された)。名前で拾い直すと別物へ
        // 誤って繋がるので、繋がずに可視化する(エディタ側で「孤立した override」として扱う)。
        private static string Orphan(string kind, Guid id, string name) =>
            $"{kind} override '{name}'({id:D})に対応するパラメータが親マテリアルにありません(無視しました)。";

        // Guid は一致するが種別が違う = パラメータが別種で作り直された(Guid 再利用)。黙って部分適用しない。
        private static string KindMismatch(string kind, Guid id, string name, uint componentCount) =>
            $"{kind} override '{name}'({id:D})の対象パラメータは成分数 {componentCount} で、種別が一致しません(無視しました)。";

        private static Guid ToGuid(AssetId id)
        {
            Span<byte> bytes = stackalloc byte[16];
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[..8], id.Low);
            BinaryPrimitives.WriteUInt64LittleEndian(bytes[8..], id.High);
            return new Guid(bytes);
        }
    }
}
