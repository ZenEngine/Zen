using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Operations.Headless
{
    /// <summary>
    /// 編集のために開いたレベル 1 つ(Docs/Design/SceneEditModel.md §4・§5)。ハンドラは <see cref="Apply"/> で変更を当て、
    /// <see cref="CommitAsync"/> で確定する。
    /// 実行ホストの違い(どの文書を使い、どう保存するか)はこの実装だけが知る。開いてから確定までの間に await しない。
    /// </summary>
    public abstract class LevelEdit
    {
        protected LevelEdit(EntityDocument document, string virtualPath)
        {
            Document = document;
            VirtualPath = virtualPath;
        }

        /// <summary>編集する文書。エディタでそのレベルが開いていれば GUI と同じ文書(Undo・dirty・ランタイム同期が乗る)。</summary>
        public EntityDocument Document { get; }

        public string VirtualPath { get; }

        /// <summary>エディタで開いている文書へ当てているか(応答の表示用)。</summary>
        public abstract bool IsOpenInEditor { get; }

        /// <summary>
        /// 文書の拡張(Prefab の配置など)のデータがあるのに読み込んでいない(ファイルから組んだ文書)。このとき拡張が持つ個体
        /// (配置された Prefab の派生個体)は文書に現れないので、親を消すと配置の記録が残り、次に開いたときルートへ復活する。
        /// 構造を壊しうる操作(削除)はこれが真なら拒否する。
        /// </summary>
        public virtual bool HasUnloadedExtensions => false;

        /// <summary>
        /// 計画した変更を 1 回で当てる(<see cref="EntityEdits.Apply"/>)。エディタで開いている文書では、消える個体を同じ Undo の中で
        /// 選択から外す(GUI の削除と同じ)。
        /// </summary>
        public virtual void Apply(IReadOnlyList<ISceneChange> changes, string label) => EntityEdits.Apply(Document, changes, label);

        /// <summary>確定する。<paramref name="save"/> = ファイルへ保存する。戻り値 = 保存したか。</summary>
        public abstract Task<bool> CommitAsync(bool save, CancellationToken cancellation = default);
    }

    /// <summary>
    /// 読むために開いたレベル(<see cref="ILevelEditHost.ReadAsync"/>)。<see cref="Document"/> は読むだけ(変更を当てない・確定しない)。
    /// <see cref="HasUnloadedExtensions"/> = ファイルから組んだので Prefab の配置の派生個体が載っていない。
    /// </summary>
    public sealed record LevelView(EntityDocument Document, string VirtualPath, bool IsOpenInEditor, bool HasUnloadedExtensions);

    /// <summary>レベル(エンティティ)を読み書きする op の窓口。実装は zen.exe(ファイル)とエディタ(開いている文書 / ファイル + 差し替え)。</summary>
    public interface ILevelEditHost
    {
        /// <summary><see cref="OperationHosts"/> の値(応答に載せる)。</summary>
        string Name { get; }

        /// <summary>レベルを編集のために開く。無い・レベルでない・スキーマが無い場合は <see cref="OperationException"/>。</summary>
        Task<LevelEdit> OpenAsync(string levelPath, CancellationToken cancellation = default);

        /// <summary>
        /// レベルを読むために開く(一覧など)。編集と違い、エディタでの操作の途中(ドラッグ・ストローク)でも拒否しない
        /// (何も当てないので Undo の単位に混ざらない)。失敗の条件は <see cref="OpenAsync"/> と同じ。
        /// </summary>
        Task<LevelView> ReadAsync(string levelPath, CancellationToken cancellation = default);
    }

    /// <summary>
    /// ファイルからレベルを読み、実体モデルへ組み直して一時的な文書を作る(両ホストの「開いていないレベル」の共通の組み方)。
    /// 拡張(Prefab の配置など)は載せない = 派生個体は現れず、拡張のブロブは触らずにそのまま保存し直す。
    /// Prefab 資産も同じ <see cref="EntityAsset"/> のツリーなので同じ道で開く(= `level entity create / set / component add` で
    /// Prefab のテンプレートを組める。エディタ無しで Body の Prefab を作る口)。
    /// </summary>
    public static class LevelEditFiles
    {
        private static readonly AssetOpenOptions Options = new()
        {
            Kind = "Level or Prefab",
            NotFoundHint = "Use `zen assets find <name> --type Level` (or --type Prefab) to look up the path.",
        };

        public sealed record OpenedLevel(EntityAsset Level, string VirtualPath, string RealPath, AssetFileHeader Header, EntityDocument Document)
        {
            /// <summary>拡張のデータ(ブロブ)を持っている = この文書には載っていない個体がある(<see cref="LevelEdit.HasUnloadedExtensions"/>)。</summary>
            public bool HasExtensionData => Level.Extensions.Count > 0;
        }

        public static OpenedLevel Open(IContentMount mount, AssetSerializer serializer, EntityFactory? factory, string levelPath)
        {
            if (factory == null)
            {
                throw new OperationException("the reflection schema is not available, so level components cannot be read")
                    { Hint = "Start the editor once (or run Zen-Entry --run=SchemaDump) so Saved/Schema is generated, then retry." };
            }
            (string path, string real, AssetFileHeader header) = Resolve(mount, levelPath);
            if (serializer.Read(real) is not EntityAsset level)
            {
                throw AssetEditPaths.WrongType(levelPath, typeof(EntityAsset), Options);
            }
            LevelPersistence.Hydrate(level, factory);
            // 履歴は捨てる(この文書の Undo は誰も使わない)。編集入口と変更の形は開いている文書と同じ。
            var document = new EntityDocument(level, new UndoRedoHistory());
            return new OpenedLevel(level, path, real, header, document);
        }

        public static (string VirtualPath, string RealPath, AssetFileHeader Header) Resolve(IContentMount mount, string levelPath) =>
            AssetEditPaths.Resolve(mount, levelPath, typeof(EntityAsset), Options);

        /// <summary>保存の直前処理(拡張のブロブの退避など)を済ませて、同じ id・エディタメタデータで直列化する。</summary>
        public static byte[] Serialize(AssetSerializer serializer, OpenedLevel opened)
        {
            opened.Document.Session.PrepareForSave();
            return serializer.Write(opened.Level, opened.Header.AssetId, opened.Header.EditorMetadata);
        }
    }

    /// <summary>zen.exe の確定の窓口: ファイルから組んだ文書へ当て、ファイルへ書く。</summary>
    public sealed class HeadlessLevelEditHost(IContentMount mount, AssetSerializer serializer, EntityFactory? factory = null) : ILevelEditHost
    {
        public string Name => OperationHosts.Headless;

        public Task<LevelEdit> OpenAsync(string levelPath, CancellationToken cancellation = default) =>
            Task.FromResult<LevelEdit>(new FileLevelEdit(LevelEditFiles.Open(mount, serializer, factory, levelPath), serializer));

        public Task<LevelView> ReadAsync(string levelPath, CancellationToken cancellation = default)
        {
            LevelEditFiles.OpenedLevel opened = LevelEditFiles.Open(mount, serializer, factory, levelPath);
            return Task.FromResult(new LevelView(opened.Document, opened.VirtualPath, IsOpenInEditor: false, opened.HasExtensionData));
        }

        private sealed class FileLevelEdit(LevelEditFiles.OpenedLevel opened, AssetSerializer serializer)
            : LevelEdit(opened.Document, opened.VirtualPath)
        {
            public override bool IsOpenInEditor => false;

            public override bool HasUnloadedExtensions => opened.HasExtensionData;

            public override Task<bool> CommitAsync(bool save, CancellationToken cancellation = default)
            {
                if (!save)
                {
                    return Task.FromResult(false);
                }
                File.WriteAllBytes(opened.RealPath, LevelEditFiles.Serialize(serializer, opened));
                return Task.FromResult(true);
            }
        }
    }
}
