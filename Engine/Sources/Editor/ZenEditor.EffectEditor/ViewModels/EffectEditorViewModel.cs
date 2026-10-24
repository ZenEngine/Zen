using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Runtime.CompilerServices;
using System.Text;
using System.Threading.Tasks;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Effect;
using ZenEditor.Effect.Compile;
using ZenEditor.Effect.Editing;
using ZenEditor.Effect.Modules;
using ZenEditor.DetailPanel;
using ZenEditor.EffectEditor.Properties;
using ZenEditor.UndoRedo;

namespace ZenEditor.EffectEditor.ViewModels
{
    /// <summary>診断 1 件(右下の一覧)。</summary>
    public sealed record EffectDiagnosticItem(EffectDiagnostic Diagnostic, string Location)
    {
        public bool IsError => Diagnostic.Severity == EffectDiagnosticSeverity.Error;
        public bool IsWarning => Diagnostic.Severity == EffectDiagnosticSeverity.Warning;
        public string Severity => Diagnostic.Severity.ToString();
        public string Message => Diagnostic.Code != null ? $"{Diagnostic.Code}: {Diagnostic.Message}" : Diagnostic.Message;
        public string? Hint => Diagnostic.Hint;
        public bool HasHint => !string.IsNullOrEmpty(Diagnostic.Hint);
        public string? FileLine => Diagnostic.File != null ? $"{Path.GetFileName(Diagnostic.File)}({Diagnostic.Line})" : null;
    }

    /// <summary>
    /// Effect 資産エディタタブ 1 枚ぶんの VM。編集の実体は <see cref="Document"/>(UI 非依存)。ここはスタックの行の並び・
    /// 選択と詳細・Undo 登録・dirty・保存・診断(編集ごとの軽い検査 + ボタンでのシェーダ込み検査)・テキスト(TOML)を受け持つ。
    /// Undo は窓ローカル。1 操作 / 1 ジェスチャ = 1 件。
    /// </summary>
    public sealed partial class EffectEditorViewModel : ObservableObject, ZenEditor.UI.IEditorTabDocument
    {
        private readonly IAssetManager _assets;
        private readonly IPropertyEditorRegistry _editors;
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? _detailCustomizations;
        private string _detailShape = string.Empty;
        private readonly ILogService? _log;
        // モジュール行の開閉(行を作り直しても保つ。既定 = 開く)。
        private readonly Dictionary<Guid, bool> _moduleExpanded = new();
        private readonly DispatcherTimer _analyzeTimer;
        private bool _applyingUndo;
        private string _structureKey = string.Empty;
        private int _compileGeneration;

        /// <param name="editors">共通の詳細パネルの部品(値の欄は他のエディタと同じ部品で出す)。</param>
        /// <param name="detailCustomizations">右の詳細パネルの Effect 用の独自の行(Input の表・ピッカー・Detach)。</param>
        public EffectEditorViewModel(IAssetManager assets, IPropertyEditorRegistry editors, ILogService? log = null,
            IAssetRegistry? registry = null, IAssetTypeRegistry? types = null, IThumbnailService? thumbnails = null,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry? detailCustomizations = null)
        {
            _assets = assets;
            _editors = editors;
            _detailCustomizations = detailCustomizations;
            Visibility.Changed += OnVisibilityChanged;
            _log = log;
            Registry = registry;
            Types = types;
            Thumbnails = thumbnails;
            _assets.DirtyChanged += OnDirtyChanged;
            _analyzeTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(250) };
            _analyzeTimer.Tick += (_, _) =>
            {
                _analyzeTimer.Stop();
                Analyze();
            };
        }

        public IUndoRedo Undo { get; } = new UndoRedoHistory();

        // ---- アセットピッカー(Look のマテリアル)が使うサービス。無ければピッカーは候補を出さない ----
        public IAssetRegistry? Registry { get; }
        public IAssetTypeRegistry? Types { get; }
        public IThumbnailService? Thumbnails { get; }

        /// <summary>Mesh Renderer に置けるメッシュの候補(StaticMesh)。</summary>
        public Func<AssetRecord, bool> MeshFilter { get; } = record =>
            record.TypeId == AssetTypeId.Of(typeof(ZenEditor.Core.Assets.StaticMeshAsset));

