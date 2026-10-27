using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Primitives;
using ZenEditor.Terrain;
using ZenEditor.UndoRedo;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.Tests
{
    /// <summary>
    /// アセットを書く op の入口(<see cref="AssetEditing"/>。Docs/Design/Operations.md §6f.3): zen.exe とエディタで同じ入口が、
    /// 開いている実体へ当たり、dirty・Undo 1 段・表示への通知・保存まで行うこと。ストローク中と編集タブが開いているアセットは拒否すること。
    /// エディタと同じく UI スレッド(の代役の専用スレッド)で走らせる(Undo の履歴は持ち主のスレッド以外を拒否する)。
    /// </summary>
    [Collection("TerrainAttributes")] // プロジェクトの属性表(グローバル)を差し替えるテストと直列化
    public sealed class AssetEditingTests : IDisposable
    {
        private const int Side = 257;
        private const string AssetPath = "/Game/T_Live.znasset";
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenEditorHost_" + Guid.NewGuid().ToString("N"));
        private readonly SingleThreadSynchronizationContext _ui = new("EditorHostTestUi");
        private readonly ContentMount _mount;
        private readonly ContentDatabase _content;
        private readonly AssetSerializer _serializer;
        private readonly AssetSessionRegistry _sessions = new();
        private readonly AssetEditLocks _locks = new();
        private readonly RecordingObserver _observer = new();
        private readonly AssetId _id = AssetId.New();
        private readonly OperationContext _context = new(CancellationToken.None);
        private AssetManager _assets = null!;
        private UndoRedoHistory _undo = null!;
        private AssetEditing _editing = null!;

        private sealed class RecordingObserver : IAssetEditObserver
        {
            public List<Asset> Edited { get; } = new();

            public void OnAssetEdited(Asset asset) => Edited.Add(asset);
        }

        private sealed class FakeSession(Asset asset) : IAssetSession
        {
            public AssetId AssetId => asset.AssetId;
            public Asset Asset => asset;
            public string? EditorMetadata => null;
            public bool IsDirty { get; private set; }
            public int DirtyCalls;

            public void MarkDirty()
            {
                DirtyCalls++;
                IsDirty = true;
                DirtyChanged?.Invoke(true);
            }

            public void MarkSaved()
            {
                IsDirty = false;
                DirtyChanged?.Invoke(false);
            }

            public event Action<bool>? DirtyChanged;
        }

        public AssetEditingTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            _content = new ContentDatabase(_mount, new ManagedDirectoryEnumerator(), sync: null);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(TerrainAsset), DisplayName = "Terrain" });
            _serializer = new AssetSerializer(types);
            var asset = new TerrainAsset
            {
                SourceFormat = TerrainSourceFormat.R16,
                SourceWidth = Side,
                SourceHeight = Side,
                SourceFile = new AssetBulkData(new byte[Side * Side * 2]),
            };
            asset.AddPaintLayer("Sculpt");
            File.WriteAllBytes(RealPath, _serializer.Write(asset, _id, editorMetadata: null));
            _content.ScanAsync().GetAwaiter().GetResult();
            TerrainAttributes.Override(new TerrainAttributeTable
            {
                Attributes = { new TerrainAttribute { Name = "Density", Slot = 0 } },
            });
            // 履歴・AssetManager・窓口は UI スレッドの持ち物。
            OnUi(() =>
            {
                _assets = new AssetManager(_serializer, _content, _mount, _content, _sessions);
                _undo = new UndoRedoHistory();
                _editing = new AssetEditing(_mount, _assets, new AssetEditGuard(_assets, _sessions, _locks),
                    new AssetEditCommitter(_assets, _sessions, _undo, new IAssetEditObserver[] { _observer }), new OperationHostName(OperationHosts.Editor));
                return Task.CompletedTask;
            }).GetAwaiter().GetResult();
        }

        public void Dispose()
        {
            TerrainAttributes.Override(null);
            _ui.Dispose();
            (_content as IDisposable)?.Dispose();
            try
            {
                Directory.Delete(_dir, recursive: true);
            }
            catch (IOException)
            {
            }
        }

        /// <summary>UI スレッド役の専用スレッドで走らせる(await の継続も同じスレッドへ戻る)。</summary>
        private Task OnUi(Func<Task> body) => _ui.Run(async () =>
        {
            await body();
            return true;
        });

        private string RealPath => Path.Combine(_dir, "T_Live.znasset");

        private TerrainAsset ReadFile() => (TerrainAsset)_serializer.Read(RealPath)!;

        private async Task<TerrainAsset> LiveAsync()
        {
            AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(_id);
            return _assets.Get(handle);
        }

        private Task<TerrainPaintResponse> PaintAsync(double value = 0.5, bool noSave = false) =>
            new TerrainPaintHandler(_editing).HandleAsync(
                new TerrainPaintRequest { AssetPath = AssetPath, Attribute = "Density", Value = value, Rect = new[] { 0, 0, 8, 8 }, NoSave = noSave }, _context);

        // GUI のセッションが無いアセットの保存は、開いたときのヘッダの編集用メタ(取り込みの記録)を焼き直す(保存の間だけ一時セッション)。
        [Fact]
        public Task SaveWithoutASession_KeepsTheEditorMetadata() => OnUi(async () =>
        {
            const string metadata = "{\"import\":\"heightmap.png\"}";
            File.WriteAllBytes(RealPath, _serializer.Write(ReadFile(), _id, metadata)); // メタ付きで書き直す(実体は未ロード)
            TerrainPaintResponse response = await PaintAsync();
            Assert.True(response.Saved);
            Assert.True(AssetFile.TryReadHeader(RealPath, out AssetFileHeader header));
            Assert.Equal(metadata, header.EditorMetadata);
            Assert.False(_sessions.TryGet(_id, out _)); // 一時セッションは保存後に外れる
            Assert.False(_assets.IsDirty(_id));
        });

        // 保存が失敗しても一時セッションは外れ、dirty は残る(変更は共有実体に適用済み)。
        [Fact]
        public Task SaveFailure_UnregistersTheTemporarySession_AndKeepsDirty() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            var info = new FileInfo(RealPath) { IsReadOnly = true };
            try
            {
                await Assert.ThrowsAsync<UnauthorizedAccessException>(() => PaintAsync()); // 読み取り専用のファイルへの書き込み
            }
            finally
            {
                info.IsReadOnly = false;
            }
            Assert.False(_sessions.TryGet(_id, out _));
            Assert.True(_assets.IsDirty(_id));
            Assert.Same(live, _assets.Get(await _assets.LoadAssetAsync<TerrainAsset>(_id)));
        });

        [Fact]
        public Task SharedHandler_EditsTheLiveInstance_SavesAndRecordsOneUndoStep() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            Assert.Empty(live.FieldRows);

            TerrainPaintResponse response = await PaintAsync();

            Assert.Equal(OperationHosts.Editor, response.Host);
            Assert.True(response.Saved);
            Assert.Equal(64, response.Touched);
            Assert.Same(live, await LiveAsync());       // 開いている実体そのものを書き換えた(別の写しではない)
            Assert.Single(live.FieldRows);
            Assert.False(_assets.IsDirty(_id));          // 保存済み
            Assert.Single(ReadFile().FieldRows);         // ファイルにも入った
            Assert.Contains(live, _observer.Edited);     // 表示への通知

            Assert.True(_undo.CanUndo);
            int notified = _observer.Edited.Count;
            _undo.Undo();
            Assert.Empty(live.FieldRows);                // Undo で行ごと戻る
            Assert.True(_assets.IsDirty(_id));           // 保存済みの状態から変わった
            Assert.True(_observer.Edited.Count > notified);
            _undo.Redo();
            Assert.Single(live.FieldRows);
        });

        [Fact]
        public Task NoSave_LeavesTheChangeUnsaved() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            TerrainPaintResponse response = await PaintAsync(noSave: true);
            Assert.False(response.Saved);
            Assert.Single(live.FieldRows);
            Assert.True(_assets.IsDirty(_id));
            Assert.Empty(ReadFile().FieldRows);
        });

        // ストロークは開始時の写しへ塗り、終了で丸ごと差し替える = その間に op が書くと消える。占有中は拒否する。
        [Fact]
        public Task WriteIsRefused_WhileAStrokeHoldsTheAsset() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            IDisposable stroke = _locks.Acquire(_id, "a terrain paint stroke is in progress");

            OperationException refused = await Assert.ThrowsAsync<OperationException>(() => PaintAsync());
            Assert.Contains("a terrain paint stroke is in progress", refused.Message);
            Assert.NotNull(refused.Hint);
            Assert.Empty(live.FieldRows);                // 何も書き換えていない
            Assert.False(_undo.CanUndo);

            stroke.Dispose();
            Assert.True((await PaintAsync()).Saved);
            Assert.Single(live.FieldRows);
        });

        // 終了通知を取りこぼしたストロークは、op が来た時点で確定して占有を解く(op を永久に塞がない)。
        [Fact]
        public Task IdleStroke_IsFinishedOnDemand() => OnUi(async () =>
        {
            await LiveAsync();
            IDisposable? stroke = null;
            int finished = 0;
            stroke = _locks.Acquire(_id, "a terrain paint stroke is in progress", () =>
            {
                finished++;
                stroke!.Dispose();
                return true;
            });
            Assert.True((await PaintAsync()).Saved);
            Assert.Equal(1, finished);

            // 動いている最中(確定できない)なら拒否のまま。
            using IDisposable active = _locks.Acquire(_id, "a terrain paint stroke is in progress", () => false);
            await Assert.ThrowsAsync<OperationException>(() => PaintAsync());
        });

        [Fact]
        public void Lock_ReleaseDoesNotDropANewerHolder()
        {
            IDisposable first = _locks.Acquire(_id, "first");
            IDisposable second = _locks.Acquire(_id, "second");
            first.Dispose();
            Assert.True(_locks.TryGetReason(_id, out string reason));
            Assert.Equal("second", reason);
            second.Dispose();
            Assert.False(_locks.TryGetReason(_id, out _));
        }

        // 編集タブ(セッション)が開いていても、op は同じ共有実体を書く(UE / Unity と同じ: 実体は 1 つ、開いているエディタはそれに追従する。
        // Operations.md §6f.3)。dirty はセッションが真実。
        [Fact]
        public Task OpenSession_EditsTheSameInstance_AndMarksTheSessionDirty() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            var session = new FakeSession(live);
            _sessions.Register(session);

            AssetEdit<TerrainAsset> edit = await _editing.OpenAsync<TerrainAsset>(AssetPath, options: null);
            Assert.Same(live, edit.Asset);

            TerrainPaintResponse response = await PaintAsync(noSave: true);
            Assert.False(response.Saved);
            Assert.True(session.DirtyCalls > 0);
            Assert.True(session.IsDirty);
        });

        // 実体を作り直す置き換えは、タブが古い実体を持ち続けるので、タブが開いている間は拒否する。
        [Fact]
        public Task Replace_IsRefused_WhileATabIsOpen() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            _sessions.Register(new FakeSession(live));
            var replacement = new TerrainAsset { SourceFormat = TerrainSourceFormat.R16, SourceWidth = 3, SourceHeight = 3 };
            OperationException refused = await Assert.ThrowsAsync<OperationException>(
                () => _editing.ReplaceAsync(AssetPath, replacement, _id, editorMetadata: null));
            Assert.Contains("open in an editor tab", refused.Message);
            Assert.Equal(Side, ReadFile().SourceWidth);
        });

        [Fact]
        public Task Replace_SwapsTheLoadedInstance_AndRefusesUnsavedChanges() => OnUi(async () =>
        {
            TerrainAsset live = await LiveAsync();
            var replacement = new TerrainAsset { SourceFormat = TerrainSourceFormat.R16, SourceWidth = 3, SourceHeight = 3 };

            _assets.MarkDirty(_id);
            OperationException refused = await Assert.ThrowsAsync<OperationException>(
                () => _editing.ReplaceAsync(AssetPath, replacement, _id, editorMetadata: null));
            Assert.Contains("unsaved changes", refused.Message);
            Assert.Equal(Side, ReadFile().SourceWidth); // ファイルは元のまま

            _assets.ClearDirty(_id);
            await _editing.ReplaceAsync(AssetPath, replacement, _id, editorMetadata: null);
            Assert.Equal(3, ReadFile().SourceWidth);
            TerrainAsset now = await LiveAsync();
            Assert.NotSame(live, now);                   // ロード済みの実体が差し替わった(古い実体で上書き保存されない)
            Assert.Equal(3, now.SourceWidth);
            Assert.False(_assets.IsDirty(_id));
        });

        // 未ロードのアセットの置き換えはファイルを書くだけで、実体をキャッシュに登録しない(次のロードがファイルから読む)。
        [Fact]
        public Task Replace_WhenNotLoaded_WritesTheFile_WithoutRegistering() => OnUi(async () =>
        {
            var assets = new AssetManager(_serializer, _content, _mount, _content, new AssetSessionRegistry());
            var replacement = new TerrainAsset { SourceFormat = TerrainSourceFormat.R16, SourceWidth = 5, SourceHeight = 5 };
            var saved = new List<AssetId>();
            assets.Saved += saved.Add;
            assets.Replace(_id, replacement, editorMetadata: null);
            Assert.Equal(5, ReadFile().SourceWidth);
            Assert.Equal(new[] { _id }, saved);
            Assert.False(assets.TryGet(new AssetHandle<TerrainAsset>(_id), out _)); // 未ロードのまま
            TerrainAsset loaded = assets.Get(await assets.LoadAssetAsync<TerrainAsset>(_id));
            Assert.NotSame(replacement, loaded); // ファイルから読んだ別の実体
            Assert.Equal(5, loaded.SourceWidth);
        });

        // bulk はファイルの位置を指す遅延読み。行を消して保存するとファイルから消えるので、Undo が戻す bulk は保存の前に読み込んでおく。
        [Fact]
        public Task Undo_AfterRemoveAndSave_RestoresFileBackedBulks() => OnUi(async () =>
        {
            await PaintAsync(value: 0.5); // 手描きの行を作って保存(値 128 が 8x8)

            // 別の AssetManager で開き直す = 行の bulk は未ロード(ファイルの位置を指しているだけ)。
            var assets = new AssetManager(_serializer, _content, _mount, _content, new AssetSessionRegistry());
            var sessions = new AssetSessionRegistry();
            var editing = new AssetEditing(_mount, assets, new AssetEditGuard(assets, sessions, _locks),
                new AssetEditCommitter(assets, sessions, _undo, Array.Empty<IAssetEditObserver>()), new OperationHostName(OperationHosts.Editor));
            TerrainAsset live = assets.Get(await assets.LoadAssetAsync<TerrainAsset>(_id));
            TerrainFieldRow row = Assert.Single(live.FieldRows);
            Assert.False(live.FieldRowBulks(0).Target!.IsLoaded);

            TerrainFieldRowsResponse removed = await new TerrainFieldRowsHandler(editing).HandleAsync(
                new TerrainFieldRowsRequest { AssetPath = AssetPath, Remove = row.Id.ToString("N") }, _context);
            Assert.True(removed.Saved);
            Assert.Empty(live.FieldRows);
            Assert.Empty(ReadFile().FieldRows); // ファイルからも消えた(bulk の元の位置はもう無い)

            _undo.Undo();
            Assert.Same(row, Assert.Single(live.FieldRows));
            byte[] target = live.FieldRowBulks(0).Target!.Load();
            byte[] strength = live.FieldRowBulks(0).Strength!.Load();
            Assert.Equal(Side * Side, target.Length);
            Assert.Equal(128, target[0]);
            Assert.Equal(255, strength[0]);
            Assert.Equal(0, strength[Side * 8 + 8]); // 塗っていない所

            await assets.SaveAsync(live);            // 戻した状態を保存し直せる
            TerrainAsset reread = ReadFile();
            Assert.Equal(128, reread.FieldRowBulks(0).Target!.Load()[0]);
        });

        // ロードの途中で置換すると、置換前の実体が後から登録されうる。置換は先にロードへ合流してから差し替える。
        [Fact]
        public Task Replace_DuringAPendingLoad_EndsWithTheReplacement() => OnUi(async () =>
        {
            Task<AssetHandle<TerrainAsset>> pending = _assets.LoadAssetAsync<TerrainAsset>(_id); // まだ登録されていない
            var replacement = new TerrainAsset { SourceFormat = TerrainSourceFormat.R16, SourceWidth = 5, SourceHeight = 5 };
            await _editing.ReplaceAsync(AssetPath, replacement, _id, editorMetadata: null);
            await pending;
            Assert.Same(replacement, await LiveAsync());
            Assert.Equal(5, ReadFile().SourceWidth);
        });

        [Fact]
        public Task MissingAndWrongType_AreInvalidArguments() => OnUi(async () =>
        {
            OperationException missing = await Assert.ThrowsAsync<OperationException>(
                () => _editing.OpenAsync<TerrainAsset>("/Game/Nope.znasset", new AssetOpenOptions { Kind = "Terrain" }));
            Assert.Equal(OperationExitCode.InvalidArguments, missing.ExitCode);
            Assert.Contains("Terrain asset not found", missing.Message);

            Assert.Equal(OperationHosts.Editor, _editing.HostName);
            AssetEdit<TerrainAsset> edit = await _editing.OpenAsync<TerrainAsset>("/Game/T_Live"); // 拡張子の省略を補う
            Assert.Equal(_id, edit.Id);
        });
    }

    /// <summary>地形のスタックの写し(op の Undo): 並び・値・bulk が写した時点へ戻り、行 / 層の実体は同じものが使い回されること。</summary>
    public sealed class TerrainStackSnapshotTests
    {
        [Fact]
        public void Restore_BringsBackRowsLayersAndBulks_KeepingIdentity()
        {
            var asset = new TerrainAsset { SourceWidth = 4, SourceHeight = 4 };
            TerrainEditLayer layer = asset.AddPaintLayer("A")!;
            var row = new TerrainFieldRow { FieldId = Guid.NewGuid(), Name = "Row", InMin = 1.0f, InMax = 2.0f };
            var target = new AssetBulkData(new byte[16]);
            var strength = new AssetBulkData(new byte[16]);
            asset.InsertFieldRow(-1, row, target, strength);

            TerrainStackSnapshot before = TerrainStackSnapshot.Capture(asset);

            row.Name = "Renamed";
            row.Visible = false;
            row.InMax = 9.0f;
            asset.SetFieldRowBulks(0, new AssetBulkData(new byte[16]), new AssetBulkData(new byte[16]));
            asset.InsertFieldRow(-1, new TerrainFieldRow { FieldId = row.FieldId });
            layer.Name = "B";
            layer.HeightAlpha = 0.25f;
            asset.AddPaintLayer("Extra");
            TerrainStackSnapshot after = TerrainStackSnapshot.Capture(asset);

            before.Restore(asset);
            Assert.Same(row, Assert.Single(asset.FieldRows));
            Assert.Equal("Row", row.Name);
            Assert.True(row.Visible);
            Assert.Equal(2.0f, row.InMax);
            Assert.Same(target, asset.FieldRowBulks(0).Target);
            Assert.Same(strength, asset.FieldRowBulks(0).Strength);
            Assert.Same(layer, Assert.Single(asset.EditLayers));
            Assert.Equal("A", layer.Name);
            Assert.Equal(1.0f, layer.HeightAlpha);
            Assert.Single(asset.EditLayerHeightDeltas);

            after.Restore(asset);
            Assert.Equal(2, asset.FieldRows.Count);
            Assert.Same(row, asset.FieldRows[0]);
            Assert.Equal("Renamed", row.Name);
            Assert.NotSame(target, asset.FieldRowBulks(0).Target);
            Assert.Equal(2, asset.EditLayers.Count);
            Assert.Equal("B", layer.Name);
        }

        // 行 / 層にプロパティを足したら、写しの書き戻し(CopyRow / CopyLayer)にも足す。足し忘れるとここで落ちる。
        [Theory]
        [InlineData(typeof(TerrainFieldRow))]
        [InlineData(typeof(TerrainEditLayer))]
        public void Restore_CoversEverySerializedProperty(Type type)
        {
            var asset = new TerrainAsset { SourceWidth = 2, SourceHeight = 2 };
            object item;
            if (type == typeof(TerrainFieldRow))
            {
                var row = new TerrainFieldRow();
                asset.InsertFieldRow(-1, row);
                item = row;
            }
            else
            {
                item = asset.AddPaintLayer("L")!;
            }
            var properties = new List<System.Reflection.PropertyInfo>();
            foreach (System.Reflection.PropertyInfo p in type.GetProperties(System.Reflection.BindingFlags.Public | System.Reflection.BindingFlags.Instance))
            {
                if (p.CanRead && p.CanWrite)
                {
                    properties.Add(p);
                }
            }
            Assert.NotEmpty(properties);
            var original = new Dictionary<string, object?>();
            foreach (System.Reflection.PropertyInfo p in properties)
            {
                original[p.Name] = p.GetValue(item);
            }
            TerrainStackSnapshot snapshot = TerrainStackSnapshot.Capture(asset);
            foreach (System.Reflection.PropertyInfo p in properties)
            {
                p.SetValue(item, Different(p.PropertyType, original[p.Name]));
                Assert.NotEqual(original[p.Name], p.GetValue(item));
            }
            snapshot.Restore(asset);
            foreach (System.Reflection.PropertyInfo p in properties)
            {
                Assert.True(Equals(original[p.Name], p.GetValue(item)), $"{type.Name}.{p.Name} is not restored by TerrainStackSnapshot");
            }
        }

        private static object Different(Type type, object? value)
        {
            if (type == typeof(bool)) return !(bool)value!;
            if (type == typeof(float)) return (float)value! + 1.5f;
            if (type == typeof(string)) return (string?)value + "x";
            if (type == typeof(Guid)) return Guid.NewGuid();
            if (type.IsEnum)
            {
                Array values = Enum.GetValues(type);
                foreach (object candidate in values)
                {
                    if (!candidate.Equals(value))
                    {
                        return candidate;
                    }
                }
            }
            throw new InvalidOperationException($"add a 'different value' rule for {type.Name}");
        }
    }
}
