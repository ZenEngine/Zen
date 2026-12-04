using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.ComponentModel;
using System.Linq;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.UI;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.DetailPanel.ViewModels
{
    /// <summary>
    /// Details パネルの ViewModel。スキーマ + ドキュメントから DetailRow を構築し、
    /// 展開状態と検索で平坦化して <see cref="Rows"/> に出す。
    /// v1 はエンジン未接続なので Mock オブジェクトを直接表示する。
    /// </summary>
    public partial class DetailPanelViewModel : ObservableObject, IDisposable
    {
        private readonly IPropertyEditorRegistry _editors;
        private readonly Customization.IDetailCustomizationRegistry? _customizations;
        private readonly IUndoRedo? _undo;
        private TypeRegistry _registry;
        private List<DetailRow> _root = new();

        // 複数選択対応: 共通フィールドと N 個の編集対象(native / document / schema を抽象化)。
        private IReadOnlyList<Property> _fields = Array.Empty<Property>();
        private List<IPropertyTarget> _targets = new();

        // 選択中の各対象のクラス(customization の解決キー。_targets と同順)。
        private List<ZnClass> _classes = new();

        // 複数エンティティ選択(共通コンポーネント型ごとのグループ表示)。単一は _entity。
        private List<Entity> _entities = new();

        // 現在表示中のレイアウト(1 リビルド分。コンポーネント別グループ表示ではコンポーネントごとに 1 つ)。
        // 次のリビルドで新レイアウトへ交換した後に破棄する = customization が OwnDisposable へ預けた
        // 購読はリビルドを跨いで残らない。検索の再平坦化(Rebuild)では破棄しない。
        private List<Customization.DetailLayout> _layouts = new();

        public ObservableCollection<DetailRow> Rows { get; } = new();

        [ObservableProperty]
        public partial string SearchText { get; set; } = string.Empty;

        /// <summary>
        /// 上部の検索欄を出すか(既定 = 出す)。行数の少ない埋め込み(Terrain パネルのブラシ設定など、1 画面に複数並べる用途)
        /// では消す。生成時に決める(実行中に切り替えない)。
        /// </summary>
        public bool IsSearchVisible { get; init; } = true;

        [ObservableProperty]
        public partial string ObjectTitle { get; set; } = string.Empty;

        // 名前列 / 値列の共有幅(全行 + スプリッタで共有)。既定 4 : 6。
        [ObservableProperty]
        public partial GridLength NameWidth { get; set; } = new(4, GridUnitType.Star);

        [ObservableProperty]
        public partial GridLength ValueWidth { get; set; } = new(6, GridUnitType.Star);

        /// <summary>スプリッタのドラッグから名前列の比率(0..1)を設定する。</summary>
        public void SetNameFraction(double fraction)
        {
            double f = Math.Clamp(fraction, 0.15, 0.8);
            NameWidth = new GridLength(f, GridUnitType.Star);
            ValueWidth = new GridLength(1.0 - f, GridUnitType.Star);
            ApplyWidths(_root);
        }

        // ColumnDefinition は祖先バインドが効かないため、共有幅を各行へミラーする。
        private void ApplyWidths(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow r in rows)
            {
                r.NameWidth = NameWidth;
                r.ValueWidth = ValueWidth;
                ApplyWidths(r.Children);
            }
        }

        private readonly ISelectionService? _selection;

        // クリップボードは view 束縛(TopLevel 依存)なので、ホスト(各窓/パネル)が実装を ctor で渡す。
        // VM は中立 IClipboardService だけを見る(Avalonia 非依存)。コピペは右クリックと Ctrl+C/V で共通。
        private readonly IClipboardService? _clipboard;

        // エンティティ選択時に「コンポーネント別にグループ化 + Add Component」を出すための依存。
        // scene = コンポーネント追加/削除を EntityDocument 経由(index/undo/dirty 一括)で行う入口。
        // factory = 追加候補の列挙とコンポーネント実体の生成。どちらも主 detail panel でのみ注入される。
        private readonly ISceneService? _scene;
        private readonly EntityFactory? _factory;

        // 固定ドキュメント(Prefab エディタ等、シーンサービスに依らない窓ローカルのホストが注入)。
        // 未指定ならアクティブシーンのドキュメント。
        private readonly EntityDocument? _document;
        private EntityDocument? Document => _document ?? _scene?.ActiveDocument;

        /// <summary>
        /// このパネルが編集しているドキュメント(固定ドキュメント、無ければアクティブシーン)。
        /// パネルへ機能を後付けする側(Prefab の上書き表示等)が「どのドキュメントの話か」を引くための公開点。
        /// 本体パネルも窓ローカルのパネルも同じ問いに同じ答えを返す = 結線コードを二重に持たない。
        /// </summary>
        public EntityDocument? EditingDocument => Document;

        /// <summary>表示中のエンティティ(単一なら 1 件、複数選択なら全件、エンティティ以外の表示なら空)。</summary>
        public IReadOnlyList<Entity> TargetEntities => _entity != null ? new[] { _entity } : _entities;

        // 現在エンティティを表示中なら非 null(コンポーネント別グループ表示)。それ以外はフラット表示(_targets)。
        private Entity? _entity;

        public DetailPanelViewModel(IUndoRedo? undo = null, TypeRegistry? registry = null, ISelectionService? selection = null, IClipboardService? clipboard = null, ISceneService? scene = null, EntityFactory? factory = null, IPropertyEditorRegistry? editors = null, Customization.IDetailCustomizationRegistry? customizations = null, EntityDocument? document = null)
        {
            _document = document;
            _editors = editors ?? new PropertyEditorRegistry();
            _customizations = customizations;
            _undo = undo;
            _registry = registry ?? MockSchemaProvider.Build();
            _selection = selection;
            _clipboard = clipboard;
            _scene = scene;
            _factory = factory;
            if (_scene != null)
            {
                // 永続の可視フラグの外部変更(Undo 等)をヘッダへ反映する(該当エンティティのときだけ)。
                _scene.Edited += batch =>
                {
                    foreach (ISceneChange change in batch.Changes)
                    {
                        if (change.Kind == SceneChangeKind.VisibilityChanged && _entity != null && change.Entity == _entity.Id)
                        {
                            RefreshEntityVisible();
                        }
                    }
                };
            }

            // スキーマのライブ更新(C# ホットリロード → overlay)で表示を作り直す。配置済みの
            // ComponentInstance は生成時の ZnClass を持ち続けるため、これが無いと古い定義のまま。
            // 購読解除は Dispose(短命ホストは破棄時に必ず Dispose すること=しないと VM ごと居残る)。
            _registry.OverlayApplied += OnRegistryOverlayApplied;

            if (_selection != null)
            {
                // モデル層の選択を購読。Outliner / ランタイムのピッキングどちらが起点でもここで反応する。
                _selection.Changed += _ => SyncFromSelection();
                SyncFromSelection();
            }
            else
            {
                // 選択サービス未接続(テスト等)はデモ表示。
                ZnClass cls = _registry.FindClass("StaticMeshComponent")!;
                SetObjects(new (ZnClass, IPropertyTarget)[]
                {
                    (cls, new DocumentTarget(BuildDemoDocumentA(_registry, cls))),
                    (cls, new DocumentTarget(BuildDemoDocumentB(_registry, cls))),
                });
            }
        }

        /// <summary>モデル層の選択(ペイロード)から表示対象を組み立てて反映する。</summary>
        private void SyncFromSelection()
        {
            // 単一エンティティ選択ならコンポーネント別グループ + Add Component を出す。
            var payloads = _selection!.Selection.ToList();
            if (payloads.Count == 1 && payloads[0] is Entity entity)
            {
                SetEntity(entity);
                return;
            }
            // 複数エンティティ選択: 全員が持つコンポーネント型ごとにグループ化し、各グループを N 対象の
            // 複数値編集にする(UE 型)。代表コンポーネント 1 個に潰すと Transform 以外が消えてしまう。
            if (payloads.Count > 1 && payloads.All(p => p is Entity))
            {
                SetEntities(payloads.Cast<Entity>().ToList());
                return;
            }

            var targets = new List<(ZnClass, IPropertyTarget)>();
            foreach (object payload in payloads)
            {
                // 直接 PropertyDocument(レガシ/モック)か、Entity のアクティブ(無ければ先頭)コンポーネント。
                // コンポーネントはフラット。階層パネル廃止後はアクティブ未設定なら先頭を出す。
                PropertyDocument? doc = payload switch
                {
                    PropertyDocument d => d,
                    Entity e => (e.ActiveComponent ?? e.Components.FirstOrDefault())?.ToDocument() ?? e.Payload as PropertyDocument,
                    _ => null,
                };
                if (doc != null)
                {
                    targets.Add((LatestClass(doc.Class), new DocumentTarget(doc.Value)));
                }
            }
            SetObjects(targets);
        }

        /// <summary>単一エンティティを、その全コンポーネントをグループ化して表示する(Add Component 付き)。</summary>
        public void SetEntity(Entity entity)
        {
            _entity = entity;
            _entities = new List<Entity>();
            _fields = Array.Empty<Property>();
            _targets = new List<IPropertyTarget>();
            _classes = new List<ZnClass>();
            ObjectTitle = entity.Name;
            OnPropertyChanged(nameof(CanAddComponents));
            OnPropertyChanged(nameof(HasEntityHeader));
            OnPropertyChanged(nameof(EntityVisible));
            RebuildAll();
        }

        // ----- Entity ヘッダ(永続の可視フラグ。Docs/Design/EntityVisibility.md §5-1)-----

        /// <summary>単一エンティティ選択時にヘッダ(Visible チェック)を出す。</summary>
        public bool HasEntityHeader => _entity != null;

        /// <summary>
        /// 永続の可視フラグ(<see cref="Entity.Visible"/>)。document があれば <see cref="SetEntityVisible"/>(Undo 可・Dirty)、
        /// 無ければ(モック)直接書く。一時非表示(Outliner の目アイコン)とは別物。
        /// </summary>
        public bool EntityVisible
        {
            get => _entity?.Visible ?? true;
            set
            {
                if (_entity == null || _entity.Visible == value)
                {
                    return;
                }
                if (Document is { } doc && doc.Index.TryGetEntity(_entity.Id, out _))
                {
                    doc.ApplyLocalChange(new SetEntityVisible(_entity.Id, value));
                }
                else
                {
                    _entity.Visible = value;
                }
                OnPropertyChanged();
            }
        }

        /// <summary>外部(Undo/Outliner)で永続フラグが変わったときの表示更新(SceneService.Edited から呼ぶ)。</summary>
        public void RefreshEntityVisible() => OnPropertyChanged(nameof(EntityVisible));

        /// <summary>
        /// 複数エンティティを、**全エンティティに共通するコンポーネント型**ごとにグループ化して表示する。
        /// 各グループは N 個の対象(各エンティティの同型コンポーネント)を持ち、値が割れていれば「複数の値」。
        /// Add/Remove Component は出さない(構造編集は単一選択のみ)。
        /// </summary>
        public void SetEntities(IReadOnlyList<Entity> entities)
        {
            if (entities.Count == 1)
            {
                SetEntity(entities[0]);
                return;
            }
            _entity = null;
            _entities = entities.ToList();
            _fields = Array.Empty<Property>();
            _targets = new List<IPropertyTarget>();
            _classes = new List<ZnClass>();
            ObjectTitle = $"{entities.Count} entities";
            OnPropertyChanged(nameof(CanAddComponents));
            RebuildAll();
        }

        /// <summary>単一の <see cref="StructValue"/> ドキュメントを表示する(既定値/デモ/選択ペイロード)。</summary>
        public void SetObject(ZnClass cls, StructValue document) =>
            SetObjects(new (ZnClass, IPropertyTarget)[] { (cls, new DocumentTarget(document)) });

        /// <summary>単一の編集対象を表示する(native オブジェクト等)。</summary>
        public void SetObject(ZnClass cls, IPropertyTarget target) =>
            SetObjects(new[] { (cls, target) });

        /// <summary>
        /// スキーマクラスに拠らない**動的なフィールド集合**を表示する(Material Instance のパラメータ表など、
        /// reflection スキーマ由来でないプロパティ集合向け)。型は各 <see cref="Property"/> が運び、
        /// 値の読み書きは <paramref name="target"/> のスロットが担う。解決キー(クラス)が無いので
        /// customization は通らない(素の行ビルド)— 見た目・操作(行レイアウト/編集子/Reset)は通常表示と同一。
        /// </summary>
        public void SetFields(string title, IReadOnlyList<Property> fields, IPropertyTarget target)
        {
            _entity = null;
            _entities = new List<Entity>();
            OnPropertyChanged(nameof(CanAddComponents));
            _classes = new List<ZnClass>();
            _targets = new List<IPropertyTarget> { target };
            _fields = fields;
            ObjectTitle = title;
            RebuildAll();
        }

        /// <summary>複数オブジェクトを表示する(共通フィールドのみ。値が割れていれば「複数の値」)。</summary>
        public void SetObjects(IReadOnlyList<(ZnClass Class, IPropertyTarget Target)> targets)
        {
            _entity = null;
            _entities = new List<Entity>();
            OnPropertyChanged(nameof(CanAddComponents));
            // クラスは customization の解決キーとして保持する(フィールドの積集合だけ取って捨てない)。
            var classes = new List<ZnClass>(targets.Count);
            _targets = new List<IPropertyTarget>(targets.Count);
            foreach ((ZnClass cls, IPropertyTarget target) in targets)
            {
                classes.Add(cls);
                _targets.Add(target);
            }
            _classes = classes;
            _fields = targets.Count == 0 ? Array.Empty<Property>() : CommonFields(classes);
            ObjectTitle = targets.Count == 1 ? classes[0].Name :
                targets.Count == 0 ? string.Empty : $"{targets.Count} objects";
            RebuildAll();
        }

        /// <summary>選択中クラス群の共通フィールド(名前 + 型が全クラスに在るもの)。</summary>
        private IReadOnlyList<Property> CommonFields(IReadOnlyList<ZnClass> classes)
        {
            IReadOnlyList<Property> first = _registry.GetAllFields(classes[0]);
            if (classes.Count == 1)
            {
                return first;
            }
            // 各クラスのフィールドを名前→Property 辞書化(O(N·P))してから積集合を取る。
            var maps = new List<Dictionary<string, Property>>(classes.Count - 1);
            for (int i = 1; i < classes.Count; i++)
            {
                var map = new Dictionary<string, Property>(StringComparer.Ordinal);
                foreach (Property p in _registry.GetAllFields(classes[i]))
                {
                    map[p.Name] = p;
                }
                maps.Add(map);
            }
            var result = new List<Property>();
            foreach (Property p in first)
            {
                bool inAll = true;
                foreach (Dictionary<string, Property> map in maps)
                {
                    if (!map.TryGetValue(p.Name, out Property? q) || !SameType(p.Type, q.Type))
                    {
                        inAll = false;
                        break;
                    }
                }
                if (inAll)
                {
                    result.Add(p);
                }
            }
            return result;
        }

        private static bool SameType(ZnTypeRef a, ZnTypeRef b) => a.Kind == b.Kind && a.Kind switch
        {
            TypeKind.Enum => a.EnumId == b.EnumId,
            TypeKind.Struct => a.StructId == b.StructId,
            TypeKind.Object => a.ClassId == b.ClassId,
            _ => true,
        };

        /// <summary>いずれかのプロパティ値が編集されたとき(行ツリーの作り直しは伴わない)。
        /// ホストが編集中オブジェクトへライブ反映するために購読する。</summary>
        public event Action? ValueChanged;

        /// <summary>
        /// 行の「元の値」の供給元(<see cref="DetailRowContext.Baseline"/>)。ホストが差し替える。
        /// 未設定ならスキーマ既定が基準。Prefab インスタンスを編集しているときはテンプレートの値を返す実装が
        /// 挿さり、変更マーク(太字)と Reset が "Revert to Prefab" になる(基盤は Prefab を知らない)。
        /// </summary>
        public Func<IPropertyTarget, Property, PropertyValue?>? Baseline { get; set; }

        /// <summary>上書きの記録の供給元(<see cref="DetailRowContext.IsOverridden"/>)。ホストが差し替える。</summary>
        public Func<IPropertyTarget, string, bool?>? IsOverridden { get; set; }

        /// <summary>Reset をホストに包ませる(<see cref="DetailRowContext.Revert"/>)。ホストが差し替える。</summary>
        public Action<IPropertyTarget, string, Action>? Revert { get; set; }

        /// <summary>行の絞り込み(<see cref="DetailRowContext.PropertyFilter"/>)。ホストが差し替え、変えたら <see cref="Refresh"/>。</summary>
        public Func<PropertyHandle, bool>? PropertyFilter { get; set; }

        /// <summary>
        /// コンポーネントを取り除いてよいか(文書ごとの制約。ホストが差し替える)。見出しの削除ボタンの表示と
        /// <see cref="RemoveComponentCommand"/> の実行の両方がこれを見る(片方だけだと別の入口から迂回できる)。
        /// 未設定なら文書に属するコンポーネントは全部取り除ける。例: Prefab エディタはネスト Prefab 由来を拒否する。
        /// </summary>
        public Func<Entity, ComponentInstance, bool>? CanRemoveComponent { get; set; }

        private bool AllowsRemove(Entity entity, ComponentInstance component) =>
            Document is { } document && document.Index.TryGetEntity(entity.Id, out _)
            && (CanRemoveComponent?.Invoke(entity, component) ?? true);

        private DetailRowContext Context()
        {
            return new DetailRowContext
            {
                Registry = _registry,
                Editors = _editors,
                RequestRebuild = RebuildAll,
                Undo = _undo,
                ValueChanged = NotifyValuesChanged,
                Baseline = Baseline,
                IsOverridden = IsOverridden,
                Revert = Revert,
                PropertyFilter = PropertyFilter,
            };
        }

        // エンティティの値編集の後始末(dirty・Prefab の上書き記録・ランタイムへの再送)は持たない: コンポーネントの書き込みは
        // ComponentPropertyTarget の持ち主(文書)が ApplyLocalChanges で確定し、購読側は文書の変更通知で追従する
        // (Docs/Design/SceneEditModel.md §3)。ここはホストへのライブ通知だけ。
        private void NotifyValuesChanged()
        {
            List<Exception>? failures = null;
            if (ValueChanged is { } observers)
            {
                foreach (Action observer in observers.GetInvocationList())
                {
                    try { observer(); }
                    catch (Exception error) { (failures ??= new()).Add(error); }
                }
            }
            if (failures != null)
            {
                throw new AggregateException("Property host observers failed.", failures);
            }
        }

        /// <summary>
        /// ドキュメントから行ツリーを作り直す(Add/Remove/Reset 後)。展開状態はキーで引き継ぎ、
        /// <paramref name="forceExpandKey"/> があればその行を展開する。
        /// </summary>
        private void RebuildAll(string? forceExpandKey = null)
        {
            bool hadTree = _root.Count > 0;
            var expanded = new HashSet<string>();
            var known = new HashSet<string>(); // 旧ツリーに存在した展開キー(新規行は既定の展開状態を保つ)
            CollectExpanded(_root, expanded, known);
            if (forceExpandKey != null)
            {
                expanded.Add(forceExpandKey);
                known.Add(forceExpandKey);
            }

            // 旧レイアウトは新ツリーへ交換した後に破棄する(customization が預けた購読の解放)。
            List<Customization.DetailLayout> oldLayouts = _layouts;
            _layouts = new List<Customization.DetailLayout>();

            _root = _entity != null
                ? BuildComponentGroups(_entity)
                : _entities.Count > 0
                    ? BuildCommonComponentGroups(_entities)
                    : BuildFlat();
            if (hadTree)
            {
                ApplyExpanded(_root, expanded, known);
            }
            ApplyWidths(_root);
            WireExpansion(_root);
            Rebuild();

            foreach (Customization.DetailLayout layout in oldLayouts)
            {
                layout.Dispose();
            }
        }

        /// <summary>フラット表示(非エンティティ)の行構築。customization レジストリがあればレイアウト経由。</summary>
        private List<DetailRow> BuildFlat()
        {
            if (_customizations == null || _classes.Count == 0)
            {
                return DetailRowBuilder.Build(Context(), _fields, _targets);
            }
            Customization.DetailLayout layout = BuildLayout(Context(), _classes, _fields, _targets);
            return DetailRowBuilder.Build(Context(), layout);
        }

        /// <summary>customization を解決・適用してレイアウトを確定する(寿命は次のリビルドまで。_layouts が所有)。</summary>
        private Customization.DetailLayout BuildLayout(
            DetailRowContext ctx, IReadOnlyList<ZnClass> classes,
            IReadOnlyList<Property> fields, IReadOnlyList<IPropertyTarget> targets)
        {
            var builder = new Customization.DetailLayoutBuilder(ctx, classes, fields, targets);
            foreach (Customization.IDetailCustomization customization in _customizations!.Resolve(classes))
            {
                // 壊れた customization がパネルごと殺さないよう隔離(contribution と同じ方針)。
                try
                {
                    customization.CustomizeDetails(builder);
                }
                catch (Exception ex)
                {
                    System.Diagnostics.Debug.WriteLine(
                        $"[DetailCustomization] {customization.GetType().Name} failed: {ex.Message}");
                }
            }
            Customization.DetailLayout layout = builder.Freeze();
            _layouts.Add(layout);
            return layout;
        }

        /// <summary>
        /// エンティティの各コンポーネントを見出し行にし、その配下へコンポーネントのカテゴリ/プロパティを組む
        /// (Unity のインスペクタ相当)。展開キーはコンポーネント別に名前空間化してカテゴリ名の衝突を避ける。
        /// </summary>
        /// <summary>クラス定義をレジストリの現行版へ引き直す(ライブ更新後の古い参照対策。無ければそのまま)。</summary>
        private ZnClass LatestClass(ZnClass cls) => _registry.FindClass(cls.Id) ?? cls;

        /// <summary>
        /// コンポーネントの編集対象。エンティティが表示中の文書に属する(索引の個体と参照同一)なら文書付き
        /// (書き込みは文書の編集入口で確定 = Undo・dirty・変更通知が 1 経路。Docs/Design/SceneEditModel.md §3.1)。
        /// 属さない(古い選択など)ときは値を直接編集するだけの従来の対象。
        /// </summary>
        private IPropertyTarget TargetFor(Entity entity, ComponentInstance component) =>
            Document is { } document && document.Index.TryGetEntity(entity.Id, out Entity indexed) && ReferenceEquals(indexed, entity)
                ? new ComponentPropertyTarget(document, entity.Id, component)
                : new DocumentTarget(component.Values);

        private List<DetailRow> BuildComponentGroups(Entity entity)
        {
            // Add/Remove は EntityDocument(このシーンに属するとき)経由でのみ。編集不能なら見出しに削除を出さない。
            bool editable = Document is { } doc && doc.Index.TryGetEntity(entity.Id, out _);

            // 派生エンティティ(Prefab インスタンス)では、テンプレート由来か このインスタンスで足したかを見出しで区別する
            // (判定は Core の一般概念 DerivedFrom だけ。基盤は Prefab を知らない)。
            bool entityDerived = entity.DerivedFrom != null;

            var rows = new List<DetailRow>();
            int index = 0;
            foreach (ComponentInstance comp in entity.Components)
            {
                int slot = index++;
                string prefix = "@comp:" + slot + ":" + comp.Id + "/";
                var header = new DetailRow
                {
                    Kind = DetailRowKind.ComponentHeader,
                    Header = comp.Name,
                    ComponentTypeName = comp.Type.Name,
                    IsExpandable = true,
                    IsExpanded = true,
                    Key = "@comp:" + slot + ":" + comp.Id,
                    Component = comp,
                    IsEditableComponent = editable && AllowsRemove(entity, comp),
                    IsDerivedComponent = comp.DerivedFrom != null,
                    IsAddedComponent = entityDerived && comp.DerivedFrom == null,
                };

                var target = new IPropertyTarget[] { TargetFor(entity, comp) };
                // ComponentInstance.Type は生成時のクラスを保持し続けるため、表示は常にレジストリの
                // 現行定義で組む(C# ホットリロードの overlay 後も最新のプロパティが出る)。
                ZnClass cls = LatestClass(comp.Type);
                IReadOnlyList<Property> fields = _registry.GetAllFields(cls);
                // 解決対象は常にコンポーネントのクラス(エンティティ型ではない)。UE/Unity の
                // コンポーネントインスペクタと同じ = コンポーネント単位で customization が効く。
                List<DetailRow> cats = _customizations != null
                    ? DetailRowBuilder.Build(
                        Context(), BuildLayout(Context(), new[] { cls }, fields, target), prefix, depth: 1)
                    : DetailRowBuilder.Build(Context(), fields, target, prefix, depth: 1);
                foreach (DetailRow cat in cats)
                {
                    header.Children.Add(cat);
                }
                rows.Add(header);
            }
            return rows;
        }

        /// <summary>
        /// 複数エンティティの共通コンポーネント型ごとの見出し + 配下は N 対象の複数値編集。
        /// 型の順序は先頭エンティティのコンポーネント順(Transform が先頭に来る通常配置を保つ)。
        /// 同型が 1 エンティティに複数付く場合は先頭のものを代表にする(Add Component は 1 エンティティ 1 型)。
        /// 見出しに Component を載せない = 削除ボタンは出ない(構造編集は単一選択のみ)。
        /// </summary>
        private List<DetailRow> BuildCommonComponentGroups(IReadOnlyList<Entity> entities)
        {
            var rows = new List<DetailRow>();
            foreach (ComponentInstance lead in entities[0].Components)
            {
                ZnClass cls = LatestClass(lead.Type);
                var targets = new List<IPropertyTarget>(entities.Count);
                bool inAll = true;
                foreach (Entity e in entities)
                {
                    ComponentInstance? match = e.Components.FirstOrDefault(c => LatestClass(c.Type).Id == cls.Id);
                    if (match == null)
                    {
                        inAll = false;
                        break;
                    }
                    targets.Add(TargetFor(e, match));
                }
                if (!inAll || rows.Any(r => r.Key == "@comp:multi:" + cls.Id))
                {
                    continue;
                }
                string prefix = "@comp:multi:" + cls.Id + "/";
                var header = new DetailRow
                {
                    Kind = DetailRowKind.ComponentHeader,
                    Header = lead.Name,
                    ComponentTypeName = lead.Type.Name,
                    IsExpandable = true,
                    IsExpanded = true,
                    Key = "@comp:multi:" + cls.Id,
                };
                IReadOnlyList<Property> fields = _registry.GetAllFields(cls);
                List<DetailRow> cats = _customizations != null
                    ? DetailRowBuilder.Build(
                        Context(), BuildLayout(Context(), new[] { cls }, fields, targets), prefix, depth: 1)
                    : DetailRowBuilder.Build(Context(), fields, targets, prefix, depth: 1);
                foreach (DetailRow cat in cats)
                {
                    header.Children.Add(cat);
                }
                rows.Add(header);
            }
            return rows;
        }

        private static void CollectExpanded(IEnumerable<DetailRow> rows, HashSet<string> set, HashSet<string> known)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable)
                {
                    known.Add(r.Key);
                    if (r.IsExpanded)
                    {
                        set.Add(r.Key);
                    }
                }
                CollectExpanded(r.Children, set, known);
            }
        }

        // 旧ツリーに在った行だけ展開状態を復元する。新規行(追加コンポーネント等)は
        // ビルド時の既定(コンポーネント見出し = 展開)をそのまま残す。
        private static void ApplyExpanded(IEnumerable<DetailRow> rows, HashSet<string> set, HashSet<string> known)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable && known.Contains(r.Key))
                {
                    r.IsExpanded = set.Contains(r.Key);
                }
                ApplyExpanded(r.Children, set, known);
            }
        }

        private void WireExpansion(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow r in rows)
            {
                r.PropertyChanged += OnRowPropertyChanged;
                WireExpansion(r.Children);
            }
        }

        private bool _suppressExpandRebuild;

        private void OnRowPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (!_suppressExpandRebuild && e.PropertyName == nameof(DetailRow.IsExpanded))
            {
                Rebuild();
            }
        }

        /// <summary>指定行のサブツリー(その行 + 子孫)を全展開する。</summary>
        [RelayCommand]
        private void ExpandSubtree(DetailRow? row) => SetSubtreeExpanded(row, true);

        /// <summary>指定行のサブツリー(その行 + 子孫)を全折りたたみする。</summary>
        [RelayCommand]
        private void CollapseSubtree(DetailRow? row) => SetSubtreeExpanded(row, false);

        // サブツリーの展開状態をまとめて設定し、1回だけ平坦化する(Expand/CollapseSubtreeCommand の実体)。
        private void SetSubtreeExpanded(DetailRow? row, bool expanded)
        {
            if (row == null)
            {
                return;
            }
            _suppressExpandRebuild = true;
            SetExpandedRecursive(new[] { row }, expanded);
            _suppressExpandRebuild = false;
            Rebuild();
        }

        private static void SetExpandedRecursive(IEnumerable<DetailRow> rows, bool expanded)
        {
            foreach (DetailRow r in rows)
            {
                if (r.IsExpandable)
                {
                    r.IsExpanded = expanded;
                }
                SetExpandedRecursive(r.Children, expanded);
            }
        }

        /// <summary>値を外部から書き換えた後(ペースト等)に表示を作り直す。</summary>
        public void Refresh() => RebuildAll();

        /// <summary>
        /// **値だけ**の外部変更(ギズモドラッグの Live 反映等)を既存の行/編集子へ再読込させる。
        /// 行ツリーは作り直さない = フォーカス・フライアウト・サムネイル表示を壊さない。
        /// スロットは毎回 document を名前で辿る(SetComponentValuesChange は StructValue の中身だけ
        /// 入れ替える)ので、既存ハンドルの読み直しで最新値が取れる。構造変更(コンポーネント増減・
        /// 削除等)はこれでは追従できない — 呼び分けは DetailPanelRefreshContribution。
        /// </summary>
        public void RefreshValues()
        {
            // 値だけの変更でも、配列の要素数が変わっていれば行の数が合わない(要素の追加・削除の Undo / Redo)。そのときは作り直す。
            if (ArrayShapeChanged(_root))
            {
                RebuildAll();
                return;
            }
            NotifyExternalChanged(_root);
        }

        /// <summary>単一選択の配列行で、要素行の数が今の要素数と食い違っているものがあるか。</summary>
        private static bool ArrayShapeChanged(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow row in rows)
            {
                if (row.Handle is { TargetCount: 1 } handle
                    && handle.Desc.Type.Kind is TypeKind.Array or TypeKind.Set
                    && row.IsExpandable
                    && (handle.AsArray()?.Items.Count ?? 0) != row.Children.Count(child => child.IsArrayElement))
                {
                    return true;
                }
                if (ArrayShapeChanged(row.Children))
                {
                    return true;
                }
            }
            return false;
        }

        private static void NotifyExternalChanged(IEnumerable<DetailRow> rows)
        {
            foreach (DetailRow row in rows)
            {
                row.Handle?.NotifyExternalChanged();
                NotifyExternalChanged(row.Children);
            }
        }

        // ===== Add Component(エンティティ選択時のみ。パネル上部のボタン → SearchPalette)=====

        /// <summary>
        /// パネル上部の「+ コンポーネントを追加」を出す状態か(= 単一エンティティ選択中で、
        /// 候補列挙(factory)と編集入口(document)が揃っている)。アセット詳細など
        /// エンティティ以外の表示ではヘッダごと出ない。
        /// </summary>
        public bool CanAddComponents =>
            _entity is { } entity && _factory != null &&
            Document is { } doc && doc.Index.TryGetEntity(entity.Id, out _);

        /// <summary>
        /// Add Component の候補 1 件。TypeName = 追加コマンドに渡す id、MenuPath = AddComponentMenu のパス
        /// ("Rendering/Light/Point Light"。メニュー木がこの各段をサブメニューにする)。
        /// </summary>
        public sealed record AddComponentCandidate(string TypeName, string MenuPath);

        /// <summary>
        /// Add Component の候補(メニューパス順)。DisallowMultiple で付けられない型は除外する。
        /// 階層化と検索はメニュー木(MenuIds.DetailPanelAddComponentMenu)が担うので、ここは全候補を返すだけ。
        /// </summary>
        public IReadOnlyList<AddComponentCandidate> AddComponentCandidates()
        {
            if (_factory == null || _entity is not { } entity)
            {
                return Array.Empty<AddComponentCandidate>();
            }
            var result = new List<AddComponentCandidate>();
            foreach (string name in _factory.ComponentTypeNames())
            {
                if (!EntityEdits.CanAddComponent(entity, _factory, name)) // 同型は複数可。DisallowMultiple の衝突だけ隠す
                {
                    continue;
                }
                result.Add(new AddComponentCandidate(name, _factory.ComponentMenuPath(name)));
            }
            return result;
        }

        /// <summary>
        /// 選択中エンティティへ指定型のコンポーネントを追加する。実体は
        /// <see cref="EntityEdits"/>(requires 解決 + 同型拒否 + EntityDocument 経由 =
        /// index/undo/dirty 一括。依存込みで Undo 1 段)で、レベル / Prefab の両ホストと外からの操作が同じ経路を通る。
        /// </summary>
        [RelayCommand]
        private void AddComponent(string typeName)
        {
            if (_entity is not { } entity || _factory == null || Document is not { } doc ||
                EntityEdits.AddComponent(doc, entity, _factory, typeName) is not { } component)
            {
                return;
            }
            entity.ActiveComponent = component;
            RebuildAll();
        }

        /// <summary>選択中エンティティからコンポーネントを取り除く(<see cref="EntityEdits"/> → EntityDocument)。</summary>
        [RelayCommand]
        private void RemoveComponent(ComponentInstance component)
        {
            if (_entity is not { } entity || Document is not { } doc || !AllowsRemove(entity, component) ||
                EntityEdits.PlanRemoveComponent(entity, component) is not { Error: null } plan)
            {
                return;
            }
            doc.ApplyLocalChanges(plan.Changes, "Remove Component");
            RebuildAll();
        }

        // ===== コピー/ペースト(右クリックメニューと Ctrl+C / Ctrl+V の共通実体)=====

        /// <summary>ListBox の選択行。Ctrl+C / Ctrl+V の対象(右クリックは対象行を直接渡す)。</summary>
        [ObservableProperty]
        public partial DetailRow? SelectedRow { get; set; }

        /// <summary>選択行の値をコピーできるか(ショートカットの活性判定)。</summary>
        public bool CanCopySelected => SelectedRow?.CanCopy ?? false;

        partial void OnSelectedRowChanged(DetailRow? value) => OnPropertyChanged(nameof(CanCopySelected));

        /// <summary>行の値を JSON 化してクリップボードへ。</summary>
        [RelayCommand(CanExecute = nameof(CanCopyValue))]
        private async Task CopyValueAsync(DetailRow? row)
        {
            if (row?.Handle is { } h && h.Get() is { } value && _clipboard != null)
            {
                await _clipboard.SetTextAsync(PropertyValueJson.Export(value));
            }
        }

        private static bool CanCopyValue(DetailRow? row) => row?.CanCopy ?? false;

        /// <summary>クリップボードの JSON を行の型へ読み込んで値を設定する。</summary>
        [RelayCommand(CanExecute = nameof(CanPasteValue))]
        private async Task PasteValueAsync(DetailRow? row)
        {
            if (row?.Handle is { } h && _clipboard != null)
            {
                string? text = await _clipboard.GetTextAsync();
                if (text != null && PropertyValueJson.Import(text, h.Desc.Type, h.Registry) is { } value)
                {
                    h.Set(value);
                    Refresh();
                }
            }
        }

        private static bool CanPasteValue(DetailRow? row) => row?.Handle is { ReadOnly: false };

        /// <summary>行の表示名をクリップボードへ。</summary>
        [RelayCommand]
        private async Task CopyNameAsync(DetailRow? row)
        {
            if (row != null && _clipboard != null)
            {
                await _clipboard.SetTextAsync(row.Header);
            }
        }

        partial void OnSearchTextChanged(string value) => Rebuild();

        /// <summary>ツリーを可視行に平坦化して Rows を作り直す(展開状態 + 検索を反映)。</summary>
        private void Rebuild()
        {
            Rows.Clear();
            string filter = SearchText?.Trim() ?? string.Empty;
            bool hasFilter = filter.Length > 0;
            foreach (DetailRow cat in _root)
            {
                AddVisible(cat, hasFilter, filter);
            }
        }

        private void AddVisible(DetailRow row, bool hasFilter, string filter)
        {
            if (hasFilter && !Matches(row, filter))
            {
                return;
            }
            Rows.Add(row);

            // 検索中は一致を見せるため常に展開扱い。
            bool expanded = hasFilter || (row.IsExpandable && row.IsExpanded);
            if (expanded)
            {
                foreach (DetailRow child in row.Children)
                {
                    AddVisible(child, hasFilter, filter);
                }
            }
        }

        private static bool Matches(DetailRow row, string filter)
        {
            // カスタム行で検索キーが無いものは常に表示(アクション行がフィルタで黙って消えるのを防ぐ。
            // 単純な Contains だと空文字列は何にもマッチせず消える)。
            if (row.IsCustom && row.SearchText.Length == 0)
            {
                return true;
            }
            if ((row.IsProperty || row.IsCustom) &&
                row.SearchText.Contains(filter, StringComparison.OrdinalIgnoreCase))
            {
                return true;
            }
            foreach (DetailRow child in row.Children)
            {
                if (Matches(child, filter))
                {
                    return true;
                }
            }
            return false;
        }

        // デモ用オブジェクト A。
        private static StructValue BuildDemoDocumentA(TypeRegistry registry, ZnClass cls)
        {
            StructValue doc = DefaultValues.ForClass(registry, cls);
            if (doc.Field("RelativeLocation") is StructValue loc)
            {
                loc.Fields["X"] = new ScalarValue(120.0);
                loc.Fields["Z"] = new ScalarValue(30.0);
            }
            doc.Fields["Mobility"] = new EnumValue(2); // Movable
            doc.Fields["BoundsScale"] = new ScalarValue(1.0);
            doc.Fields["bCastShadow"] = new ScalarValue(true);
            SetColor(doc, 0.2, 0.6, 1.0, 1.0);
            if (doc.Field("ComponentTags") is ArrayValue tags)
            {
                tags.Items.Add(new ScalarValue("Player"));
                tags.Items.Add(new ScalarValue("Spawn"));
            }
            return doc;
        }

        // デモ用オブジェクト B。A と一部だけ値を変えて「複数の値」/「-」を見せる。
        private static StructValue BuildDemoDocumentB(TypeRegistry registry, ZnClass cls)
        {
            StructValue doc = DefaultValues.ForClass(registry, cls);
            if (doc.Field("RelativeLocation") is StructValue loc)
            {
                loc.Fields["X"] = new ScalarValue(120.0); // X は A と同じ
                loc.Fields["Z"] = new ScalarValue(50.0);  // Z は異なる → 「—」
            }
            doc.Fields["Mobility"] = new EnumValue(0);     // Static(A と異なる) → 空「複数の値」
            doc.Fields["BoundsScale"] = new ScalarValue(2.0); // 異なる → 「複数の値」
            doc.Fields["bCastShadow"] = new ScalarValue(false); // 異なる → CheckBox「-」
            SetColor(doc, 0.2, 0.6, 1.0, 1.0);                 // 同じ
            if (doc.Field("ComponentTags") is ArrayValue tags)
            {
                tags.Items.Add(new ScalarValue("Player"));
            }
            return doc;
        }

        private static void SetColor(StructValue doc, double r, double g, double b, double a)
        {
            if (doc.Field("OverlayColor") is StructValue color)
            {
                color.Fields["R"] = new ScalarValue(r);
                color.Fields["G"] = new ScalarValue(g);
                color.Fields["B"] = new ScalarValue(b);
                color.Fields["A"] = new ScalarValue(a);
            }
        }

        /// <summary>現在のレイアウト(customization が預けた購読)を解放する。窓を閉じるホストが呼ぶ。</summary>
        private bool _disposed;

        private void OnRegistryOverlayApplied() => Avalonia.Threading.Dispatcher.UIThread.Post(() =>
        {
            if (!_disposed)
            {
                RebuildAll(); // 行は最新スキーマ(Latest 解決)で組み直される。展開状態は RebuildAll が保持
            }
        });

        public void Dispose()
        {
            _disposed = true;
            _registry.OverlayApplied -= OnRegistryOverlayApplied;
            foreach (Customization.DetailLayout layout in _layouts)
            {
                layout.Dispose();
            }
            _layouts.Clear();
        }
    }
}