        /// <summary>粒に貼れるマテリアルの候補(Material / Material Instance。ブレンドモードは cook 時とランタイムが確かめる)。</summary>
        public Func<AssetRecord, bool> MaterialFilter { get; } = record =>
            record.TypeId == AssetTypeId.Of(typeof(ZenEditor.Material.MaterialAsset))
            || record.TypeId == AssetTypeId.Of(typeof(ZenEditor.Material.MaterialInstanceAsset));

        /// <summary>参照できる Effect の候補(自分自身は除く。参照先がさらに参照を持つかは検査が見る)。</summary>
        public Func<AssetRecord, bool> EffectFilter => record =>
            record.TypeId == AssetTypeId.Of(typeof(EffectAsset)) && record.AssetId != AssetId;

        [ObservableProperty]
        public partial EffectDocument? Document { get; set; }

        /// <summary>値の欄の作り手(ドキュメントごと。部品のレジストリと Undo の橋渡し)。</summary>
        public EffectFieldFactory? Fields { get; private set; }

        /// <summary>スタックの絞り込み(モジュール名・パラメータ名。空 = すべて)。</summary>
        [ObservableProperty]
        public partial string StackFilter { get; set; } = string.Empty;

        partial void OnStackFilterChanged(string value) => RebuildStack();

        public ObservableCollection<EffectStackNode> Stack { get; } = new();

        public ObservableCollection<EffectDiagnosticItem> Diagnostics { get; } = new();

        [ObservableProperty]
        public partial EffectStackNode? SelectedNode { get; set; }

        [ObservableProperty]
        public partial EffectDetails? Details { get; set; }

        /// <summary>
        /// 右の詳細パネル(レベルの Details と同じ共通の <c>DetailPanel</c>)。選んだ行の <see cref="Details"/> を
        /// <see cref="EffectDetailSpecs"/> でフィールドと値の入れ物に写して表示する。
        /// </summary>
        [ObservableProperty]
        public partial ZenEditor.DetailPanel.ViewModels.DetailPanelViewModel? DetailsPanel { get; set; }

        partial void OnDetailsChanged(EffectDetails? value) => ShowDetails(rebuild: true);

        /// <summary>詳細を右のパネルへ。構造(フィールドの集合)が変わったときだけ組み直し、値だけなら読み直す。</summary>
        private void ShowDetails(bool rebuild)
        {
            if (DetailsPanel == null)
            {
                return;
            }
            EffectDetailSpec? spec = EffectDetailSpecs.Build(Details, this);
            if (spec == null)
            {
                _detailShape = string.Empty;
                DetailsPanel.SetFields(string.Empty, Array.Empty<ZenEditor.Reflection.Property>(), new EmptyTarget());
                return;
            }
            if (rebuild || spec.ShapeKey != _detailShape)
            {
                _detailShape = spec.ShapeKey;
                DetailsPanel.SetObject(spec.Class, spec.Target);
            }
            else
            {
                DetailsPanel.RefreshValues();
            }
        }

        private sealed class EmptyTarget : ZenEditor.Reflection.IPropertyTarget
        {
            public ZenEditor.Reflection.IValueSlot Slot(ZenEditor.Reflection.Property field) =>
                throw new InvalidOperationException("no fields");
        }

