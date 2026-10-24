using System;
using System.Collections.Generic;
using System.IO;
using Avalonia.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.Primitives;
using ZenEditor.Reflection;

namespace ZenEditor.App.Details
{
    /// <summary>
    /// MeshComponent(と派生: StaticMesh/SkinnedMesh)の詳細パネル customization。
    /// 上書きマテリアルを「配列」ではなく<b>メッシュの slot 1 個 = 1 行</b>で見せる。
    ///
    /// <para>素の配列行だと (a) 行数が上書き済みの数でしかなく、空いている slot が存在しないように見える、
    /// (b) 行名がインデックスだけで、どの slot を差し替えているのか読めない、という2点が不便だった。
    /// ここは slot 名(FBX のマテリアル名)で行を並べ、各行を配列の同 index へ結びつける。</para>
    ///
    /// <para>slot 構成はメッシュアセット(.znasset)の中にしかないので <see cref="MeshMaterialSlotCache"/>
    /// 越しに同期で引く。<b>分からないときは何もしない</b>(= 汎用の配列行がそのまま出る)— 複数選択・
    /// メッシュ未設定・背景ロード中・slot を持たないメッシュはすべてこの退避路を通る。</para>
    /// </summary>
    internal sealed class MeshComponentDetails : IDetailCustomization
    {
        private const string MaterialsProperty = "_overrideMaterials";
        private const string MeshProperty = "_mesh";
        private const string MaterialsCategory = "Materials";

        private readonly IPropertyEditorRegistry _editors;
        private readonly MeshMaterialSlotCache _slots;
        private readonly IAssetRegistry _assets;

        public MeshComponentDetails(
            IPropertyEditorRegistry editors, MeshMaterialSlotCache slots, IAssetRegistry assets)
        {
            _editors = editors;
            _slots = slots;
            _assets = assets;
        }

        public void CustomizeDetails(IDetailLayoutBuilder builder)
        {
            PropertyHandle? materials = builder.GetProperty(MaterialsProperty);
            ZnTypeRef? element = materials?.Desc.Type.Element;
            if (materials == null || element == null)
            {
                return;
            }
            // 複数選択は slot 構成が対象ごとに違いうるので触らない(汎用の配列行も複数選択では畳む)。
            if (builder.SelectedTargets.Count != 1)
            {
                return;
            }
            PropertyHandle? meshHandle = builder.GetProperty(MeshProperty);
            if (meshHandle != null)
            {
                // slot 行は「構築時のメッシュ」から組む。メッシュを差し替えたら(ユーザー編集・Undo/外部変更
                // とも)旧メッシュの slot 名/既定を映し続けるので、作り直して新メッシュに追従させる。
                // **値が変わったときだけ**: ExternalChanged は「外で何か変わったので読み直して」の合図で、値が同じでも来る
                // (RefreshValues は全行へ配る)。無条件に作り直すと、ギズモのドラッグ(Transform の Live が 30Hz)のたびに
                // 詳細パネル全体を組み直して UI スレッドが詰まり、値が数秒遅れて追いつく + 非常に重い、になっていた。
                string? builtMesh = meshHandle.GetString();
                void RebuildIfMeshChanged()
                {
                    if (meshHandle.GetString() != builtMesh)
                    {
                        builder.RequestRebuild();
                    }
                }
                meshHandle.Changed += RebuildIfMeshChanged;
                meshHandle.ExternalChanged += RebuildIfMeshChanged;
                builder.OwnDisposable(new Unsubscriber(() =>
                {
                    meshHandle.Changed -= RebuildIfMeshChanged;
                    meshHandle.ExternalChanged -= RebuildIfMeshChanged;
                }));
            }
            if (!AssetId.TryParse(meshHandle?.GetString(), out AssetId mesh) || !mesh.IsValid)
            {
                return; // メッシュ未設定 = slot 数が決まらない(設定されたら上の購読で組み直す)
            }

            IReadOnlyList<MeshMaterialSlot>? slots = _slots.TryGet(mesh);
            if (slots == null)
            {
                // 背景ロード中。届いたら(このメッシュのときだけ)作り直す。購読はレイアウト寿命。
                void OnSlotsChanged(AssetId id)
                {
                    if (id == mesh)
                    {
                        builder.RequestRebuild();
                    }
                }
                _slots.Changed += OnSlotsChanged;
                builder.OwnDisposable(new Unsubscriber(() => _slots.Changed -= OnSlotsChanged));
                return;
            }
            if (slots.Count == 0)
            {
                return; // slot を持たない(未 import / メッシュ以外の参照)
            }

            // 全 slot の編集子を先に作る。1 つでも作れない(アセット参照として解釈できない)なら
            // 汎用の配列行を残す — 配列を隠した上で編集手段が無い状態だけは作らない。
            var rows = new List<(string Name, PropertyHandle Handle, Control Editor, string Tip)>(slots.Count);
            for (int i = 0; i < slots.Count; i++)
            {
                PropertyHandle handle = OverrideHandle(builder, materials, element, i, slots[i].DefaultMaterial);
                Control? editor = _editors.Create(handle);
                if (editor == null)
                {
                    return;
                }
                string name = string.IsNullOrWhiteSpace(slots[i].ImportedName)
                    ? $"Element {i}"
                    : slots[i].ImportedName;
                rows.Add((name, handle, editor, SlotTip(materials, i, slots[i].DefaultMaterial)));
            }

            builder.HideProperty(MaterialsProperty);
            IDetailCategoryBuilder category = builder.EditCategory(MaterialsCategory);
            foreach ((string name, PropertyHandle handle, Control editor, string tip) in rows)
            {
                ToolTip.SetTip(editor, tip);
                category.AddCustomRow("slot:" + name)
                    .NameText(name)
                    .FilterString(name + " material マテリアル")
                    .ValueContent(editor)
                    .BoundTo(handle);
            }
        }

