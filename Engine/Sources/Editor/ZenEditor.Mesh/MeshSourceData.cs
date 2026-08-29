using System;
using System.Collections.Generic;
using System.IO;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// メッシュソース(ZMGI bulk)の**型付き正面玄関**(AssetSystemV2_BulkApi.md 案 A2: 領域別ラッパー)。
    /// ストレージ(<c>Geometry</c> / <c>GeometryLods</c> の <see cref="AssetBulkData"/>)と要約
    /// (<c>Summary</c> / <c>GeometryHash</c>)はアセット側の直列化プロパティに置いたまま
    /// (bulk 行 0 = LOD0 の C++ 契約と BulkNames を変えない= wire 不変)、このクラスが
    /// 「読み=ビュー(呼び手所有)/ 書き=ビルダー → 要約とハッシュを同時更新」を一手に引き受ける。
    /// <para>寿命規約: <see cref="Load"/> はキャッシュしない(L1 呼び手所有)。bulk 側のキャッシュも
    /// ロード前の状態へ戻す(統計や一回きりの読みで数 MB を常駐させない)。</para>
    /// </summary>
    public sealed class MeshSourceData
    {
        private readonly StaticMeshAsset _asset;

        internal MeshSourceData(StaticMeshAsset asset) => _asset = asset;

        /// <summary>要約(bulk を開かずに読める)。空なら <see cref="EnsureSummary"/> で bulk から一度だけ計算できる。</summary>
        public MeshSummary Summary => _asset.Summary;

        /// <summary>bulk 内容の ContentHash(小文字 hex 64 桁)。空 = 旧アセット(未計算)。</summary>
        public string Hash => _asset.GeometryHash;

        public bool HasGeometry => _asset.Geometry != null;

        public ulong RawSize => _asset.Geometry?.RawSize ?? 0;

        /// <summary>
        /// ジオメトリを読んでビューを返す(呼び手所有。<paramref name="bytes"/> の寿命 = ビューの寿命)。
        /// 壊れた/版違いの bulk は <see cref="InvalidDataException"/>(fail-loud。理由付き)。
        /// </summary>
        public MeshGeometryView Load(out byte[] bytes)
        {
            AssetBulkData bulk = _asset.Geometry ?? throw new InvalidOperationException("StaticMeshAsset に Geometry bulk がありません");
            bool wasLoaded = bulk.IsLoaded;
            bytes = bulk.Load();
            if (!wasLoaded)
            {
                bulk.Unload(); // 呼び手所有: bulk 側のキャッシュは残さない
            }
            if (!MeshGeometryView.TryParse(bytes, out MeshGeometryView view, out string error))
            {
                throw new InvalidDataException($"{_asset.Name}: {error}");
            }
            return view;
        }

        /// <summary>
        /// ジオメトリを差し替える(import 由来の操作用)。bulk・要約・ハッシュを同時に更新する。
        /// 描画の真実は cook 側なので、反映は保存 → 再 cook の既存経路。
        /// </summary>
        public void Replace(MeshGeometryBuilder builder)
        {
            byte[] encoded = builder.Encode();
            _asset.Geometry = new AssetBulkData(encoded);
            RefreshFromBytes(_asset, encoded);
        }

        /// <summary>要約が空(旧アセット)なら bulk から一度だけ計算する(保存すれば永続化される)。</summary>
        public bool EnsureSummary()
        {
            if (!_asset.Summary.IsEmpty || _asset.Geometry == null)
            {
                return !_asset.Summary.IsEmpty;
            }
            byte[] bytes;
            try
            {
                Load(out bytes);
            }
            catch (Exception e) when (e is IOException or InvalidDataException or InvalidOperationException)
            {
                return false;
            }
            RefreshFromBytes(_asset, bytes);
            return true;
        }

        // ===== import 経路の共通更新(MeshSourceComposer が保存前に呼ぶ)=====

        /// <summary>
        /// bulk から要約とハッシュを再計算する(static / skinned 両対応。skinned は LOD 行も含める)。
        /// 壊れた bulk は <see cref="InvalidDataException"/>(import 失敗として表面化させる)。
        /// </summary>
        public static void Refresh(Asset asset)
        {
            switch (asset)
            {
                case StaticMeshAsset sm when sm.Geometry != null:
                    RefreshFromBytes(sm, sm.Geometry.Load());
                    break;
                case SkinnedMeshAsset sk when sk.Geometry != null:
                {
                    var summary = new MeshSummary();
                    MeshGeometryView lod0 = ParseOrThrow(sk.Name, sk.Geometry.Load());
                    summary.Lods.Add(MeshSummary.LodOf(lod0));
                    summary.SetBounds(lod0);
                    foreach (AssetBulkData lod in sk.GeometryLods)
                    {
                        summary.Lods.Add(MeshSummary.LodOf(ParseOrThrow(sk.Name, lod.Load())));
                    }
                    sk.Summary = summary;
                    sk.GeometryHash = HashHex(sk.Geometry.Load());
                    break;
                }
            }
        }

        private static void RefreshFromBytes(StaticMeshAsset asset, byte[] bytes)
        {
            MeshGeometryView view = ParseOrThrow(asset.Name, bytes);
            var summary = new MeshSummary();
            summary.Lods.Add(MeshSummary.LodOf(view));
            summary.SetBounds(view);
            asset.Summary = summary;
            asset.GeometryHash = HashHex(bytes);
        }

        private static MeshGeometryView ParseOrThrow(string name, byte[] bytes)
        {
            if (!MeshGeometryView.TryParse(bytes, out MeshGeometryView view, out string error))
            {
                throw new InvalidDataException($"{name}: {error}");
            }
            return view;
        }

        /// <summary>ContentHash(CAS と同じ関数)を小文字 hex で。</summary>
        public static string HashHex(ReadOnlySpan<byte> bytes)
        {
            ContentHash hash = AssetCas.HashOf(bytes);
            Span<byte> raw = stackalloc byte[ContentHash.Size];
            hash.WriteTo(raw);
            return Convert.ToHexString(raw).ToLowerInvariant();
        }
    }
}
