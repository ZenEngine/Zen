using ZenEditor.Core.Serialization;
using System;
using System.Collections.Generic;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ドキュメント(レベル/Prefab)へモジュールが載せる不透明なデータ。Core は <see cref="Kind"/> で
    /// 索くだけで、<see cref="Data"/> の中身を解釈しない(依存は下向きのみ = Core は Prefab を知らない)。
    /// </summary>
    public sealed class DocumentExtensionRecord
    {
        /// <summary>拡張の識別子(所有モジュールが決める。例: "prefab")。</summary>
        [ZnProperty] public string Kind { get; set; } = string.Empty;

        /// <summary>不透明なペイロード。ZTBS で書けばリファレンスビューアが中の AssetId も拾える。</summary>
        [ZnProperty] public byte[] Data { get; set; } = Array.Empty<byte>();
    }

    /// <summary>
    /// ドキュメントの拡張(モジュールが所有するデータと、そこから作る**派生エンティティ**)。
    ///
    /// <para>規約:</para>
    /// <list type="bullet">
    /// <item><see cref="Hydrate"/> は読込時に呼ばれ、自分のブロブから派生エンティティを実体化する
    /// (生成した Entity/Component には <c>DerivedFrom</c> を必ず立てる)。呼び出しは
    /// **ID seed の後・索引再構築の前**(seed されていない allocator は永続 ID と衝突する)。</item>
    /// <item><see cref="Capture"/> は保存の直前(<see cref="IAssetSession.PrepareForSave"/>)に呼ばれ、
    /// 派生ツリーの現状から自分のブロブを作り直す。**この後に永続化が派生を除外する**ので、ここで
    /// 退避しそこねた編集は消える。</item>
    /// </list>
    /// </summary>
    public interface IEntityDocumentExtension
    {
        /// <summary>この拡張が所有するブロブの識別子。</summary>
        string Kind { get; }

        /// <summary>ブロブから派生エンティティを実体化する(ブロブが無ければ <paramref name="data"/> は null)。</summary>
        void Hydrate(EntityDocument document, byte[]? data);

        /// <summary>現在の派生ツリーからブロブを作り直す(null/空を返すとブロブは書かれない)。</summary>
        byte[]? Capture(EntityDocument document);

        /// <summary>
        /// この個体を「削除する」ことの意味を拡張が決めるなら、その変更列(1 操作ぶん)。関与しなければ null =
        /// 通常の <see cref="DeleteEntity"/>。例: Prefab の配置ルートは派生ツリーの削除 + 配置レコードの登録解除
        /// (DeleteEntity だけだとレコードが「ルートを削除した上書き」として残り、保存に参照が焼き付く)。
        /// 呼び出しは <see cref="EntityDocument.DeleteChangesFor"/>。削除の入口(Outliner / Prefab エディタ /
        /// グローバル Delete)はすべてそこを通し、個別に DeleteEntity を組み立てない。
        /// </summary>
        IReadOnlyList<ISceneChange>? DeleteChanges(EntityDocument document, Entity entity) => null;

        /// <summary>
        /// <paramref name="source"/> の個体を <paramref name="target"/> へ写す(複製 / コピー&ペースト)ことの意味を拡張が決めるなら、
        /// その結果(<paramref name="target"/> へ当てる 1 操作ぶんの変更列 + 写した側のルート)。同じドキュメントなら複製。
        /// 関与しなければ null(派生でない個体は <see cref="EntityDuplication"/> が木を写す)。例: Prefab の配置ルートは
        /// 配置の記録を新しいインスタンスとして写して実体化する(派生個体の木だけを写すと保存されない個体ができる)。
        /// 写した側は <paramref name="parent"/> の <paramref name="index"/> 番目に挿す。変更列はまだ適用しない
        /// (呼び出し側が他の個体とまとめて 1 Undo で適用する)。呼び出しは <see cref="EntityDocument.CopyFrom"/>。
        /// 拡張は **両方のドキュメントに同じインスタンスとして載っている**こと(原本の状態を読むため)。
        /// </summary>
        DuplicatedSubtree? CopyInto(EntityDocument source, Entity entity, EntityDocument target, EntityId parent, int index) => null;

        /// <summary>このドキュメントを使い終えた(一時ドキュメント = クリップボード等)。拡張が抱えた状態を捨てる。</summary>
        void Release(EntityDocument document)
        {
        }
    }

    /// <summary>
    /// 拡張が作った複製(<see cref="IEntityDocumentExtension.CopyInto"/>)。<see cref="Pairs"/> / <see cref="ComponentPairs"/> =
    /// 原本の個体 → 複製側の個体(部分木の全個体。オブジェクト参照の付け替え表を作るのに使う)。コンポーネントは並び順では
    /// なく拡張が同一性で対にする(再実体化で並びが原本と変わり得る)。
    /// </summary>
    /// <para>
    /// <see cref="RewriteReferences"/> = 写した側の値のうち**原本から来た値**(上書き・インスタンス側で追加した個体)の中の参照へ
    /// 付け替えを掛ける口。テンプレート由来の値は実体化の時点で写し先の番号になっている(付け替えの対象ではない = 原本の identity と
    /// 取り違えない)ので、どの値に掛けるかは拡張が決める。
    /// </para>
    public sealed record DuplicatedSubtree(
        IReadOnlyList<ISceneChange> Changes, Entity Root,
        IReadOnlyList<(Entity Source, Entity Clone)> Pairs,
        IReadOnlyList<(ComponentInstance Source, ComponentInstance Clone)> ComponentPairs,
        Action<Func<SceneObjectRef, SceneObjectRef>> RewriteReferences);
}
