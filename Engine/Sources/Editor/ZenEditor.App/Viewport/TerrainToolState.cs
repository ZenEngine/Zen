using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Terrain;

namespace ZenEditor.App.Viewport
{
    /// <summary>Terrain パネルに出す編集層 1 枚(ProceduralLandscape.md §8.2 (g))。</summary>
    public sealed record TerrainLayerInfo(
        AssetId Id, string Name, TerrainEditLayerKind Kind, bool Visible, bool Locked, float HeightAlpha,
        bool IsTarget, bool Selectable, string Status);

    /// <summary>Field の行の操作(TerrainFields.md §3)。</summary>
    public enum TerrainFieldRowOp : byte
    {
        AddPaint,
        AddReference,
        Delete,
        /** 1 つ上へ(= 後に適用)。 */
        MoveUp,
        MoveDown,
    }

    /// <summary>Terrain パネルからの層の操作(段階 3。実体は TerrainEditContribution・Undo 1 段ずつ)。</summary>
    public enum TerrainLayerOp : byte
    {
        ToggleVisible,
        ToggleLock,
        /** 1 つ上へ(= 後に適用。添字 +1)。パネルは上の行ほど後に適用される層。 */
        MoveUp,
        /** 1 つ下へ(= 先に適用。添字 −1)。 */
        MoveDown,
        SetHeightAlpha,
        Delete,
    }

    /// <summary>
    /// 地形ツールの表示用の状態(対象の地形・編集層の一覧・侵食ベイクの進捗)。書き手は TerrainEditContribution だけで、
    /// Terrain パネルは読むだけ(操作は要求イベント / コマンドで返す)。ブラシの宣言的状態は <see cref="ViewportService.TerrainBrush"/>。
    /// </summary>
    public sealed class TerrainToolState
    {
        public string TerrainName { get; private set; } = string.Empty;
        public IReadOnlyList<TerrainLayerInfo> Layers { get; private set; } = Array.Empty<TerrainLayerInfo>();
        public string ErosionStatus { get; private set; } = string.Empty;

        /// <summary>WorldData ペイント層 0..3 の表示名(Terrain パネルの「塗る」属性)。</summary>
        public IReadOnlyList<string> PaintAttributeNames { get; private set; } = Array.Empty<string>();

        /// <summary>編集中のレイヤーの実体(詳細パネルの編集対象。無ければ null)。</summary>
        public TerrainEditLayer? TargetLayer { get; private set; }

        /// <summary>上のどれかが変わったとき(呼ばれるスレッドは書き手 = UI スレッド)。</summary>
        public event Action? Changed;

        /// <summary>パネルで層が選ばれたとき(TerrainEditContribution が検証してブラシ状態へ写す)。</summary>
        public event Action<AssetId>? SelectLayerRequested;

        public void Publish(string terrainName, IReadOnlyList<TerrainLayerInfo> layers, TerrainEditLayer? targetLayer = null,
            IReadOnlyList<string>? paintAttributeNames = null)
        {
            paintAttributeNames ??= PaintAttributeNames;
            if (TerrainName == terrainName && Layers.SequenceEqual(layers) && ReferenceEquals(TargetLayer, targetLayer)
                && PaintAttributeNames.SequenceEqual(paintAttributeNames))
            {
                return;
            }
            TerrainName = terrainName;
            Layers = layers;
            TargetLayer = targetLayer;
            PaintAttributeNames = paintAttributeNames;
            Changed?.Invoke();
        }

        /// <summary>
        /// 属性のスタック(§13.20)。添字 = <see cref="TerrainAttributeChoices.Choices"/> の並び(塗りモードの属性の行と同じ)。行は上ほど後に適用。
        /// </summary>
        public IReadOnlyList<IReadOnlyList<TerrainStackRow>> AttributeStacks { get; private set; } = Array.Empty<IReadOnlyList<TerrainStackRow>>();

        /// <summary>マテリアルのスタック(§13.20。編集層の逆順 → 取り込み ID マップ)。</summary>
        public IReadOnlyList<TerrainStackRow> MaterialStack { get; private set; } = Array.Empty<TerrainStackRow>();

        public void PublishStacks(IReadOnlyList<IReadOnlyList<TerrainStackRow>> attributeStacks, IReadOnlyList<TerrainStackRow> materialStack)
        {
            bool same = MaterialStack.SequenceEqual(materialStack) && AttributeStacks.Count == attributeStacks.Count;
            for (int i = 0; same && i < attributeStacks.Count; i++)
            {
                same = AttributeStacks[i].SequenceEqual(attributeStacks[i]);
            }
            if (same)
            {
                return;
            }
            AttributeStacks = attributeStacks;
            MaterialStack = materialStack;
            Changed?.Invoke();
        }

        /// <summary>スタックの行の目 / 錠の要求(key = <see cref="TerrainStackRow.Key"/>。実体は TerrainEditContribution・Undo 1 段)。</summary>
        public event Action<string, TerrainStackToggle>? StackToggleRequested;

