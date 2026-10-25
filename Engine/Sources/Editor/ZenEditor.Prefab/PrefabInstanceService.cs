using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// テンプレート(Prefab)の変更を、開いているドキュメントの配置済みインスタンスへ**即座に伝播**する。
    /// レベルを開き直す必要はない。起点は 2 つ:
    /// <list type="bullet">
    /// <item>**編集の確定**(<see cref="NotifyTemplateEdited"/>): Prefab エディタでの値/構造の確定。保存を待たない</item>
    /// <item>**保存**(<see cref="IAssetManager.Saved"/>): エディタを開いていない経路(外部書き換え・一括処理)も拾う</item>
    /// </list>
    ///
    /// <para>
    /// 伝播でレベルは **dirty にならない**(レベルが保存しているのは参照 + 上書きだけで、それは変わっていない)。
    /// 変更は <see cref="EntityDocument.ApplyDerivedChanges"/> 経由なので Undo にも積まれず、Outliner と
    /// SceneSync(= ランタイム)へは通常どおり流れる。
    /// </para>
    /// </summary>
    public sealed class PrefabInstanceService
    {
        private readonly IAssetManager _assets;
        private readonly ISceneService _scene;
        private readonly PrefabLevelExtension _prefabs;
        private readonly IPrefabSource _source;

        public PrefabInstanceService(
            IAssetManager assets, ISceneService scene, PrefabLevelExtension prefabs, IPrefabSource source)
        {
            _assets = assets;
            _scene = scene;
            _prefabs = prefabs;
            _source = source;
            _assets.Saved += OnAssetSaved;
            _scene.Edited += OnSceneEdited;
        }

        private bool _refreshQueued;

        // 削除されていた派生個体が Undo/Redo で戻ってきたら、削除中に届かなかったテンプレート更新を追い付かせる。
        // **通知の配信が終わってから**行う: ここで直接適用すると派生変更のバッチが入れ子で発行され、後ろに並ぶ購読者
        // (SceneSync 等)には「復元」より先に「復元された個体への変更」が届く。
        private void OnSceneEdited(SceneChangeBatch batch)
        {
            if (batch.FromDerived || !batch.Inverted && !batch.Changes.Any(change => change.Kind == SceneChangeKind.Created))
            {
                return; // 個体が(再)出現しない編集
            }
            if (System.Threading.SynchronizationContext.Current is not { } context)
            {
                RefreshRestored(); // UI ループ無し(ヘッドレス)。呼び出し側が配信の外で呼ぶ想定
                return;
            }
            if (!_refreshQueued)
            {
                _refreshQueued = true;
                context.Post(_ =>
                {
                    _refreshQueued = false;
                    RefreshRestored();
                }, null);
            }
        }

        private void RefreshRestored()
        {
            if (_scene.ActiveDocument is { } document)
            {
                _prefabs.RefreshRestored(document);
            }
        }

        /// <summary>
        /// Prefab エディタで編集が**確定**した(値の確定・構造変更・Undo/Redo)。未保存のままインスタンスへ反映する。
        /// 渡すのは編集中の実体そのもので、ここで**その時点の永続形へ固定**して載せる ── 実体を直接載せると
        /// マージのたびに全体を Capture し直すうえ、ドラッグ途中の値まで漏れる。
        ///
        /// <para>
        /// **エディタを閉じても外さない**: 未保存の編集は閉じても捨てられない(アセットは <see cref="IAssetManager"/> の
        /// キャッシュに編集済みのまま残り、dirty バッジも立ったまま。開き直せば続きから、保存すればそのまま書かれる)。
        /// ここで保存済みの内容へ戻すと、メモリ上のテンプレートとインスタンスの表示が食い違う。外すのは保存時だけ。
        /// </para>
        /// </summary>
        public void NotifyTemplateEdited(PrefabAsset template, TypeRegistry schema)
        {
            if (!template.AssetId.IsValid)
            {
                return; // 未保存の新規(id 無し)はどのインスタンスからも参照されていない
            }
            _source.SetLive(template.AssetId, new PrefabAsset
            {
                Name = template.Name,
                Persisted = EntityAssetPersistence.Capture(template, schema),
                Extensions = new List<DocumentExtensionRecord>(template.Extensions),
            });
            Propagate(template.AssetId);
        }

        /// <summary>
        /// <see cref="NotifyTemplateEdited(PrefabAsset, TypeRegistry)"/> のドキュメント版。Prefab エディタはこちらを呼ぶ。
        /// テンプレートの中のネスト Prefab(拡張ブロブ)は派生個体として木に展開されていて、その上書きは保存時の
        /// Capture でしかブロブへ戻らない。ここで <see cref="IAssetSession.PrepareForSave"/>(= 拡張の Capture)を
        /// 先に走らせ、ネストの上書きも含めた**今の永続形**をライブに載せる。
        /// </summary>
        public void NotifyTemplateEdited(EntityDocument document, TypeRegistry schema)
        {
            if (document.Asset is not PrefabAsset template)
            {
                return;
            }
            document.Session.PrepareForSave();
            NotifyTemplateEdited(template, schema);
        }

        // 伝播先はアクティブシーンだけでなく、開いている Prefab エディタのドキュメント(ネスト Prefab を含む)も。
        // 追跡は明示(Track/Untrack)。Prefab エディタは開いたときに登録し、閉じたときに外す。
        private readonly List<EntityDocument> _tracked = new();

        /// <summary>伝播の対象にドキュメントを加える(Prefab エディタの窓。閉じたら <see cref="Untrack"/>)。</summary>
        public void Track(EntityDocument document)
        {
            if (!_tracked.Contains(document))
            {
                _tracked.Add(document);
            }
        }

        public void Untrack(EntityDocument document) => _tracked.Remove(document);

        private void OnAssetSaved(AssetId id)
        {
            // 保存された = ディスクが真実。編集中スナップショットは外す(次の確定でまた載る)。
            _source.SetLive(id, null);
            Propagate(id);
        }

        private void Propagate(AssetId id)
        {
            // 対象外(テクスチャ等)は、依存表に無いので Propagate 側で即 return される。
            if (_scene.ActiveDocument is { } document)
            {
                _prefabs.Propagate(document, id);
            }
            foreach (EntityDocument tracked in _tracked.ToArray())
            {
                if (!ReferenceEquals(tracked, _scene.ActiveDocument))
                {
                    _prefabs.Propagate(tracked, id);
                }
            }
        }
    }
}
