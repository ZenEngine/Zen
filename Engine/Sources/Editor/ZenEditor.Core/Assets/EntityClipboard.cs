using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// シーンのエンティティのコピー&ペースト(<c>Docs/Design/EntityReference.md</c> §4「コピー&ペースト」)。
    ///
    /// <para>
    /// **コピーの時点の写し**をクリップボードへ置く: 選択を一時ドキュメント(レベル)へ写し(<see cref="EntityDuplication.CopyInto"/>。
    /// Prefab の配置は配置の記録ごと)、保存と同じ直列化(派生を除いた木 + 拡張のブロブ)をテキストにする。コピーの後で原本を
    /// 編集 / 削除しても、貼るのはコピーした時点のもの。
    /// </para>
    /// <para>
    /// 貼り付けは写しを一時ドキュメントへ読み戻し、写し先へもう一度写す(id と InstanceId は写し先の採番。1 操作 = 1 Undo。
    /// 写し先への変更は <see cref="CreateEntity"/> の列なので SceneSync がランタイムへ Spawn する)。
    /// </para>
    /// <para>
    /// オブジェクト参照: 写す集合の中を指す参照は写した側の個体へ付け替える。集合の外を指す参照は、コピーの時点で
    /// **目印**(到達しない InstanceId <see cref="OutsideMarker"/> を前置)を付けておき、貼り付けで
    /// 同じドキュメントならそのまま(目印を外す)・別のドキュメントなら空にする(相手が居ない。別のドキュメントの id に
    /// 偶然一致する事故を防ぐ)。目印は、一時ドキュメントの中の個体の identity と外の参照を取り違えないためでもある。
    /// </para>
    /// </summary>
    public static class EntityClipboard
    {
        /// <summary>クリップボードのテキストの 1 行目(形式と版)。</summary>
        public const string Header = "ZEN-ENTITIES/1";

        /// <summary>集合の外を指す参照に前置する目印(実在する InstanceId は 1 から振るので到達しない)。</summary>
        public const ulong OutsideMarker = ulong.MaxValue;

        /// <summary>
        /// <paramref name="selection"/>(子も選ばれていれば親だけ)をクリップボード用のテキストにする。写せる個体が無ければ null
        /// (インスタンスの中の個体だけを選んだ等。<paramref name="skipped"/> = 見送った数)。
        /// </summary>
        public static string? Copy(EntityDocument source, IReadOnlyList<Entity> selection, EntityFactory factory, out int skipped)
        {
            var scratch = new LevelAsset { Name = "Clipboard" };
            scratch.BindSchema(factory.Registry);
            var scratchDocument = new EntityDocument(scratch, new UndoRedoHistory(), source.Extensions);
            try
            {
                EntityDuplication.Result result = EntityDuplication.CopyInto(
                    source, source.TopMost(selection).ToList(), scratchDocument, EntityId.None, 0,
                    factory.Registry, MarkOutside, "Copy");
                skipped = result.SkippedDerived;
                if (result.Duplicates.Count == 0)
                {
                    return null;
                }
                scratchDocument.Session.PrepareForSave(); // 拡張のブロブ(配置の記録)を作らせる。直列化は派生を除く
                byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(scratch);
                return $"{Header}\n{SourceKey(source)}\n{result.Duplicates.Count}\n{Convert.ToBase64String(bytes)}";
            }
            finally
            {
                scratchDocument.ReleaseExtensions();
            }
        }

        /// <summary>テキストがこの形式か(貼り付けコマンドの可否)。</summary>
        public static bool IsPayload(string? text) =>
            text != null && text.StartsWith(Header + "\n", StringComparison.Ordinal);

        /// <summary>
        /// クリップボードのテキストを <paramref name="target"/> の <paramref name="parent"/> の <paramref name="index"/> 番目から貼る。
        /// 形式が違う / 壊れていれば null。読み戻せなかった個体(コピーの後で Prefab が消えた等)は
        /// <see cref="EntityDuplication.Result.SkippedDerived"/> に数える(黙って欠けさせない)。
        /// </summary>
        public static EntityDuplication.Result? Paste(
            EntityDocument target, string text, EntityId parent, int index, EntityFactory factory)
        {
            if (!TryParse(text, out string sourceKey, out int copiedCount, out byte[] bytes))
            {
                return null;
            }
            LevelAsset scratch;
            try
            {
                scratch = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            }
            catch (Exception)
            {
                return null; // 壊れたテキスト(別の版 / 途中で切れた)は貼らない
            }
            scratch.BindSchema(factory.Registry);
            EntityAssetPersistence.Hydrate(scratch, factory);
            var scratchDocument = new EntityDocument(scratch, new UndoRedoHistory(), target.Extensions);
            try
            {
                bool sameDocument = string.Equals(sourceKey, SourceKey(target), StringComparison.Ordinal);
                // 読み戻しで欠けたルート(Prefab が読めない配置は実体化されない)。
                int lost = Math.Max(0, copiedCount - scratch.Entities.Count);
                if (scratch.Entities.Count == 0)
                {
                    return new EntityDuplication.Result(Array.Empty<Entity>(), lost);
                }
                EntityDuplication.Result result = EntityDuplication.CopyInto(
                    scratchDocument, scratch.Entities.ToList(), target, parent, index, factory.Registry,
                    reference => UnmarkOutside(reference, sameDocument),
                    scratch.Entities.Count > 1 ? $"Paste {scratch.Entities.Count} Entities" : "Paste Entity");
                return lost > 0 ? result with { SkippedDerived = result.SkippedDerived + lost } : result;
            }
            finally
            {
                scratchDocument.ReleaseExtensions();
            }
        }

        private static SceneObjectRef MarkOutside(SceneObjectRef reference) =>
            reference.IsValid ? reference.Prepend(new[] { OutsideMarker }) : reference;

        private static SceneObjectRef UnmarkOutside(SceneObjectRef reference, bool sameDocument)
        {
            if (!reference.IsValid || reference.Instances.Count == 0 || reference.Instances[0] != OutsideMarker)
            {
                return reference;
            }
            if (!sameDocument)
            {
                return SceneObjectRef.None;
            }
            ulong[] rest = reference.Instances.Skip(1).ToArray();
            return reference.IsComponent
                ? SceneObjectRef.ForComponent(rest, reference.Component)
                : new SceneObjectRef(rest, reference.Entity);
        }

        // 「同じドキュメントか」の鍵。保存済みならアセット id(開き直しても同じ)、未保存ならこのドキュメントのセッション。
        private static string SourceKey(EntityDocument document) =>
            document.AssetId.IsValid ? $"asset:{document.AssetId}" : $"session:{document.SessionKey}";

        private static bool TryParse(string text, out string sourceKey, out int copiedCount, out byte[] bytes)
        {
            sourceKey = string.Empty;
            copiedCount = 0;
            bytes = Array.Empty<byte>();
            if (!IsPayload(text))
            {
                return false;
            }
            string[] lines = text.Split('\n');
            if (lines.Length < 4 || !int.TryParse(lines[2].Trim(), out copiedCount) || copiedCount < 0)
            {
                return false;
            }
            sourceKey = lines[1].Trim();
            try
            {
                bytes = Convert.FromBase64String(lines[3].Trim());
            }
            catch (FormatException)
            {
                return false;
            }
            return bytes.Length > 0;
        }
    }
}