        [ObservableProperty]
        public partial string AssetTitle { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsDirty { get; set; }

        [ObservableProperty]
        public partial string DiagnosticsSummary { get; set; } = string.Empty;

        [ObservableProperty]
        public partial bool IsCompiling { get; set; }

        /// <summary>プレビューの操作と指標(埋め込みランタイムがある本体だけ。テスト / ヘッドレスでは null)。</summary>
        [ObservableProperty]
        public partial EffectPreviewViewModel? Preview { get; set; }

        partial void OnPreviewChanged(EffectPreviewViewModel? oldValue, EffectPreviewViewModel? newValue)
        {
            if (oldValue != null)
            {
                oldValue.SnapshotReceived -= Particles.Apply;
            }
            if (newValue != null)
            {
                newValue.SnapshotReceived += Particles.Apply;
            }
            Analyze();
        }

        /// <summary>属性スプレッドシート(プレビューの粒の表。プレビューの下に出す)。</summary>
        public EffectParticleSheetViewModel Particles { get; } = new();

        /// <summary>プレビューの Hide / Solo(保存されない作業状態。描画だけを絞る)。</summary>
        public EffectPreviewVisibility Visibility { get; } = new();

        /// <summary>cook 産物の Part 番号 → 持ち主の鍵(自分の Part の Id / 参照の Id)。軽い検査のたびに更新(Hide / Solo の印を作る)。</summary>
        public IReadOnlyList<Guid> PartOwners { get; private set; } = Array.Empty<Guid>();

        private void OnVisibilityChanged()
        {
            foreach (EffectStackNode node in Stack)
            {
                switch (node)
                {
                    case EffectPartNode p: p.NotifyVisibilityChanged(); break;
                    case EffectReferenceNode r: r.NotifyVisibilityChanged(); break;
                }
            }
        }

        /// <summary>テキスト(TOML)タブの中身。編集してから Apply で取り込む(Undo 1 件)。</summary>
        [ObservableProperty]
        public partial string Text { get; set; } = string.Empty;

        [ObservableProperty]
        public partial string TextStatus { get; set; } = string.Empty;

        public AssetId AssetId { get; private set; }

        /// <summary>中身が変わった(プレビューの作り直しの合図。ジェスチャ中の途中値も含む)。</summary>
        public event Action? ContentChanged;

        /// <summary>保存が終わった(プレビューが cook 済みの資産を読み直す合図)。</summary>
        public event Action? Saved;

        // ===== タブ契約 =====
        public string TabTitle => string.IsNullOrEmpty(AssetTitle) ? "Effect" : AssetTitle;
        partial void OnAssetTitleChanged(string value) => OnPropertyChanged(nameof(TabTitle));
        public Action? CloseWindow { get; private set; }
        Action? ZenEditor.UI.IEditorTabDocument.CloseTab { set => CloseWindow = value; }
        void ZenEditor.UI.IEditorTabDocument.OnTabClosed() => Detach();
        // フォーカスがこのビューの外へ出ていても(↺ が消えた・行を作り直した・背景をクリックした)Ctrl+Z はこの履歴へ。
        ZenEditor.UndoRedo.IUndoRedo? ZenEditor.UI.IEditorTabDocument.UndoHistory => Undo;

        public void Detach()
        {
            _analyzeTimer.Stop();
            _assets.DirtyChanged -= OnDirtyChanged;
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.Changed -= OnDocumentChanged;
            }
        }

        /// <summary>
        /// 編集対象を結ぶ。ドキュメントは <see cref="IEffectDocumentRegistry"/> が持つもの(VM は作らない = 外からの編集も
        /// 同じドキュメントに入り、Document のイベントでこの VM に届く)。
        /// </summary>
        public void SetDocument(EffectDocument document, AssetId assetId, string virtualPath)
        {
            AssetId = assetId;
            OnPropertyChanged(nameof(AssetId));
            AssetTitle = string.IsNullOrWhiteSpace(virtualPath) ? assetId.ToString() : Path.GetFileNameWithoutExtension(virtualPath);
            IsDirty = assetId.IsValid && _assets.IsDirty(assetId);
            if (Document != null)
            {
                Document.EditCommitted -= OnEditCommitted;
                Document.Changed -= OnDocumentChanged;
            }
            EffectDocument doc = document;
            doc.EditCommitted += OnEditCommitted;
            doc.Changed += OnDocumentChanged;
            Fields = new EffectFieldFactory(_editors, doc);
            // 右の詳細パネル: 共通の DetailPanel。編集は Undo の橋渡しで Document へ(1 操作 / 1 ジェスチャ = 1 件)。
            // 変更マーク(既定値との比較)は出さない: Effect の欄の「既定」はフィールドの型の 0 ではない。
            DetailsPanel = new ZenEditor.DetailPanel.ViewModels.DetailPanelViewModel(
                undo: Fields.History, registry: EffectPropertyModel.Types,
                selection: new SelectionService(), // 選択は Effect のスタックが持つ(空の選択 = デモ表示を出さない)
                editors: _editors, customizations: _detailCustomizations)
            {
                IsOverridden = (_, _) => false,
            };
            Document = doc;
            RebuildStack();
            SelectedNode = Stack.OfType<EffectModuleNode>().FirstOrDefault() ?? Stack.FirstOrDefault();
            RefreshText();
            Analyze();
            OnPropertyChanged(nameof(TabTitle));
        }

        // ===== スタック =====

