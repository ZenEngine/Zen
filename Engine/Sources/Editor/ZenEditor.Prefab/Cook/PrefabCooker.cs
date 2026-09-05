using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab.Cook
{
    /// <summary>
    /// Prefab を cook する: **ネストと上書きを解決したフラットなエンティティ列** → タグ付きバイナリ。
    ///
    /// <para>
    /// 解決(マージ)は C# 側(<see cref="PrefabMerger"/>)、**形式の変換はネイティブ**
    /// (<c>Zen-PrefabCookHost.dll</c>)。cooked の意味論の真実は C++ の TypeInfo ただ 1 つなので、
    /// C# でタグ付き形式を書かない(書くと二つ目の真実になる)。UI レイアウトと同じ規則。
    /// </para>
    ///
    /// <para>参照関係の扱いが要点:</para>
    /// <list type="bullet">
    /// <item><b>Imports / Dependencies</b>(mesh/material 等): cooked は **Guid を焼く**だけ。ヘッダの Imports に
    /// 宣言すると、ランタイムの汎用ローダが被参照アセットを自動ロードし、ホットリロードの逆引き
    /// (<c>DetachDependents</c>)も効く。cook-on-resolve は <see cref="AssetCookResult.Dependencies"/> を辿って
    /// 依存の <c>RegisterAssetPath</c> を**先に**送る</item>
    /// <item><b>焼き込み(ネストした Prefab)</b>: cooked は**中身を焼き込む**。cook 中に
    /// <see cref="AssetCookContext.OpenDependencySource"/> で自動記録され(手動申告なし)、
    /// 内側の編集はマニフェストの依存ハッシュ照合で再 cook を誘発する</item>
    /// </list>
    /// </summary>
    public sealed class PrefabCooker : AssetCooker<PrefabAsset>
    {
        private readonly IPrefabSource _source;
        private readonly EntityFactory _entities;

        public PrefabCooker(
            IAssetTypeRegistry types,
            IPrefabSource source,
            EntityFactory entities)
            : base(types)
        {
            _source = source;
            _entities = entities;
        }

        // 変換はネイティブ側 → DLL のリンク閉包のソース内容ハッシュが cook キャッシュの無効化キーになる
        // (コンポーネントにプロパティを足すと全 Prefab が自動で再 cook される)。
        public override string CacheStamp => EngineTools.ToolSourceStamp("Zen-PrefabCookHost.dll");

        public override AssetCookResult Cook(PrefabAsset asset, AssetCookContext context)
        {
            if (!AssetFile.TryReadHeader(context.AssetFilePath, out AssetFileHeader source))
            {
                return AssetCookResult.Fail($"Could not read source header '{context.AssetFilePath}'.");
            }

            // 自分自身を 1 インスタンスとして実体化する = ネストも内部の上書きも解決済みのツリーになる。
            _source.Invalidate(source.AssetId);
            EntityAssetCookCore.RecordNestedPrefabSources(_source, source.AssetId, context); // 焼き込みソースの自動記録(マニフェスト行き)
            ulong next = 0;
            PrefabMergeResult merged = new PrefabMerger(_source, _entities).Materialize(
                new PrefabInstanceRecord
                {
                    InstanceId = 1,
                    PrefabLow = source.AssetId.Low,
                    PrefabHigh = source.AssetId.High,
                },
                () => new EntityId(++next),
                () => new ComponentId(++next));

            return EntityAssetCookCore.CookMerged(merged, source, context, _entities.Registry, "Prefab");
        }
    }
}
