using System;
using System.Collections.Generic;
using ZenEditor.UndoRedo;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// UI-independent editing of one property across one or more value slots. Snapshots belong to the
    /// change records; callers supply the lifetime of a gesture and the notification for its targets.
    /// Slots must continue to resolve the same logical targets while their history is retained.
    /// <para>
    /// スロットが全部同じ持ち主(<see cref="IValueSlotOwner"/>)を持つときは、記録を自分で持たずに持ち主の編集入口で確定する
    /// (Docs/Design/SceneEditModel.md §3.2)。Undo / Redo は持ち主の変更として起き、表示はその変更通知で追従する。
    /// </para>
    /// </summary>
    public sealed class PropertyEditSession : IDisposable
    {
        private readonly IValueSlot[] _slots;
        private readonly IUndoRedo? _history;
        private readonly string _label;
        private readonly Action<UndoOrigin>? _changed;
        private readonly bool _affectsContent;
        private readonly IValueSlotOwner? _owner;
        private readonly IOwnedValueSlot[]? _ownedSlots;
        private IUndoTransaction? _gesture;
        private PropertyValue?[]? _untrackedGestureStart;

        public PropertyEditSession(IValueSlot[] slots, IUndoRedo? history = null,
            string label = "Edit Property", Action<UndoOrigin>? changed = null, bool affectsContent = true)
        {
            ArgumentNullException.ThrowIfNull(slots);
            _slots = (IValueSlot[])slots.Clone();
            foreach (IValueSlot slot in _slots)
            {
                ArgumentNullException.ThrowIfNull(slot);
            }
            _label = label ?? throw new ArgumentNullException(nameof(label));
            _changed = changed;
            _affectsContent = affectsContent;
            (_owner, _ownedSlots) = CommonOwner(_slots);
            // 持ち主があるときはライブ編集のトランザクションも持ち主の履歴で開く(確定がその履歴へ積まれるので)。
            _history = _owner?.History ?? history;
        }

        /// <summary>全スロットが同じ持ち主を持つならそれ。1 つでも持ち主が無い・違うなら従来の記録(null)。</summary>
        private static (IValueSlotOwner?, IOwnedValueSlot[]?) CommonOwner(IValueSlot[] slots)
        {
            if (slots.Length == 0 || slots[0] is not IOwnedValueSlot first)
            {
                return (null, null);
            }
            var owned = new IOwnedValueSlot[slots.Length];
            for (int i = 0; i < slots.Length; i++)
            {
                if (slots[i] is not IOwnedValueSlot slot || !ReferenceEquals(slot.Owner, first.Owner))
                {
                    return (null, null);
                }
                owned[i] = slot;
            }
            return (first.Owner, owned);
        }

        public bool IsLiveEditing => _gesture != null || _untrackedGestureStart != null;

        /// <summary>
        /// Writes a separate deep copy to each target and records before notifying observers.
        /// Recorded edits require existing values: IValueSlot cannot restore a missing field.
        /// Use an explicit structural change to insert/remove a field, or ScalarValue(null) for a null value.
        /// </summary>
        public void Set(PropertyValue value)
        {
            ArgumentNullException.ThrowIfNull(value);
            PropertyValue?[] before = Capture();
            var after = new PropertyValue?[_slots.Length];
            bool differs = false;
            for (int i = 0; i < after.Length; i++)
            {
                after[i] = value.Clone();
                differs |= !PropertyValueComparer.Equal(before[i], after[i]);
            }
            if (!differs)
            {
                return;
            }

            if (_owner != null)
            {
                CommitThroughOwner(after);
                return;
            }

            if (_history != null && !_history.IsRestoring)
            {
                foreach (PropertyValue? oldValue in before)
                {
                    if (oldValue == null)
                    {
                        throw new InvalidOperationException(
                            "Cannot record a missing value slot: IValueSlot has no removal operation. " +
                            "Initialize the field or use an explicit structural change before editing it.");
                    }
                }
            }

            var change = new SlotChange(this, before, after);
            if (_history == null || _history.IsRestoring)
            {
                change.Redo();
                change.NotifyApplied(UndoOrigin.Edit);
            }
            else
            {
                _history.Execute(change);
            }
        }

        /// <summary>
        /// 持ち主の編集入口で確定する(前後の写し・Undo・dirty・文書の変更通知は持ち主)。このハンドルの観測者への通知は持ち主の記録に
        /// 添える = 観測者の例外は履歴が預かり(操作元へ投げない)、Undo / Redo / 取り消しでも観測者へ届く。確定 1 回 = 記録 1 つなので、
        /// ライブ編集(まとめるトランザクション)の中では持ち主の記録どうしが 1 つにまとまる(Undo 1 回で通知も 1 回)。
        /// </summary>
        private void CommitThroughOwner(PropertyValue?[] after)
        {
            bool restoring = _owner!.History.IsRestoring;
            // 再生中(観測者の中からの書き込み)は持ち主も記録せずに適用する = 記録の通知が来ないので、ここで知らせる。
            if (_owner.Commit(_label, _ownedSlots!, () => Apply(after), restoring ? null : _changed) && restoring)
            {
                _changed?.Invoke(UndoOrigin.Edit);
            }
        }

        /// <summary>Begins a cancellable gesture. Each live update is recorded and immediately notified.</summary>
        public void BeginLiveEdit()
        {
            if (IsLiveEditing)
            {
                return;
            }
            if (_history == null || _history.IsRestoring)
            {
                _untrackedGestureStart = Capture();
            }
            else
            {
                _gesture = _history.BeginTransaction(_label, coalesce: true);
            }
        }

        /// <summary>Commits the gesture as one history entry.</summary>
        public void EndLiveEdit()
        {
            if (_gesture is { } gesture)
            {
                gesture.Commit();
                _gesture = null;
            }
            _untrackedGestureStart = null;
        }

        /// <summary>Restores the start of the gesture without replacing the existing redo branch.</summary>
        public void CancelLiveEdit()
        {
            if (_gesture is { } gesture)
            {
                gesture.Rollback();
                _gesture = null;
            }
            else if (_untrackedGestureStart is { } before)
            {
                Apply(before);
                _untrackedGestureStart = null;
                _changed?.Invoke(UndoOrigin.Rollback);
            }
        }

        public void Dispose()
        {
            if (_gesture is { } gesture)
            {
                // The history owns fault recovery. Its scope disposal rolls back a healthy gesture
                // but does not mask an earlier mutation failure with another rollback exception.
                try { gesture.Dispose(); }
                finally { _gesture = null; }
            }
            else
            {
                CancelLiveEdit();
            }
        }

        private PropertyValue?[] Capture()
        {
            var values = new PropertyValue?[_slots.Length];
            for (int i = 0; i < values.Length; i++)
            {
                values[i] = _slots[i].Get()?.Clone();
            }
            return values;
        }

        private void Apply(PropertyValue?[] values)
        {
            // A multi-selection setter must not leave its earlier targets modified if a later setter
            // rejects the write. Capture at replay time as well, because Undo/Redo can also fail.
            PropertyValue?[] previous = Capture();
            int index = 0;
            try
            {
                for (; index < _slots.Length; index++)
                {
                    if (values[index] is { } value)
                    {
                        _slots[index].Set(value.Clone());
                    }
                    // IValueSlot has no removal/null setter. Preserve the existing contract: a
                    // missing snapshot is skipped; it is not interchangeable with ScalarValue(null).
                }
            }
            catch (Exception applyFailure)
            {
                List<Exception>? rollbackFailures = null;
                for (int i = Math.Min(index, _slots.Length - 1); i >= 0; i--)
                {
                    if (previous[i] is not { } value)
                    {
                        continue;
                    }
                    try
                    {
                        _slots[i].Set(value.Clone());
                    }
                    catch (Exception rollbackFailure)
                    {
                        (rollbackFailures ??= new List<Exception> { applyFailure }).Add(rollbackFailure);
                    }
                }
                if (rollbackFailures != null)
                {
                    throw new AggregateException("Property write and restoration both failed.", rollbackFailures);
                }
                throw;
            }
        }

        private sealed class SlotChange : IUndoChange, IMergeableUndoChange, IUndoChangeNotification, IUndoChangeState
        {
            private readonly PropertyEditSession _owner;
            private readonly PropertyValue?[] _before;
            private readonly PropertyValue?[] _after;

            public SlotChange(PropertyEditSession owner, PropertyValue?[] before, PropertyValue?[] after)
            {
                _owner = owner;
                _before = before;
                _after = after;
            }

            public string Label => _owner._label;
            public bool AffectsContent => _owner._affectsContent;
            public bool IsEmpty
            {
                get
                {
                    for (int i = 0; i < _before.Length; i++)
                    {
                        if (!PropertyValueComparer.Equal(_before[i], _after[i]))
                        {
                            return false;
                        }
                    }
                    return true;
                }
            }
            public void Undo() => _owner.Apply(_before);
            public void Redo() => _owner.Apply(_after);
            public void NotifyApplied(UndoOrigin origin) => _owner._changed?.Invoke(origin);

            public bool TryMerge(IUndoChange newer, out IUndoChange merged)
            {
                if (newer is SlotChange next && ReferenceEquals(_owner, next._owner))
                {
                    for (int i = 0; i < _after.Length; i++)
                    {
                        if (!PropertyValueComparer.Equal(_after[i], next._before[i]))
                        {
                            merged = this;
                            return false;
                        }
                    }
                    merged = new SlotChange(_owner, _before, next._after);
                    return true;
                }
                merged = this;
                return false;
            }
        }
    }
}