        /// <summary>スタックの構成(行の並びと見出しの文字)。これが変わったときだけ行を作り直す(値の変更では作り直さない)。</summary>
        private string StructureKey()
        {
            if (Document == null)
            {
                return string.Empty;
            }
            var sb = new StringBuilder();
            EffectAsset a = Document.Asset;
            sb.Append(a.Inputs.Count).Append('/').Append(a.Channels.Count).Append('|');
            foreach (EffectPart part in a.Parts)
            {
                // 同一性も含める: Undo / テキスト適用は中身をクローンへ差し替える = 行が古いオブジェクトを掴まないよう作り直す。
                sb.Append(RuntimeHelpers.GetHashCode(part)).Append(part.Id).Append(part.Name).Append(part.Enabled).Append(part.Capacity).Append('[');
                foreach (EffectRenderer r in part.Renderers)
                {
                    sb.Append(RuntimeHelpers.GetHashCode(r)).Append(r.Id).Append(r.Kind).Append(r.Facing).Append(r.Material.Value).Append(',');
                }
                sb.Append('|');
                foreach (EffectSpawner s in part.Spawn)
                {
                    sb.Append(s.Id).Append(s.Enabled).Append(s.Kind).Append(s.Rate).Append(s.Count).Append(s.Time).Append(s.Interval)
                        .Append(s.Spacing).Append(s.Channel).Append(',');
                }
                foreach (EffectModuleInstance m in part.Behavior)
                {
                    sb.Append(RuntimeHelpers.GetHashCode(m)).Append(m.Id).Append(m.Enabled).Append(','); // 上書きの数は行の要約だけ(SyncParams)
                }
                sb.Append(']');
            }
            foreach (EffectReference r in a.References)
            {
                sb.Append('<').Append(RuntimeHelpers.GetHashCode(r)).Append(r.Id).Append(r.Name).Append(r.Enabled).Append(r.Effect).Append('>');
            }
            return sb.ToString();
        }

        private void RebuildStack()
        {
            if (Document == null || Fields == null)
            {
                return;
            }
            string? selectedKey = SelectedNode?.Key;
            var expanded = Stack.OfType<EffectPartNode>().ToDictionary(p => p.Part.Id, p => p.IsExpanded);
            foreach (EffectModuleNode module in Stack.OfType<EffectModuleNode>())
            {
                _moduleExpanded[module.Instance.Id] = module.IsExpanded;
            }
            _structureKey = StructureKey();
            string filter = StackFilter.Trim();
            bool filtering = filter.Length > 0;
            bool Matches(EffectModuleInstance m)
            {
                if (!filtering)
                {
                    return true;
                }
                EffectModuleSource? source = Document.SourceOf(m);
                return m.Module.Contains(filter, StringComparison.OrdinalIgnoreCase)
                    || (source?.Menu.Contains(filter, StringComparison.OrdinalIgnoreCase) ?? false)
                    || (source?.Params.Any(p => p.Name.Contains(filter, StringComparison.OrdinalIgnoreCase)) ?? false);
            }
            EffectModuleNode Module(EffectPart part, EffectModuleInstance m) =>
                new(Document, Fields, part, m, !_moduleExpanded.TryGetValue(m.Id, out bool open) || open);

            var nodes = new List<EffectStackNode> { new EffectRootNode(Document) };
            EffectAsset asset = Document.Asset;
            for (int i = 0; i < asset.Parts.Count; i++)
            {
                EffectPart part = asset.Parts[i];
                if (filtering && !part.Behavior.Any(Matches))
                {
                    continue; // 絞り込み中は該当するモジュールのある Part だけ
                }
                var header = new EffectPartNode(Document, part, i, Visibility) { IsExpanded = !expanded.TryGetValue(part.Id, out bool e) || e };
                nodes.Add(header);
                if (!header.IsExpanded)
                {
                    continue;
                }
                if (!filtering)
                {
                    nodes.Add(new EffectLaneNode(Document, part, EffectLane.Spawn, part.Spawn.Count));
                    nodes.AddRange(part.Spawn.Select(s => new EffectSpawnerNode(Document, part, s)));
                }
                foreach ((EffectLane lane, EffectStage stage) in new[]
                {
                    (EffectLane.Init, EffectStage.Init), (EffectLane.Update, EffectStage.Update), (EffectLane.Evaluate, EffectStage.Evaluate),
                })
                {
                    List<EffectModuleInstance> modules = Document.ModulesIn(part, stage).Where(Matches).ToList();
                    if (filtering && modules.Count == 0)
                    {
                        continue;
                    }
                    nodes.Add(new EffectLaneNode(Document, part, lane, modules.Count));
                    nodes.AddRange(modules.Select(m => Module(part, m)));
                }
                List<EffectModuleInstance> unknown = Document.ModulesIn(part, null).Where(Matches).ToList();
                if (unknown.Count > 0)
                {
                    nodes.Add(new EffectLaneNode(Document, part, EffectLane.Unknown, unknown.Count));
                    nodes.AddRange(unknown.Select(m => Module(part, m)));
                }
                if (!filtering)
                {
                    nodes.Add(new EffectLaneNode(Document, part, EffectLane.Look, part.Renderers.Count));
                    nodes.AddRange(part.Renderers.Select(r => new EffectRendererNode(Document, part, r)));
                }
            }
            // 参照(EffectSystem.md §1-1)は cook の並びと同じく Part の後ろ。
            foreach (EffectReference reference in filtering ? Enumerable.Empty<EffectReference>() : asset.References)
            {
                string target = !reference.Effect.IsValid ? "(no effect)"
                    : Document.ResolveReference(reference)?.Name ?? "(missing)";
                nodes.Add(new EffectReferenceNode(Document, reference, target, Visibility));
            }

            Stack.Clear();
            foreach (EffectStackNode node in nodes)
            {
                Stack.Add(node);
            }
            ApplyMarks();
            EffectStackNode? reselect = selectedKey != null ? Stack.FirstOrDefault(n => n.Key == selectedKey) : null;
            SelectedNode = reselect ?? (selectedKey != null ? Stack.FirstOrDefault() : SelectedNode);
        }

