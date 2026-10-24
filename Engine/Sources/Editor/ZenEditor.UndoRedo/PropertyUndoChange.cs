namespace ZenEditor.UndoRedo;

/// <summary>
/// Captures a property's before/after values. Supply a deep snapshot function for mutable values;
/// snapshots are taken both at construction and before replay to keep model mutations out of history.
/// Supply a shared structural comparer for mutable snapshots that should coalesce. Snapshot functions
/// and comparers must be pure; merge-time calls must not throw.
/// Target identifies an editing owner (reference equality); propertyKey may include a stable entity ID.
/// The apply callback can resolve the current model instance by ID instead of retaining a deleted instance.
/// </summary>
public sealed class PropertyUndoChange<T> : IMergeableUndoChange, ITargetedUndoChange, IUndoChangeState
{
    private readonly T _before;
    private readonly T _after;
    private readonly Action<T> _apply;
    private readonly Func<T, T> _snapshot;
    private readonly IEqualityComparer<T> _comparer;

    public PropertyUndoChange(string label, object target, object propertyKey, T before, T after,
        Action<T> apply, Func<T, T>? snapshot = null, bool affectsContent = true, IEqualityComparer<T>? comparer = null)
    {
        ArgumentNullException.ThrowIfNull(label);
        ArgumentNullException.ThrowIfNull(target);
        ArgumentNullException.ThrowIfNull(propertyKey);
        ArgumentNullException.ThrowIfNull(apply);
        Label = label;
        Target = target;
        PropertyKey = propertyKey;
        _apply = apply;
        _snapshot = snapshot ?? (static value => value);
        _comparer = comparer ?? EqualityComparer<T>.Default;
        _before = _snapshot(before);
        _after = _snapshot(after);
        AffectsContent = affectsContent;
    }

    public string Label { get; }
    public object Target { get; }
    public object PropertyKey { get; }
    public bool AffectsContent { get; }
    public bool IsEmpty => _comparer.Equals(_before, _after);
    public void Undo() => _apply(_snapshot(_before));
    public void Redo() => _apply(_snapshot(_after));

    public bool TryMerge(IUndoChange newer, out IUndoChange merged)
    {
        if (newer is PropertyUndoChange<T> property && ReferenceEquals(Target, property.Target)
            && Equals(PropertyKey, property.PropertyKey) && AffectsContent == property.AffectsContent
            && ReferenceEquals(_comparer, property._comparer) && _comparer.Equals(_after, property._before))
        {
            merged = new PropertyUndoChange<T>(Label, Target, PropertyKey, _before, property._after,
                property._apply, property._snapshot, AffectsContent, _comparer);
            return true;
        }
        merged = this;
        return false;
    }
}
