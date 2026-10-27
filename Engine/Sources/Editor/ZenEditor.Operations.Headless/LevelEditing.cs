using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Prefab;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Operations.Headless
{
    /// <summary>World の文書の出どころ(応答の undo / reloaded の段階と <see cref="LevelEdit.IsOpenInEditor"/> を決める)。</summary>
    public enum WorldDocumentSource
    {
        /// <summary>エディタコアが開いている World(<see cref="ISceneService.ActiveDocument"/>)。Undo は本体の履歴。</summary>
        Active,

        /// <summary>Prefab エディタのタブの文書(<see cref="IEntityDocumentRegistry"/>)。Undo はそのタブの履歴。</summary>
        Tab,

        /// <summary>この op のために共有実体から組んだ文書(どこにも開いていない Prefab)。戻す相手がいないので Undo は無い。</summary>
        Shared,
    }

    /// <summary>
    /// 編集のために開いた World(Docs/Design/SceneEditModel.md §4・§5、Operations.md §6f.3)。レベルは常にエディタコアが開いている
    /// <see cref="ISceneService.ActiveDocument"/>、Prefab は開いているタブの文書(無ければ共有実体から組む)= GUI と同じ Undo・dirty・拡張(Prefab の配置)。
    /// ハンドラは <see cref="Apply"/> で変更を当て、<see cref="CommitAsync"/> で確定する。開いてから確定までの間に await しない。
    /// </summary>
    public sealed class LevelEdit
    {
        private readonly LevelEditing _owner;

        internal LevelEdit(LevelEditing owner, EntityDocument document, string virtualPath, bool switchedLevel, WorldDocumentSource source)
        {
            _owner = owner;
            Document = document;
            VirtualPath = virtualPath;
            SwitchedLevel = switchedLevel;
            Source = source;
        }

        /// <summary>編集する文書(開いている World)。</summary>
        public EntityDocument Document { get; }

        public string VirtualPath { get; }

        /// <summary>この op のために開いているレベルを切り替えた(応答に載せる。エディタでは表示中のレベルが変わる)。</summary>
        public bool SwitchedLevel { get; }

        /// <summary>文書の出どころ。</summary>
        public WorldDocumentSource Source { get; }

        /// <summary>エディタが表示している文書へ当てた(開いているレベル・Prefab のタブ)。false = どこにも開いていない Prefab を共有実体から組んで書いた。</summary>
        public bool IsOpenInEditor => Source != WorldDocumentSource.Shared;

        /// <summary>計画した変更を 1 回で当てる(<see cref="EntityEdits.Apply"/>)。消える個体は同じ Undo の中で選択から外す(GUI の削除と同じ)。</summary>
        public void Apply(IReadOnlyList<ISceneChange> changes, string label) => _owner.Apply(Document, changes, label);

        /// <summary>確定する。<paramref name="save"/> = 保存する(しなければ開いている文書に未保存の変更として残る = GUI で編集して保存しないのと同じ)。戻り値 = 保存したか。</summary>
        public Task<bool> CommitAsync(bool save, CancellationToken cancellation = default) => _owner.CommitAsync(this, save, cancellation);
    }

    /// <summary>読むために開いた World(<see cref="LevelEditing.ReadAsync"/>)。<see cref="Document"/> は読むだけ(変更を当てない・確定しない)。</summary>
    public sealed record LevelView(EntityDocument Document, string VirtualPath, bool IsOpenInEditor, bool HasUnloadedExtensions, bool SwitchedLevel);

    /// <summary>
    /// World(レベル / Prefab)を読み書きする op の入口(Operations.md §6f.3)。zen.exe とエディタで同じ 1 つ: レベルは開いていなければ
    /// <see cref="ISceneService.OpenSceneAsync"/> で**開いてから**(エディタでは表示中のレベルを切り替える = UE / Unity の LoadLevel と同じ)その文書へ当てる。
    /// Prefab は <see cref="IEntityDocumentRegistry"/> にあるタブの文書へ、無ければ共有実体(<see cref="IAssetManager"/>)から組んだ文書へ当てて保存する。
    /// ファイルから組んだ別の文書は作らない(ユーザー決定 2026-10-25)。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class LevelEditing(
        ISceneService scenes, IAssetManager assets, IAssetRegistry registry, IContentMount mount, AssetEditGuard guard, ISelectionService selection,
        OperationHostName host,
        IAssetSessionRegistry? sessions = null, IEntityDocumentRegistry? documents = null,
        IEnumerable<IEntityDocumentExtension>? extensions = null, EntityFactory? factory = null,
        PrefabInstanceService? instances = null)
    {
        private static readonly AssetOpenOptions LevelOptions = new()
        {
            Kind = "Level",
            NotFoundHint = "Use `zen assets find <name> --type Level` to look up the level path.",
        };

        private static readonly AssetOpenOptions WorldOptions = new()
        {
            Kind = "World (Level or Prefab)",
            NotFoundHint = "Use `zen assets find <name> --type Level` (or --type Prefab) to look up the path.",
        };

        private static readonly AssetTypeId LevelTypeId = AssetTypeId.Of(typeof(LevelAsset));

        /// <summary>応答の <c>host</c>(zen.exe = headless / エディタ = editor)。</summary>
        public string HostName => host.Value;

        /// <summary>
        /// レベルを編集のために開く。無い・レベルでない・開いている別のレベルに未保存の変更がある・ストローク中・操作の途中(ドラッグ)なら
        /// <see cref="OperationException"/>。
        /// </summary>
        public Task<LevelEdit> OpenAsync(string levelPath, CancellationToken cancellation = default) => OpenAsync(levelPath, levelOnly: true, cancellation);

        /// <summary>
        /// World(レベル / Prefab)を編集のために開く。<paramref name="assetPath"/> が空なら開いている World(`[asset]` 省略。何も開いていなければ引数エラー)。
        /// レベルは <see cref="OpenAsync(string, CancellationToken)"/> と同じ。Prefab は開いているタブの文書、無ければ共有実体から組む(保存で書く)。
        /// </summary>
        public Task<LevelEdit> OpenWorldAsync(string? assetPath, CancellationToken cancellation = default) => OpenAsync(assetPath, levelOnly: false, cancellation);

        private async Task<LevelEdit> OpenAsync(string? assetPath, bool levelOnly, CancellationToken cancellation)
        {
            if (string.IsNullOrWhiteSpace(assetPath))
            {
                (EntityDocument open, string openPath) = RequireOpen();
                if (scenes.ActiveSceneId.IsValid)
                {
                    guard.ThrowIfBusy(scenes.ActiveSceneId, openPath);
                }
                ThrowIfComposing(open, openPath);
                return new LevelEdit(this, open, openPath, switchedLevel: false, WorldDocumentSource.Active);
            }
            AssetOpenOptions options = levelOnly ? LevelOptions : WorldOptions;
            (string path, _, AssetFileHeader header) = AssetEditPaths.Resolve(mount, assetPath, levelOnly ? typeof(LevelAsset) : typeof(EntityAsset), options);
            if (header.AssetTypeId == LevelTypeId)
            {
                (EntityDocument document, bool switched) = await EnsureOpenAsync(header.AssetId, assetPath, cancellation).ConfigureAwait(true);
                // 開く await の後で検査する(待っている間にストロークが始まりうる)。ここから確定までは同じメインスレッドの 1 区間。
                guard.ThrowIfBusy(header.AssetId, assetPath);
                ThrowIfComposing(document, assetPath);
                return new LevelEdit(this, document, path, switched, WorldDocumentSource.Active);
            }
            if (levelOnly)
            {
                throw AssetEditPaths.WrongType(assetPath, typeof(LevelAsset), LevelOptions);
            }
            (EntityDocument prefab, WorldDocumentSource source) = await PrefabDocumentAsync(header.AssetId, assetPath, cancellation).ConfigureAwait(true);
            guard.ThrowIfBusy(header.AssetId, assetPath);
            ThrowIfComposing(prefab, assetPath);
            return new LevelEdit(this, prefab, path, switchedLevel: false, source);
        }

        /// <summary>
        /// World を読むために開く(一覧など)。レベルは開いていなければ開く(切り替える)のは編集と同じ。編集と違い、操作の途中(ドラッグ・ストローク)でも
        /// 拒否しない(何も当てないので Undo の単位に混ざらない)。<paramref name="assetPath"/> が空なら開いている World(`[asset]` 省略。
        /// Operations.md §6f.4)。何も開いていなければ引数エラー。Prefab は開いているタブの文書、無ければ共有実体から組んだ文書を読む。
        /// </summary>
        public async Task<LevelView> ReadAsync(string? assetPath, CancellationToken cancellation = default)
        {
            if (string.IsNullOrWhiteSpace(assetPath))
            {
                (EntityDocument open, string openPath) = RequireOpen();
                return new LevelView(open, openPath, IsOpenInEditor: true, HasUnloadedExtensions: false, SwitchedLevel: false);
            }
            (string resolved, _, AssetFileHeader header) = AssetEditPaths.Resolve(mount, assetPath, typeof(EntityAsset), WorldOptions);
            // 応答のパスは索引の形(拡張子なし = `assets.find` が返す形)に揃える。パスを渡したときと省略したときで同じ文字列になるように。
            string path = registry.TryGetAsset(header.AssetId, out AssetRecord record) ? record.Path : resolved;
            if (header.AssetTypeId == LevelTypeId)
            {
                (EntityDocument document, bool switched) = await EnsureOpenAsync(header.AssetId, assetPath, cancellation).ConfigureAwait(true);
                return new LevelView(document, path, IsOpenInEditor: true, HasUnloadedExtensions: false, switched);
            }
            (EntityDocument prefab, WorldDocumentSource source) = await PrefabDocumentAsync(header.AssetId, assetPath, cancellation).ConfigureAwait(true);
            return new LevelView(prefab, path, source != WorldDocumentSource.Shared, HasUnloadedExtensions: false, SwitchedLevel: false);
        }

        private (EntityDocument Document, string Path) RequireOpen()
        {
            if (scenes.ActiveDocument is not { } document)
            {
                throw new OperationException("no World is open, so [asset] cannot be omitted", OperationExitCode.InvalidArguments)
                    { Hint = "Pass the level's virtual path (`zen assets find <name> --type Level`), or open a level in the editor first." };
            }
            // 未保存の新規レベル(NewEmptyScene)は索引に無いので名前で示す。
            string path = registry.TryGetAsset(scenes.ActiveSceneId, out AssetRecord record) ? record.Path : document.Asset.Name;
            return (document, path);
        }

        private static void ThrowIfComposing(EntityDocument document, string assetPath)
        {
            if (document.Undo.IsComposing)
            {
                // ユーザーの操作の途中(ギズモ・詳細パネルのドラッグ)に割り込むと、op の変更がその操作の Undo 単位に取り込まれ、取り消し(Esc)で一緒に消える。
                throw new OperationException($"{assetPath} is in the middle of an editor operation (a drag or an open edit)")
                    { Hint = "Finish the operation in the editor (release the mouse button) and retry." };
            }
        }

        private async Task<(EntityDocument Document, bool Switched)> EnsureOpenAsync(AssetId id, string levelPath, CancellationToken cancellation)
        {
            if (scenes.ActiveDocument is { } open && scenes.ActiveSceneId == id)
            {
                return (open, false);
            }
            ThrowIfCurrentCannotBeReplaced(levelPath); // 読み込む前(無駄な読み込みを避ける)
            EntityDocument? prepared = await scenes.PrepareSceneAsync(id, cancellation).ConfigureAwait(true);
            if (prepared == null)
            {
                throw AssetEditPaths.WrongType(levelPath, typeof(LevelAsset), LevelOptions);
            }
            if (ReferenceEquals(prepared, scenes.ActiveDocument))
            {
                return (prepared, false); // 読み込みを待つ間に同じレベルが開かれた(並行する op・GUI)。置き換えではないので検査しない
            }
            try
            {
                ThrowIfCurrentCannotBeReplaced(levelPath); // 読み込みを待つ間に GUI が今のレベルを編集・操作しうる。差し替えの直前にもう一度(ここから Activate まで await 無し)
            }
            catch
            {
                // 組んだ文書は同じ Undo で登録済み(FindForUndo は新しい方を返す)。捨てないと今のレベルの参照ピッカー等が B の候補を出す。
                prepared.Discard();
                throw;
            }
            scenes.ActivateScene(prepared, id);
            return (prepared, true);
        }

        // 共有実体から組んだ Prefab の文書(id ごとに 1 つ)。作り直すと拡張(ネスト Prefab の派生個体)が永続ブロブから復元されて、
        // 保存していない編集が消える・読むたびに文書と拡張の状態が溜まる。タブが開いたら、保存したら、別経路で保存されたら捨てる。
        private readonly Dictionary<AssetId, EntityDocument> _shared = new();
        private bool _observing;

        /// <summary>
        /// Prefab の文書: 開いているタブ(<see cref="IEntityDocumentRegistry"/>)のもの、無ければ共有実体から組んだもの(Prefab エディタと同じ Hydrate + 拡張。
        /// Undo はこの文書だけの履歴 = 戻す相手がいない)。読み込みを待つ間にタブが開けばそちらを使う(同じ実体の上に文書を 2 つ作らない)。
        /// </summary>
        private async Task<(EntityDocument Document, WorldDocumentSource Source)> PrefabDocumentAsync(AssetId id, string assetPath, CancellationToken cancellation)
        {
            if (documents?.Find(id) is { } open)
            {
                DiscardShared(id); // タブの文書が真実。共有実体から組んだものは古い
                return (open, WorldDocumentSource.Tab);
            }
            if (_shared.TryGetValue(id, out EntityDocument? kept))
            {
                return (kept, WorldDocumentSource.Shared);
            }
            AssetHandle<EntityAsset> handle = await assets.LoadAssetAsync<EntityAsset>(id, cancellation).ConfigureAwait(true);
            if (!assets.TryGet(handle, out EntityAsset asset))
            {
                throw AssetEditPaths.WrongType(assetPath, typeof(EntityAsset), WorldOptions);
            }
            if (documents?.Find(id) is { } opened)
            {
                return (opened, WorldDocumentSource.Tab);
            }
            if (_shared.TryGetValue(id, out EntityDocument? built))
            {
                return (built, WorldDocumentSource.Shared); // 読み込みを待つ間に別の op が組んだ
            }
            if (factory != null)
            {
                LevelPersistence.Hydrate(asset, factory); // 実体が既にあれば bind だけ(Prefab エディタと同じ経路)
            }
            if (!_observing)
            {
                _observing = true;
                assets.Saved += DiscardShared; // 別経路(Prefab エディタ・Save All)で保存された = ディスクが真実。次は組み直す
                if (documents != null)
                {
                    // タブが開いた = そのタブの文書が真実(以後の GUI の編集・採番はそちらに積まれる)。閉じた後に古い索引と採番で書かないよう、開いた時点で捨てる。
                    documents.Registered += DiscardShared;
                }
            }
            var document = new EntityDocument(asset, new UndoRedoHistory(), extensions);
            instances?.Track(document); // ネストしている Prefab の保存・確定をこの文書にも届ける(Prefab エディタのタブと同じ)
            _shared[id] = document;
            return (document, WorldDocumentSource.Shared);
        }

        private void DiscardShared(AssetId id)
        {
            if (_shared.Remove(id, out EntityDocument? document))
            {
                instances?.Untrack(document);
                document.Discard();
            }
        }

        /// <summary>今開いているレベルを置き換えてよいか。未保存の変更(捨てられる)・操作の途中(履歴のスコープが開いていて Clear できない)なら拒否。</summary>
        private void ThrowIfCurrentCannotBeReplaced(string levelPath)
        {
            if (scenes.ActiveDocument is not { } current)
            {
                return;
            }
            if (current.Session.IsDirty)
            {
                // 開いているレベルを置き換えると、その未保存の変更が捨てられる(GUI は保存を聞くが、op は聞けない)。
                throw new OperationException($"the open level has unsaved changes, so {levelPath} cannot be opened in its place")
                    { Hint = "Save the open level (`assets save` / File > Save Level) or discard its changes in the editor, then retry." };
            }
            if (current.Undo.IsComposing)
            {
                throw new OperationException($"the open level is in the middle of an editor operation (a drag or an open edit), so {levelPath} cannot be opened in its place")
                    { Hint = "Finish the operation in the editor (release the mouse button) and retry." };
            }
        }

        internal void Apply(EntityDocument document, IReadOnlyList<ISceneChange> changes, string label) =>
            EntityEdits.Apply(document, changes, label, selection);

        internal async Task<bool> CommitAsync(LevelEdit edit, bool save, CancellationToken cancellation)
        {
            if (edit.Source == WorldDocumentSource.Shared)
            {
                // どこにも開いていない Prefab。
                if (!save)
                {
                    // 拡張の状態(ネスト Prefab の上書き)を永続ブロブへ退避しておく: この後に Prefab エディタが開いても、保存が別経路で走っても、
                    // 文書を組み直すところはブロブから復元するので、退避していないと未保存の編集がそこで消える。
                    // セッションは登録しない(登録したまま残すと、後から開いたタブの保存がこの古いセッションに当たる)。dirty は id に直接立てる
                    // (文書に GUI のセッションが無い = AssetManager の自動 dirty が無い唯一の経路)。
                    edit.Document.Session.PrepareForSave();
                    assets.MarkDirty(edit.Document.AssetId);
                    return false;
                }
                // 保存の間だけセッションを登録する(AssetManager は登録済みのセッションにだけ PrepareForSave を呼ぶ)。
                // 保存したらディスクが真実 = 文書は捨てる(IAssetManager.Saved で DiscardShared が走る)。
                IAssetSessionRegistry registryOfSessions = sessions
                    ?? throw new InvalidOperationException("LevelEditing needs IAssetSessionRegistry to save a Prefab that is not open");
                registryOfSessions.Register(edit.Document.Session);
                try
                {
                    await assets.SaveAsync(edit.Document.Asset).ConfigureAwait(true);
                }
                finally
                {
                    registryOfSessions.Unregister(edit.Document.AssetId);
                }
                return true;
            }
            if (!save)
            {
                return false;
            }
            if (edit.Source == WorldDocumentSource.Tab && (sessions == null || !sessions.TryGet(edit.Document.AssetId, out _)))
            {
                // Prefab エディタのタブはセッションを台帳に登録しない(保存は IAssetManager.SaveAsync + 自分で dirty を消す)。同じ手順で保存する。
                edit.Document.Session.PrepareForSave();
                await assets.SaveAsync(edit.Document.Asset).ConfigureAwait(true);
                edit.Document.ClearDirty();
                return true;
            }
            await assets.SaveAsync(edit.Document.Asset).ConfigureAwait(true); // 開いているセッションを引き当てて保存・dirty 解除
            return true;
        }
    }
}