        public void ToggleExpanded(EffectPartNode node)
        {
            node.IsExpanded = !node.IsExpanded;
            RebuildStack();
        }

        /// <summary>すべてのモジュール行を開く / 閉じる(パラメータを行の中に出す)。</summary>
        [RelayCommand]
        private void ExpandAllModules() => SetAllModulesExpanded(true);

        [RelayCommand]
        private void CollapseAllModules() => SetAllModulesExpanded(false);

        private void SetAllModulesExpanded(bool expanded)
        {
            foreach (EffectModuleNode module in Stack.OfType<EffectModuleNode>())
            {
                module.IsExpanded = expanded;
                _moduleExpanded[module.Instance.Id] = expanded;
            }
        }

        partial void OnSelectedNodeChanged(EffectStackNode? oldValue, EffectStackNode? newValue)
        {
            if (oldValue != null)
            {
                oldValue.IsSelected = false;
            }
            if (newValue != null)
            {
                newValue.IsSelected = true;
            }
            Details = CreateDetails(newValue);
        }

        private EffectDetails? CreateDetails(EffectStackNode? node)
        {
            if (Document == null || node == null)
            {
                return null;
            }
            return node switch
            {
                EffectRootNode => new EffectRootDetails(Document, Fields!),
                EffectPartNode p => new EffectPartDetails(Document, p.Part.Id),
                EffectSpawnerNode s => new EffectSpawnerDetails(Document, s.Part.Id, s.Spawner.Id),
                EffectModuleNode m => new EffectModuleDetails(Document, m.Part.Id, m.Instance.Id),
                EffectRendererNode l => new EffectRendererDetails(Document, l.Part.Id, l.Renderer.Id),
                EffectLaneNode lane => new EffectPartDetails(Document, lane.Part.Id),
                EffectReferenceNode r => new EffectReferenceDetails(Document, Fields!, r.Reference.Id),
                _ => null,
            };
        }

        // ===== 変更の受け取り =====

        private void OnDocumentChanged()
        {
            ContentChanged?.Invoke();
            if (Document == null || Document.InGesture)
            {
                return; // ドラッグ中は詳細を作り直さない(値はコントロールが持っている)
            }
            if (StructureKey() != _structureKey)
            {
                RebuildStack();
            }
            if (Details is { IsAlive: false })
            {
                Details = CreateDetails(SelectedNode);
            }
            else
            {
                Details?.Sync();
            }
            ShowDetails(rebuild: false);
            foreach (EffectModuleNode module in Stack.OfType<EffectModuleNode>())
            {
                module.SyncParams();
            }
            _analyzeTimer.Stop();
            _analyzeTimer.Start();
        }

