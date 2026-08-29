using System;
using System.Collections.Generic;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;

namespace ZenEditor.DetailPanel
{
    /// <summary>
    /// 1プロパティの編集ハンドル。複数選択に対応し、N 個の対象スロット(<see cref="IValueSlot"/>)を束ねる。
    /// 裏取り(C# リフレクション or スキーマ)はスロットが吸収するので、ここは値の読み書き・Undo・子展開だけを担う。
    /// <see cref="Set"/> はスナップショット(Clone)で Undo を記録する(<see cref="IUndoService"/> 注入時)。
    /// </summary>
    public sealed class PropertyHandle
    {
        private readonly IValueSlot[] _slots;
        private readonly PropertyHandle? _parent;
        private readonly IUndoService? _undo;
        private readonly Action? _refresh;

        private bool _live;                  // ライブ編集(スクラブ等)中: Set は反映+Notify するが Undo は積まない
        private PropertyValue?[]? _liveOlds; // ライブ編集開始時の各対象スナップショット(確定時に1件だけ Push)

        public PropertyHandle(
            TypeRegistry registry, Property desc, IValueSlot[] slots,
            IUndoService? undo = null, Action? refresh = null, PropertyHandle? parent = null)
        {
            Registry = registry;
            Desc = desc;
            _slots = slots;
            _undo = undo;
            _refresh = refresh;
            _parent = parent;
        }

        /// <summary>単一対象用の簡易コンストラクタ。</summary>
        public PropertyHandle(TypeRegistry registry, Property desc, IValueSlot slot)
            : this(registry, desc, new[] { slot })
        {
        }

        public TypeRegistry Registry { get; }
        public Property Desc { get; }

        /// <summary>束ねている対象の数(複数選択数)。</summary>
        public int TargetCount => _slots.Length;

        /// <summary>編集ジェスチャを束ねるための Undo サービス(注入されていれば)。</summary>
        public IUndoService? Undo => _undo;

        /// <summary>値が変わったとき(自分の Set もしくは子の変更)。</summary>
        public event Action? Changed;

        /// <summary>
        /// 外部(ランタイムのギズモドラッグ等、document 経由)で値が変わったとき。編集子はスロットを
        /// 読み直して表示だけ更新する。<see cref="Changed"/> とは別系統 — あちらは「ユーザー編集」で
        /// ランタイムへの再送(ScenePropertyDirtyContribution)まで走るため、外部変更に流用するとエコーする。
        /// </summary>
        public event Action? ExternalChanged;

        /// <summary>外部変更を編集子へ通知する(行ツリーは作り直さない)。発火元は DetailPanelViewModel.RefreshValues。</summary>
        public void NotifyExternalChanged() => ExternalChanged?.Invoke();

        public bool ReadOnly => Desc.HasFlag(PropertyFlags.ReadOnly) || Desc.HasFlag(PropertyFlags.EditConst);

        public PropertyValue? Get() => _slots.Length > 0 ? _slots[0].Get() : null;

