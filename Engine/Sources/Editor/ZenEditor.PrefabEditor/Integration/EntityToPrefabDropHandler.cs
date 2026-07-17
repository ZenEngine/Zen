using System.Collections.Generic;
using System.Linq;
using System.Threading.Tasks;
using Avalonia.Input;
using ZenEditor.ContentBrowser;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Prefab;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// アウトライナーのエンティティをコンテンツブラウザへドロップ → **Prefab 資産を作り、元の場所を
    /// そのインスタンスへ置き換える**(Unity と同じ挙動)。
    ///
    /// <para>
    /// ContentBrowser は Entity も Prefab も知らない —— <see cref="IContentDropHandler"/> の継ぎ目に
    /// このモジュールが差す(依存は下向きのみ)。
    /// </para>
    ///
    /// <para>
    /// ドラッグのペイロード判定は TreeDataGrid の形式名(文字列定数)だけを見る。対象エンティティは
    /// **選択サービス**から取る(アウトライナーは行を掴んだ時点で選択を更新している)。
    /// </para>
    /// </summary>
    internal sealed class EntityToPrefabDropHandler : IContentDropHandler
    {
        // Avalonia.Controls.Models.TreeDataGrid.DragInfo.DataFormat。文字列なので TreeDataGrid への参照は不要。
        private const string TreeDataGridDragFormat = "TreeDataGridDragInfo";

        private readonly ISelectionService _selection;
        private readonly ISceneService _scene;
        private readonly IUndoService _undo;
        private readonly AssetSerializer _serializer;
        private readonly IContentStore _content;
        private readonly EntityFactory _entities;
        private readonly PrefabSource _source;
        private readonly PrefabLevelExtension _prefabs;

        public EntityToPrefabDropHandler(
            ISelectionService selection,
            ISceneService scene,
            IUndoService undo,
            AssetSerializer serializer,
            IContentStore content,
            EntityFactory entities,
            PrefabSource source,
            PrefabLevelExtension prefabs)
        {
            _selection = selection;
            _scene = scene;
            _undo = undo;
            _serializer = serializer;
            _content = content;
            _entities = entities;
            _source = source;
            _prefabs = prefabs;
        }

        public bool CanAccept(IDataObject data) =>
            data.Contains(TreeDataGridDragFormat)
            && _scene.ActiveDocument != null
            && TopMostSelected().Count > 0;

        public Task<bool> DropAsync(IDataObject data, string targetFolder)
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return Task.FromResult(false);
            }
            IReadOnlyList<Entity> sources = TopMostSelected();
            if (sources.Count == 0)
            {
                return Task.FromResult(false);
            }

            bool any = false;
            // 「1 エンティティ = 1 Prefab 化」をまとめて 1 Undo にする(作成 + 置き換えで複数の変更が出る)。
            using (_undo.BeginScope(sources.Count == 1 ? "Create Prefab" : "Create Prefabs"))
            {
                foreach (Entity source in sources)
                {
                    if (CreatePrefab(document, source, targetFolder))
                    {
                        any = true;
                    }
                }
            }
            return Task.FromResult(any);
        }

        private bool CreatePrefab(EntityDocument document, Entity source, string targetFolder)
        {
            // ① 部分木を複製してテンプレートにする(id は prefab の中で 1 から振り直す)。
            var prefab = new Prefab.PrefabAsset { Name = source.Name };
            prefab.BindSchema(_entities.Registry);

            ulong nextEntity = 0;
            ulong nextComponent = 0;
            Entity template = EntityCloner.Clone(
                source,
                () => new EntityId(++nextEntity),
                () => new ComponentId(++nextComponent));
            prefab.Entities.Add(template);

            // ② 資産として書き出す(id は自分で決める = 直後に配置できる)。
            var assetId = AssetId.New();
            byte[] bytes = _serializer.Write(prefab, assetId, editorMetadata: null);
            string fileName = AssetNaming.Sanitize(source.Name) + AssetFile.Extension;
            if (!_content.TryWriteAsset(targetFolder, fileName, bytes, out string _))
            {
                return false;
            }
            // コンテンツ索引は非同期増分なので、書いた直後の id はまだ引けない。作りたてを直接載せる。
            _source.Prime(assetId, prefab);

            // ③ 元の場所を、その Prefab のインスタンスへ置き換える(Unity と同じ挙動)。
            EntityId parent = document.Index.ParentOf(source.Id);
            IList<Entity> siblings = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                ? parentEntity.Children
                : document.Asset.Entities;
            int index = siblings.IndexOf(source);

            document.ApplyLocalChange(new DeleteEntity(source.Id));
            _prefabs.Instantiate(document, assetId, parent, index < 0 ? siblings.Count : index);
            return true;
        }

        /// <summary>選択のうち「選択済みの祖先を持たない」もの(親子とも選ばれていたら親だけ)。</summary>
        private IReadOnlyList<Entity> TopMostSelected()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return System.Array.Empty<Entity>();
            }
            List<Entity> selected = _selection.Selection.OfType<Entity>().ToList();
            var ids = selected.Select(e => e.Id).ToHashSet();

            return selected.Where(e =>
            {
                for (EntityId parent = document.Index.ParentOf(e.Id);
                     parent.IsValid;
                     parent = document.Index.ParentOf(parent))
                {
                    if (ids.Contains(parent))
                    {
                        return false; // 祖先も選ばれている = 親側だけを Prefab 化する
                    }
                }
                return true;
            }).ToList();
        }
    }
}