        private void OnEditCommitted(EffectEdit edit)
        {
            if (_applyingUndo || Document == null)
            {
                return;
            }
            EffectDocument doc = Document;
            Undo.Push(edit.Label,
                undo: () => { _applyingUndo = true; try { doc.Restore(edit.Before); } finally { _applyingUndo = false; } },
                redo: () => { _applyingUndo = true; try { doc.Restore(edit.After); } finally { _applyingUndo = false; } });
            MarkDirty();
        }

        /// <summary>数値欄のドラッグ / 入力の開始と終了(View が NumericBox / VectorBox のバブルイベントから呼ぶ)。</summary>
        public void BeginGesture() => Document?.BeginGesture();

        public void EndGesture()
        {
            if (Document == null || !Document.InGesture)
            {
                return;
            }
            string label = Details switch
            {
                EffectModuleDetails m => $"Edit {m.ModuleId}",
                EffectSpawnerDetails => "Edit spawner",
                EffectRootDetails => "Edit effect",
                EffectReferenceDetails => "Edit reference",
                _ => "Edit",
            };
            Document.EndGesture(label);
            OnDocumentChanged(); // ジェスチャ中に止めていた同期と検査を回す(差分が無くても)
        }

        // ===== 診断 =====

        private void Analyze()
        {
            if (Document == null)
            {
                return;
            }
            EffectCompileResult result = Document.AnalyzeResult(AssetTitle);
            ShowDiagnostics(result.Diagnostics, shaders: false);
            if (!result.HasErrors)
            {
                Particles.SetLayout(result.Parts.Select(p => p.DisplayName).ToList(), result.Parts.Select(p => p.Plan).ToList());
                PartOwners = result.Parts.Select(p => p.Placement?.Reference.Id ?? p.Plan.Part.Id).ToList();
            }
            if (Preview != null && !result.HasErrors)
            {
                Preview.SetLayout(
                    result.Parts.Select(p => p.DisplayName).ToList(),
                    result.ChannelNames,
                    result.Parts.Select(p => (long)p.Plan.ParticleBufferBytes + p.Plan.DisplayBufferBytes + p.Plan.ListBufferBytes).ToList());
            }
            Analyzed?.Invoke(result);
        }

        /// <summary>軽い検査が終わった(ライブプレビューはエラーが無いときだけ cook する)。</summary>
        public event Action<EffectCompileResult>? Analyzed;

        /// <summary>シェーダの実コンパイルまで行う検査(数秒かかる。バックグラウンド)。</summary>
        [RelayCommand]
        private async Task CompileAsync()
        {
            if (Document == null || IsCompiling)
            {
                return;
            }
            IsCompiling = true;
            int generation = ++_compileGeneration;
            try
            {
                EffectDocument doc = Document;
                EffectAsset copy = new();
                EffectSnapshot.Take(doc.Asset).ApplyTo(copy);
                string name = AssetTitle;
                EffectCompileResult result = await Task.Run(() =>
                    new EffectCompiler(doc.Library).Compile(copy, name, doc.CompileOptions(compileShaders: true)));
                if (generation == _compileGeneration)
                {
                    ShowDiagnostics(result.Diagnostics, shaders: true);
                }
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Effect compile failed: {ex.Message}", "Effect");
            }
            finally
            {
                IsCompiling = false;
            }
        }

