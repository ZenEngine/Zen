# ZenEditor.UndoRedo

Document-owned Undo/Redo without dependencies on editor Core, UI, schemas, or runtime objects.
The project targets .NET 10 and has no package dependencies. `IUndoRedo` is the public service
contract; `UndoRedoHistory` is its implementation. Each editing session owns one history.

## Recording and editing boundaries

- `Execute(change)` applies the model change and records it before notifying consumers.
- `Record(change)` / `Push(label, undo, redo)` record a change that the caller already applied.
- `BeginScope(label)` and `BeginBatch` / `EndBatch` group changes and commit even on exceptional exit.
- `BeginTransaction(label, coalesce: false)` commits explicitly; disposal without commit rolls back.
- `BeginCoalescingScope(label)` combines adjacent compatible changes. A transaction can also coalesce.

```csharp
using IUndoTransaction drag = history.BeginTransaction("Move entity", coalesce: true);
history.Execute(new PropertyUndoChange<float>(
    "Position X", document, (entityId, "Position.X"), before, after,
    value => document.Resolve(entityId).PositionX = value));
drag.Commit(); // Omit to cancel, preserving the previous redo branch.
```

Scopes nest in LIFO order. A committed child remains a coalescing boundary: the outer scope can
roll it back, but cannot overwrite its before-state by merging across it. Only the outermost
commit appends history and discards a previous redo branch. Empty commits preserve that branch.
`IMergeableUndoChange` is optional; `IUndoChangeState.IsEmpty` allows a merged A → B → A edit to disappear.

`PropertyUndoChange<T>` snapshots values at construction and again before replay. Immutable values
need no copy function. Mutable values require a deep snapshot function; supply a shared structural
`IEqualityComparer<T>` to coalesce detached snapshots. Merging requires the same target reference,
property key, comparer, content classification, and contiguous previous-after / next-before values.
Use a stable ID in the key and resolve objects in the apply callback when instances can be recreated.
Structural changes can implement `IUndoChange` directly and participate in the same history.

## Notifications

Model mutation callbacks restore logical state, including indexes required for subsequent changes.
Put view and runtime notifications in
`IUndoChangeNotification.NotifyApplied(origin)` or subscribe to `Completed` on the document's history.

- Per-change notifications run after recording every edit, including live edits inside a scope.
- Undo, Redo, and Rollback first restore all changes and fix history position, then notify leaf changes
  in actual execution order. Undo and Rollback reverse that order.
- `Completed` reports the outermost edit commit, each replayed history entry, or a rollback. A nested
  rollback reports its restored changes while the parent's provisional changes can still be present.
- `Changed` also reports command availability, live dirty transitions, saves, and faults. It is not
  a count of committed user operations; use `Completed` with `Origin == Edit` for that purpose.

Event change lists are read-only snapshots. The contained change instances must be immutable.
Notifications describe affected model state; they are not network patches. Consumers can resolve
`ITargetedUndoChange` metadata against the resulting model. Synchronous reentrant history mutation
is rejected. Subscriber failures are isolated, retained in `ObserverErrors` (latest 64), and sent to
`ObserverFailed`; other subscribers continue. Failures in an `ObserverFailed` handler are also retained.

## Saving and failures

Capture `SavePoint` alongside the content being serialized, then call `MarkSaved(point)` only after
that save succeeds. Save tokens are document-specific and branch-sensitive. Noncontent operations
(`AffectsContent = false`, for example selection) remain undoable without making content dirty.
Completing an older save never marks a later edit clean. Serialize on the editing thread or capture
an immutable snapshot there; marshal `MarkSaved` back to that thread after background I/O completes.
A save captured in a coalescing scope can represent an intermediate revision with no remaining
Undo cursor after compression; the revision comparison stays conservative and correct.

All mutating history calls belong to the creating thread. Validate changes before mutation.
Metadata, comparison, and merge callbacks must be pure and nonthrowing. Recorded state must not change
after capture. Replay cannot guarantee atomic recovery for arbitrary delegates that mutate and then
throw. Any execution/replay failure freezes the history with `IsFaulted = true`; committed entries
and their cursor are retained rather than silently dropped. The caller must repair or reload the
model before `Clear()` establishes a new clean baseline and invalidates prior save tokens.
An uncommitted faulted transaction does not attempt a second rollback while unwinding an exception.

`Push` silently suppresses legacy setter re-recording during replay. New changes should use
`Execute` / `Record`, which reject recursive recording. Neither the history nor a transaction can
undo an unrecorded mutation or arbitrary external side effects.

## Verification

```powershell
dotnet test Engine/Sources/Editor/ZenEditor.UndoRedo.Tests/ZenEditor.UndoRedo.Tests.csproj
```

Tests cover grouped and coalesced edits, nested cancellation, saved revisions and selection,
mutable snapshots and recreated entities, history labels/jumps, isolated notifications, and replay faults.
History persistence, collaborative Undo, resource budgets, and cross-document atomic edits are outside
this library's current scope.