        /// <summary>
        /// **いずれかの**対象が基準値と異なるか。行の変更マーク(IsModified)/Reset 表示の判定に使う。
        /// <see cref="Get"/> は代表値(先頭対象)しか返さないため、複数選択で 2 番目以降だけが
        /// 変更されているケースは Get 比較では検出できない — こちらを使うこと。
        /// </summary>
        public bool AnyDiffersFrom(PropertyValue origin)
        {
            foreach (IValueSlot slot in _slots)
            {
                if (!PropertyValueComparer.Equal(slot.Get(), origin))
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>複数対象で値が一致しない(「複数の値」表示)。最初の相違で早期終了。</summary>
        public bool HasMultipleValues()
        {
            if (_slots.Length <= 1)
            {
                return false;
            }
            PropertyValue? first = _slots[0].Get();
            for (int i = 1; i < _slots.Length; i++)
            {
                if (!PropertyValueComparer.Equal(first, _slots[i].Get()))
                {
                    return true;
                }
            }
            return false;
        }

        public void Set(PropertyValue value)
        {
            // 全対象が既に同値なら no-op(無駄な Undo を作らない)。
            bool changed = false;
            for (int i = 0; i < _slots.Length; i++)
            {
                if (!PropertyValueComparer.Equal(_slots[i].Get(), value))
                {
                    changed = true;
                    break;
                }
            }
            if (!changed)
            {
                return;
            }

            if (_live)
            {
                // ライブ編集中(スクラブ): ランタイムへ反映(Notify)するが Undo 履歴は積まない。
                // 履歴には EndLiveEdit で「開始前→確定値」の1件だけを積む。
                ApplyAll(value);
                Notify();
                return;
            }

            if (_undo == null || _undo.IsRestoring)
            {
                ApplyAll(value);
                Notify();
                return;
            }

            // 変更前を対象ごとにスナップショット(Memento)。
            var olds = new PropertyValue?[_slots.Length];
            for (int i = 0; i < _slots.Length; i++)
            {
                olds[i] = _slots[i].Get()?.Clone();
            }
            PropertyValue snapshot = value.Clone();

            ApplyAll(value);
            Notify();

            Action? refresh = _refresh;
            // Undo/Redo でも Notify() を呼ぶ。値スロットへ書き戻すだけだと handle.Changed(→ ValueChanged →
            // ScenePropertyDirtyContribution → SceneSync.ResyncEntityComponents)が発火せず、ランタイム replica が
            // 復元されない(編集は Notify するのに Undo は Notify しない非対称が原因)。
            _undo.Push("Edit " + Desc.EffectiveDisplayName,
                undo: () => { ApplyEach(olds); Notify(); refresh?.Invoke(); },
                redo: () => { ApplyAll(snapshot); Notify(); refresh?.Invoke(); });
        }

        private void ApplyAll(PropertyValue value)
        {
            // 対象間でインスタンスを共有しないよう各対象へ Clone を流す。
            foreach (IValueSlot slot in _slots)
            {
                slot.Set(value.Clone());
            }
        }

        private void ApplyEach(PropertyValue?[] perTarget)
        {
            for (int i = 0; i < _slots.Length && i < perTarget.Length; i++)
            {
                if (perTarget[i] is { } v)
                {
                    _slots[i].Set(v.Clone());
                }
            }
        }

        /// <summary>
        /// ライブ編集(NumericBox スクラブ等)を開始する。以後の <see cref="Set"/> はランタイムへ反映(Notify)するが
        /// Undo 履歴には積まない。確定は <see cref="EndLiveEdit"/> で行い、そこで「開始前→確定値」を1件だけ積む。
        /// </summary>
        public void BeginLiveEdit()
        {
            if (_live)
            {
                return;
            }
            _live = true;
            _liveOlds = new PropertyValue?[_slots.Length];
            for (int i = 0; i < _slots.Length; i++)
            {
                _liveOlds[i] = _slots[i].Get()?.Clone();
            }
        }

        /// <summary>ライブ編集を確定する。開始前と値が変わっていれば before→after の Undo を1件だけ積む(無変化なら積まない)。</summary>
        public void EndLiveEdit()
        {
            if (!_live)
            {
                return;
            }
            _live = false;
            PropertyValue?[]? olds = _liveOlds;
            _liveOlds = null;

            if (olds == null || _undo == null || _undo.IsRestoring)
            {
                return;
            }

            var news = new PropertyValue?[_slots.Length];
            bool changed = false;
            for (int i = 0; i < _slots.Length && i < olds.Length; i++)
            {
                news[i] = _slots[i].Get()?.Clone();
                if (!PropertyValueComparer.Equal(olds[i], news[i]))
                {
                    changed = true;
                }
            }
            if (!changed)
            {
                return; // 実質変化なし=履歴に載せない
            }

            Action? refresh = _refresh;
            _undo.Push("Edit " + Desc.EffectiveDisplayName,
                undo: () => { ApplyEach(olds); Notify(); refresh?.Invoke(); },
                redo: () => { ApplyEach(news); Notify(); refresh?.Invoke(); });
        }

        private void Notify()
        {
            Changed?.Invoke();
            _parent?.Changed?.Invoke();
        }

        // ---- スカラ型付きアクセサ(代表値 get / 全対象 set) ----
        public bool GetBool() => (Get() as ScalarValue)?.AsBool() ?? false;
        public void SetBool(bool v) => Set(new ScalarValue(v));

        public double GetDouble() => (Get() as ScalarValue)?.AsDouble() ?? 0;
        public void SetDouble(double v) => Set(new ScalarValue(v));

        public long GetInt() => (Get() as ScalarValue)?.AsInt() ?? 0;
        public void SetInt(long v) => Set(new ScalarValue(v));

        public string GetString() => (Get() as ScalarValue)?.AsString() ?? string.Empty;
        public void SetString(string v) => Set(new ScalarValue(v));

        public long GetEnum() => (Get() as EnumValue)?.Underlying ?? 0;
        public void SetEnum(long v) => Set(new EnumValue(v));

        // ---- 配列の構造操作(要素 add/remove/move)。スロット越しに read-modify-write する ----

        /// <summary>現在の配列値(無ければ null)。</summary>
        public ArrayValue? AsArray() => Get() as ArrayValue;

        /// <summary>変更した配列値をスロットへ書き戻す(構造変更は Undo を作らず即時反映)。</summary>
        public void CommitArray(ArrayValue array)
        {
            _slots[0].Set(array);
            Notify();
        }

        /// <summary>struct の子フィールド / array の要素ハンドルを列挙する(複数対象対応)。</summary>
        public IEnumerable<PropertyHandle> Children()
        {
            switch (Desc.Type.Kind)
            {
                case TypeKind.Struct:
                    if (Desc.Type.StructId is { } sid && Registry.FindStruct(sid) is { } st)
                    {
                        foreach (Property f in st.Fields)
                        {
                            var childSlots = new IValueSlot[_slots.Length];
                            for (int i = 0; i < _slots.Length; i++)
                            {
                                childSlots[i] = _slots[i].Child(f);
                            }
                            yield return new PropertyHandle(Registry, f, childSlots, _undo, _refresh, this);
                        }
                    }
                    break;

                case TypeKind.Array:
                case TypeKind.Set:
                    // 配列の要素編集は単一対象のときだけ(複数対象では展開しない)。
                    if (_slots.Length == 1 && AsArray() is { } av && Desc.Type.Element is { } elem)
                    {
                        for (int i = 0; i < av.Items.Count; i++)
                        {
                            var desc = new Property { Name = $"[{i}]", Type = elem };
                            yield return new PropertyHandle(Registry, desc,
                                new[] { _slots[0].Element(i) }, _undo, _refresh, this);
                        }
                    }
                    break;
            }
        }
    }
}