        /// <summary>
        /// 上書き配列の index 番目を読み書きするハンドル。
        ///
        /// <para><b>読みは「実際に描かれるマテリアル」</b>= 上書きがあればそれ、無ければメッシュ側の割当。
        /// 配列をそのまま映すと、画面には出ているのに欄が None という嘘になる(上書き配列は空が既定なので
        /// ほとんどの行がそうなる)。行の意味は「この slot に何が乗るか」で、書けば上書き・None を選べば
        /// メッシュ既定へ戻る。</para>
        ///
        /// <para>書きは実ハンドル(<paramref name="materials"/>)の Set へ委ねる — Undo 記録・
        /// ランタイムへの再送(ValueChanged)・write-through はそちらに乗っている。<b>配列より slot が
        /// 多いのが普通</b>(末尾しか埋まっていない配列でも全 slot を見せる)なので、書くときだけ
        /// 必要な長さまで伸ばす。</para>
        /// </summary>
        private static PropertyHandle OverrideHandle(
            IDetailLayoutBuilder builder, PropertyHandle materials, ZnTypeRef element, int index,
            AssetId meshDefault)
        {
            PropertyValue Empty() => DefaultValues.ForType(builder.Registry, element);

            PropertyValue Read() => Override(materials, index)
                ?? new ScalarValue(meshDefault.IsValid ? meshDefault.ToString() : string.Empty);

            void Write(PropertyValue value)
            {
                if (materials.AsArray() is not { } current)
                {
                    return;
                }
                // メッシュ既定と同じものを選んだら上書きにしない(表示は変わらないのに差分だけ増える)。
                bool clearing = PropertyValueComparer.Equal(value, Empty())
                    || (meshDefault.IsValid
                        && PropertyValueComparer.Equal(value, new ScalarValue(meshDefault.ToString())));
                var edited = (ArrayValue)current.Clone();
                while (edited.Items.Count <= index)
                {
                    edited.Items.Add(Empty());
                }
                edited.Items[index] = clearing ? Empty() : value;
                // 末尾の空上書きは意味を持たない(無効 Guid = メッシュ既定)。伸ばしたまま残さない。
                while (edited.Items.Count > 0 && PropertyValueComparer.Equal(edited.Items[^1], Empty()))
                {
                    edited.Items.RemoveAt(edited.Items.Count - 1);
                }
                materials.Set(edited);
                if (clearing)
                {
                    // 編集子は「None を選んだ」表示のまま。読みはメッシュ既定へ戻るので作り直して合わせる。
                    builder.RequestRebuild();
                }
            }

            // Undo は実ハンドル側で積まれるので、こちらのセッションには履歴を渡さない(二重記録の回避)。
            var desc = new Property { Name = $"{MaterialsProperty}[{index}]", Type = element };
            return new PropertyHandle(builder.Registry, desc, new PropertyValueSlot(Read, Write));
        }

        /// <summary>この slot の上書き値。未上書きなら null(空の要素も「上書きなし」として扱う)。</summary>
        private static PropertyValue? Override(PropertyHandle materials, int index)
        {
            if (materials.AsArray() is not { } array || index >= array.Items.Count)
            {
                return null;
            }
            PropertyValue value = array.Items[index];
            return value is ScalarValue scalar && string.IsNullOrEmpty(scalar.AsString()) ? null : value;
        }

        /// <summary>行が今どちらを指しているか(メッシュ既定のままか、このコンポーネントの上書きか)。</summary>
        private string SlotTip(PropertyHandle materials, int index, AssetId meshDefault)
        {
            string name = meshDefault.IsValid && _assets.TryGetAsset(meshDefault, out AssetRecord record)
                ? Path.GetFileNameWithoutExtension(record.Path)
                : "(なし)";
            return Override(materials, index) != null
                ? $"このコンポーネントで上書き中。None を選ぶとメッシュ既定 {name} へ戻る"
                : $"メッシュ既定 {name}(このコンポーネントでは上書きしていない)";
        }

        /// <summary>購読解除を <see cref="IDetailLayoutBuilder.OwnDisposable"/> へ預けるための薄い包み。</summary>
        private sealed class Unsubscriber : IDisposable
        {
            private readonly Action _dispose;

            public Unsubscriber(Action dispose) => _dispose = dispose;

            public void Dispose() => _dispose();
        }
    }

    /// <summary>
    /// MeshComponent への登録宣言。RegisterServices 時に DI へ入る(パネル VM の初回ビルドに間に合わせる)。
    /// </summary>
    internal sealed class MeshComponentDetailsRegistration : IDetailCustomizationRegistration
    {
        private readonly IPropertyEditorRegistry _editors;
        private readonly MeshMaterialSlotCache _slots;
        private readonly IAssetRegistry _assets;

        public MeshComponentDetailsRegistration(
            IPropertyEditorRegistry editors, MeshMaterialSlotCache slots, IAssetRegistry assets)
        {
            _editors = editors;
            _slots = slots;
            _assets = assets;
        }

        public TypeId ClassId => "MeshComponent";

        public IDetailCustomization Create() => new MeshComponentDetails(_editors, _slots, _assets);
    }
}