        private void ShowDiagnostics(IReadOnlyList<EffectDiagnostic> diagnostics, bool shaders)
        {
            Diagnostics.Clear();
            foreach (EffectDiagnostic d in diagnostics.OrderByDescending(d => d.Severity == EffectDiagnosticSeverity.Error)
                         .ThenByDescending(d => d.Severity == EffectDiagnosticSeverity.Warning))
            {
                Diagnostics.Add(new EffectDiagnosticItem(d, LocationOf(d)));
            }
            int errors = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Error);
            int warnings = diagnostics.Count(d => d.Severity == EffectDiagnosticSeverity.Warning);
            DiagnosticsSummary = errors == 0 && warnings == 0
                ? (shaders ? "OK (shaders compiled)" : "OK")
                : $"{errors} error(s), {warnings} warning(s)" + (shaders ? " — shaders compiled" : string.Empty);
            ApplyMarks();
        }

        private string LocationOf(EffectDiagnostic d)
        {
            if (Document == null)
            {
                return string.Empty;
            }
            if (d.Reference is { } referenceId && Document.FindReference(referenceId) is { } reference)
            {
                return $"reference {reference.Name}";
            }
            EffectPart? part = d.Part is { } p ? Document.FindPart(p) : null;
            EffectModuleInstance? module = d.ModuleInstance is { } m ? part?.Behavior.FirstOrDefault(x => x.Id == m)
                ?? Document.Asset.Parts.SelectMany(x => x.Behavior).FirstOrDefault(x => x.Id == m) : null;
            return (part?.Name, module?.Module) switch
            {
                ({ } pn, { } mn) => $"{pn} › {mn}",
                ({ } pn, null) => pn,
                (null, { } mn) => mn,
                _ => string.Empty,
            };
        }

        /// <summary>診断の付いた行に印を付ける(モジュール行と、その Part の見出し)。</summary>
        private void ApplyMarks()
        {
            foreach (EffectStackNode node in Stack)
            {
                node.Mark = EffectDiagnosticMark.None;
            }
            foreach (EffectDiagnosticItem item in Diagnostics)
            {
                EffectDiagnostic d = item.Diagnostic;
                if (d.Severity == EffectDiagnosticSeverity.Info)
                {
                    continue;
                }
                EffectDiagnosticMark mark = d.Severity == EffectDiagnosticSeverity.Error ? EffectDiagnosticMark.Error : EffectDiagnosticMark.Warning;
                foreach (EffectStackNode node in Stack)
                {
                    bool hit = node switch
                    {
                        EffectReferenceNode r => d.Reference == r.Reference.Id,
                        _ when d.Reference != null => false, // 参照先の中の Part / 行はこの Effect のスタックに無い
                        EffectModuleNode m => d.ModuleInstance == m.Instance.Id,
                        EffectPartNode p => d.Part == p.Part.Id,
                        EffectRootNode => d.Part == null && d.ModuleInstance == null,
                        _ => false,
                    };
                    if (hit && node.Mark < mark)
                    {
                        node.Mark = mark;
                    }
                }
            }
        }

        /// <summary>診断をダブルクリック → 該当の行を選ぶ。</summary>
        public void Reveal(EffectDiagnosticItem item)
        {
            EffectStackNode? node = item.Diagnostic.Reference is { } r
                ? Stack.OfType<EffectReferenceNode>().FirstOrDefault(n => n.Reference.Id == r)
                : item.Diagnostic.ModuleInstance is { } m
                ? Stack.OfType<EffectModuleNode>().FirstOrDefault(n => n.Instance.Id == m)
                : item.Diagnostic.Part is { } p ? Stack.OfType<EffectPartNode>().FirstOrDefault(n => n.Part.Id == p) : null;
            if (node != null)
            {
                SelectedNode = node;
            }
        }

        // ===== スタックの操作 =====

        [RelayCommand]
        private void AddPart()
        {
            if (Document == null)
            {
                return;
            }
            EffectPart part = Document.AddPart("Part");
            SelectedNode = Stack.OfType<EffectPartNode>().FirstOrDefault(n => n.Part.Id == part.Id);
        }

        /// <summary>別 Effect の参照を足す(参照先は詳細で選ぶ)。</summary>
        [RelayCommand]
        private void AddReference()
        {
            if (Document == null)
            {
                return;
            }
            EffectReference reference = Document.AddReference(default, "Reference");
            SelectedNode = Stack.OfType<EffectReferenceNode>().FirstOrDefault(n => n.Reference.Id == reference.Id);
        }

        public void AddModule(EffectLaneNode lane, string moduleId)
        {
            if (Document == null)
            {
                return;
            }
            EffectModuleInstance instance = Document.AddModule(lane.Part.Id, moduleId);
            SelectedNode = Stack.OfType<EffectModuleNode>().FirstOrDefault(n => n.Instance.Id == instance.Id);
        }

        public void AddRenderer(EffectLaneNode lane, EffectRendererKind kind)
        {
            if (Document == null)
            {
                return;
            }
            EffectRenderer renderer = Document.AddRenderer(lane.Part.Id, kind);
            SelectedNode = Stack.OfType<EffectRendererNode>().FirstOrDefault(n => n.Renderer.Id == renderer.Id);
        }

        public void AddSpawner(EffectLaneNode lane, EffectSpawnerKind kind)
        {
            if (Document == null)
            {
                return;
            }
            EffectSpawner spawner = Document.AddSpawner(lane.Part.Id, kind);
            SelectedNode = Stack.OfType<EffectSpawnerNode>().FirstOrDefault(n => n.Spawner.Id == spawner.Id);
        }

        /// <summary>選択行を消す(Part 見出しなら Part ごと)。</summary>
        [RelayCommand]
        private void RemoveSelected()
        {
            if (Document == null || SelectedNode == null)
            {
                return;
            }
            int index = Stack.IndexOf(SelectedNode);
            switch (SelectedNode)
            {
                case EffectPartNode p: Document.RemovePart(p.Part.Id); break;
                case EffectSpawnerNode s: Document.RemoveSpawner(s.Part.Id, s.Spawner.Id); break;
                case EffectModuleNode m: Document.RemoveModule(m.Part.Id, m.Instance.Id); break;
                case EffectRendererNode k: Document.RemoveRenderer(k.Part.Id, k.Renderer.Id); break; // 最後の 1 つは残る
                case EffectReferenceNode r: Document.RemoveReference(r.Reference.Id); break;
                default: return;
            }
            SelectedNode = Stack.Count == 0 ? null : Stack[Math.Clamp(index - 1, 0, Stack.Count - 1)];
        }

        [RelayCommand]
        private void DuplicateSelected()
        {
            if (Document == null || SelectedNode is not EffectPartNode p)
            {
                return;
            }
            EffectPart copy = Document.DuplicatePart(p.Part.Id);
            SelectedNode = Stack.OfType<EffectPartNode>().FirstOrDefault(n => n.Part.Id == copy.Id);
        }

        [RelayCommand]
        private void MoveSelectedUp() => MoveSelected(-1);

        [RelayCommand]
        private void MoveSelectedDown() => MoveSelected(+1);

        private void MoveSelected(int delta)
        {
            if (Document == null)
            {
                return;
            }
            switch (SelectedNode)
            {
                case EffectPartNode p:
                    Document.MovePart(p.Part.Id, Document.Asset.Parts.IndexOf(p.Part) + delta);
                    break;
                case EffectModuleNode m:
                    Document.MoveModuleWithinStage(m.Part.Id, m.Instance.Id, delta);
                    break;
                case EffectRendererNode k:
                    Document.MoveRenderer(k.Part.Id, k.Renderer.Id, delta); // 並び = 描画順
                    break;
            }
        }

        // ===== テキスト(TOML)=====

        [RelayCommand]
        private void RefreshText()
        {
            if (Document == null)
            {
                return;
            }
            Text = Document.ToText();
            TextStatus = string.Empty;
        }

        [RelayCommand]
        private void ApplyText()
        {
            if (Document == null)
            {
                return;
            }
            var diagnostics = new List<EffectDiagnostic>();
            if (Document.ApplyText(Text, diagnostics))
            {
                TextStatus = "Applied.";
                RefreshText();
                TextStatus = "Applied.";
            }
            else
            {
                TextStatus = string.Join("\n", diagnostics.Select(d => d.Describe()));
            }
        }

        // ===== Undo / dirty / 保存 =====

        private void MarkDirty()
        {
            if (AssetId.IsValid)
            {
                _assets.MarkDirty(AssetId);
            }
            IsDirty = true;
        }

        private void OnDirtyChanged(AssetDirtyChanged change)
        {
            if (change.Id != AssetId)
            {
                return;
            }
            Dispatcher.UIThread.Post(() => IsDirty = change.IsDirty);
        }

        [RelayCommand]
        private async Task SaveAsync()
        {
            if (Document == null || !AssetId.IsValid)
            {
                return;
            }
            try
            {
                await _assets.SaveAsync(Document.Asset);
                Saved?.Invoke();
            }
            catch (Exception ex)
            {
                _log?.Log(LogLevel.Error, $"Failed to save effect '{AssetTitle}': {ex.Message}", "Effect");
            }
        }

        [RelayCommand]
        private void UndoEdit() => Undo.Undo();

        [RelayCommand]
        private void RedoEdit() => Undo.Redo();
    }
}