        public void RequestStackToggle(string key, TerrainStackToggle what) => StackToggleRequested?.Invoke(key, what);

        /// <summary>
        /// Field の行の追加 / 削除 / 並べ替えの要求(TerrainFields.md §3。実体は TerrainEditContribution・Undo 1 段)。
        /// Add*: fieldId の Field の一番上へ(source = 参照元)。Delete / Move*: rowId の行。
        /// </summary>
        public event Action<TerrainFieldRowOp, Guid, Guid, string?>? FieldRowOpRequested;

        public void RequestFieldRowOp(TerrainFieldRowOp op, Guid fieldId, Guid rowId, string? source = null) =>
            FieldRowOpRequested?.Invoke(op, fieldId, rowId, source);

        /// <summary>詳細パネルで Field の行の値が変わった(Undo は詳細パネルが積む。TerrainEditContribution が dirty 化とライブ cook)。</summary>
        public event Action<TerrainFieldRow>? FieldRowEdited;

        public void NotifyFieldRowEdited(TerrainFieldRow row) => FieldRowEdited?.Invoke(row);

        /// <summary>詳細パネルでレイヤーの値が変わった(TerrainEditContribution が dirty 化と表示への追従をする)。</summary>
        public event Action<TerrainEditLayer>? LayerEdited;

        public void NotifyLayerEdited(TerrainEditLayer layer) => LayerEdited?.Invoke(layer);

        /// <summary>侵食ベイクの要求(TerrainEditContribution が Erosion レイヤーの 不透明度 × 単位 を差分の単位にして送る)。</summary>
        public event Action<ZenEditor.Ipc.TerrainErosionBakeOptions>? ErosionBakeRequested;

        public void RequestErosionBake(ZenEditor.Ipc.TerrainErosionBakeOptions options) => ErosionBakeRequested?.Invoke(options);

        public void SetErosionStatus(string text)
        {
            if (ErosionStatus == text)
            {
                return;
            }
            ErosionStatus = text;
            Changed?.Invoke();
        }

        public void RequestSelectLayer(AssetId id) => SelectLayerRequested?.Invoke(id);

        /// <summary>層の操作の要求(value = SetHeightAlpha の値)。</summary>
        public event Action<AssetId, TerrainLayerOp, float>? LayerOpRequested;

        public void RequestLayerOp(AssetId id, TerrainLayerOp op, float value = 0.0f) => LayerOpRequested?.Invoke(id, op, value);

        /// <summary>
        /// 地形アセットがブラシ以外の経路(レベルの TerrainSplineComponent の同期・WorldData ペイント = §13)で変わった。
        /// TerrainEditContribution が受けて表示へ写す(未アタッチなら今の地形をアタッチする)。
        /// previousSplines = 変更前の生成物スプライン(深いコピー。スプライン同期だけが渡す)。渡されたときは
        /// セクタ差分ライブ反映(§13.10)が使える。null = それ以外の変更(ライブ cook の指紋で判断)。
        /// </summary>
        public event Action<TerrainAsset, IReadOnlyList<TerrainSpline>?, IReadOnlyList<TerrainPatch>?>? TerrainAssetChanged;

        /// <summary>
        /// 地形アセットの中身が変わった。previousSplines / previousPatches = ランタイムが表示している生成物(セクタ差分 §13.10 の「旧」。
        /// null = 不明 → ライブ cook)。片方だけ渡す = もう片方は変わっていない(今の中身が旧)。
        /// </summary>
        public void NotifyTerrainAssetChanged(TerrainAsset terrain, IReadOnlyList<TerrainSpline>? previousSplines = null,
            IReadOnlyList<TerrainPatch>? previousPatches = null)
        {
            TerrainAssetChanged?.Invoke(terrain, previousSplines, previousPatches);
            TerrainContentChanged?.Invoke(terrain.AssetId);
        }

        /// <summary>
        /// 地形アセットの中身が変わった(高さのストローク / Undo / 層の操作 / 塗り / 生成物 / 設定。**どれでも**)。読み手 = 中身に従う派生物
        /// (焼き込み配置のライブ焼き直し等)。ランタイムの表示の更新(ライブ cook / セクタ差分)は <see cref="TerrainAssetChanged"/> と各経路が別に行う。
        /// </summary>
        public event Action<AssetId>? TerrainContentChanged;

        public void NotifyTerrainContentChanged(AssetId terrainId) => TerrainContentChanged?.Invoke(terrainId);

        /// <summary>層の名前変更の要求(行のその場編集 / F2 / 右クリック「Rename」の確定)。</summary>
        public event Action<AssetId, string>? RenameLayerRequested;

        public void RequestRenameLayer(AssetId id, string name) => RenameLayerRequested?.Invoke(id, name);

        /// <summary>層を EditLayers の添字 index へ動かす要求(行のドラッグ)。</summary>
        public event Action<AssetId, int>? MoveLayerToRequested;

        public void RequestMoveLayerTo(AssetId id, int index) => MoveLayerToRequested?.Invoke(id, index);
    }
}
