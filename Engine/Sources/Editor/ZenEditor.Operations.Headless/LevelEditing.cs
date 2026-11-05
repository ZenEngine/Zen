using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 編集のために開いたレベル(Docs/Design/SceneEditModel.md §4・§5、Operations.md §6f.3)。文書は常にエディタコアが開いている
    /// <see cref="ISceneService.ActiveDocument"/> = GUI と同じ Undo・dirty・拡張(Prefab の配置)。ハンドラは <see cref="Apply"/> で変更を当て、
    /// <see cref="CommitAsync"/> で確定する。開いてから確定までの間に await しない。
    /// </summary>
    public sealed class LevelEdit
    {
        private readonly LevelEditing _owner;

        internal LevelEdit(LevelEditing owner, EntityDocument document, string virtualPath, bool switchedLevel)
        {
            _owner = owner;
            Document = document;
            VirtualPath = virtualPath;
            SwitchedLevel = switchedLevel;
        }

        /// <summary>編集する文書(開いているレベル)。</summary>
        public EntityDocument Document { get; }

        public string VirtualPath { get; }

        /// <summary>この op のために開いているレベルを切り替えた(応答に載せる。エディタでは表示中のレベルが変わる)。</summary>
        public bool SwitchedLevel { get; }

        /// <summary>常に開いている文書へ当てる(応答の表示用。旧 2 ホスト時代の欄)。</summary>
        public bool IsOpenInEditor => true;

        /// <summary>計画した変更を 1 回で当てる(<see cref="EntityEdits.Apply"/>)。消える個体は同じ Undo の中で選択から外す(GUI の削除と同じ)。</summary>
        public void Apply(IReadOnlyList<ISceneChange> changes, string label) => _owner.Apply(Document, changes, label);

        /// <summary>確定する。<paramref name="save"/> = 保存する(しなければ開いている文書に未保存の変更として残る = GUI で編集して保存しないのと同じ)。戻り値 = 保存したか。</summary>
        public Task<bool> CommitAsync(bool save, CancellationToken cancellation = default) => _owner.CommitAsync(this, save, cancellation);
    }

    /// <summary>読むために開いたレベル(<see cref="LevelEditing.ReadAsync"/>)。<see cref="Document"/> は読むだけ(変更を当てない・確定しない)。</summary>
    public sealed record LevelView(EntityDocument Document, string VirtualPath, bool IsOpenInEditor, bool HasUnloadedExtensions, bool SwitchedLevel);

    /// <summary>
    /// レベルを読み書きする op の入口(Operations.md §6f.3)。zen.exe とエディタで同じ 1 つ: 対象のレベルが開いていなければ
    /// <see cref="ISceneService.OpenSceneAsync"/> で**開いてから**(エディタでは表示中のレベルを切り替える = UE / Unity の LoadLevel と同じ)、
    /// その文書へ当てる。ファイルから組んだ別の文書は作らない(ユーザー決定 2026-10-25)。メインスレッドで呼ぶ。
    /// </summary>
    public sealed class LevelEditing(
        ISceneService scenes, IAssetManager assets, IAssetRegistry registry, IContentMount mount, AssetEditGuard guard, ISelectionService selection,
        OperationHostName host)
    {
        private static readonly AssetOpenOptions Options = new()
        {
            Kind = "Level",
            NotFoundHint = "Use `zen assets find <name> --type Level` to look up the level path.",
        };

        /// <summary>応答の <c>host</c>(zen.exe = headless / エディタ = editor)。</summary>
        public string HostName => host.Value;

        /// <summary>
        /// レベルを編集のために開く。無い・レベルでない・開いている別のレベルに未保存の変更がある・ストローク中・操作の途中(ドラッグ)なら
        /// <see cref="OperationException"/>。
        /// </summary>
        public async Task<LevelEdit> OpenAsync(string levelPath, CancellationToken cancellation = default)
        {
            (string path, _, AssetFileHeader header) = AssetEditPaths.Resolve(mount, levelPath, typeof(LevelAsset), Options);
            (EntityDocument document, bool switched) = await EnsureOpenAsync(header.AssetId, levelPath, cancellation).ConfigureAwait(true);
            // 開く await の後で検査する(待っている間にストロークが始まりうる)。ここから確定までは同じメインスレッドの 1 区間。
            guard.ThrowIfBusy(header.AssetId, levelPath);
            if (document.Undo.IsComposing)
            {
                // ユーザーの操作の途中(ギズモ・詳細パネルのドラッグ)に割り込むと、op の変更がその操作の Undo 単位に取り込まれ、取り消し(Esc)で一緒に消える。
                throw new OperationException($"{levelPath} is in the middle of an editor operation (a drag or an open edit)")
                    { Hint = "Finish the operation in the editor (release the mouse button) and retry." };
            }
            return new LevelEdit(this, document, path, switched);
        }

        /// <summary>
        /// レベルを読むために開く(一覧など)。開いていなければ開く(切り替える)のは編集と同じ。編集と違い、操作の途中(ドラッグ・ストローク)でも
        /// 拒否しない(何も当てないので Undo の単位に混ざらない)。<paramref name="levelPath"/> が空なら開いている World(`[asset]` 省略。
        /// Operations.md §6f.4)。何も開いていなければ引数エラー。
        /// </summary>
        public async Task<LevelView> ReadAsync(string? levelPath, CancellationToken cancellation = default)
        {
            if (string.IsNullOrWhiteSpace(levelPath))
            {
                return ReadOpen();
            }
            (string resolved, _, AssetFileHeader header) = AssetEditPaths.Resolve(mount, levelPath, typeof(LevelAsset), Options);
            (EntityDocument document, bool switched) = await EnsureOpenAsync(header.AssetId, levelPath, cancellation).ConfigureAwait(true);
            // 応答のパスは索引の形(拡張子なし = `assets.find` が返す形)に揃える。パスを渡したときと省略したときで同じ文字列になるように。
            string path = registry.TryGetAsset(header.AssetId, out AssetRecord record) ? record.Path : resolved;
            return new LevelView(document, path, IsOpenInEditor: true, HasUnloadedExtensions: false, switched);
        }

        private LevelView ReadOpen()
        {
            if (scenes.ActiveDocument is not { } document)
            {
                throw new OperationException("no World is open, so [asset] cannot be omitted", OperationExitCode.InvalidArguments)
                    { Hint = "Pass the level's virtual path (`zen assets find <name> --type Level`), or open a level in the editor first." };
            }
            // 未保存の新規レベル(NewEmptyScene)は索引に無いので名前で示す。
            string path = registry.TryGetAsset(scenes.ActiveSceneId, out AssetRecord record) ? record.Path : document.Asset.Name;
            return new LevelView(document, path, IsOpenInEditor: true, HasUnloadedExtensions: false, SwitchedLevel: false);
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
                throw AssetEditPaths.WrongType(levelPath, typeof(LevelAsset), Options);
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
            if (!save)
            {
                return false;
            }
            await assets.SaveAsync(edit.Document.Asset).ConfigureAwait(true); // 開いているセッションを引き当てて保存・dirty 解除
            return true;
        }
    }
}
