// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnEditorRuntime/AssetPlacementSubsystem.h>
#include <ZnEditorRuntime/AssetThumbnailSubsystem.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorPickingSubsystem.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
#include <ZnCore/Math/Vector3.h>
#include <type_traits>

static_assert(sizeof(::zen::Vector3f) == 12, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(alignof(::zen::Vector3f) == 4, "Vector3f は wire 公認型: レイアウト変更不可");
static_assert(std::is_trivially_copyable_v<::zen::Vector3f>, "Vector3f は wire 公認型: トリビアル必須");

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(AssetPlacementSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(AssetPlacementSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(AssetThumbnailSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(AssetThumbnailSubsystem)
}

static_assert(sizeof(::zen::ConsoleCommandMsg) == 8, "product layout drift: ConsoleCommandMsg");
static_assert(alignof(::zen::ConsoleCommandMsg) == 4, "product layout drift: ConsoleCommandMsg");
static_assert(offsetof(::zen::ConsoleCommandMsg, commandLine) == 0, "product layout drift: ConsoleCommandMsg.commandLine");

static_assert(sizeof(::zen::SetSelectionMsg) == 8, "product layout drift: SetSelectionMsg");
static_assert(alignof(::zen::SetSelectionMsg) == 4, "product layout drift: SetSelectionMsg");
static_assert(offsetof(::zen::SetSelectionMsg, entityIds) == 0, "product layout drift: SetSelectionMsg.entityIds");

static_assert(sizeof(::zen::OpenMeshPreviewMsg) == 40, "product layout drift: OpenMeshPreviewMsg");
static_assert(alignof(::zen::OpenMeshPreviewMsg) == 8, "product layout drift: OpenMeshPreviewMsg");
static_assert(offsetof(::zen::OpenMeshPreviewMsg, sessionId) == 0, "product layout drift: OpenMeshPreviewMsg.sessionId");
static_assert(offsetof(::zen::OpenMeshPreviewMsg, requestId) == 8, "product layout drift: OpenMeshPreviewMsg.requestId");
static_assert(offsetof(::zen::OpenMeshPreviewMsg, assetGuid) == 16, "product layout drift: OpenMeshPreviewMsg.assetGuid");
static_assert(offsetof(::zen::OpenMeshPreviewMsg, assetType) == 32, "product layout drift: OpenMeshPreviewMsg.assetType");

static_assert(sizeof(::zen::CloseMeshPreviewMsg) == 8, "product layout drift: CloseMeshPreviewMsg");
static_assert(alignof(::zen::CloseMeshPreviewMsg) == 8, "product layout drift: CloseMeshPreviewMsg");
static_assert(offsetof(::zen::CloseMeshPreviewMsg, sessionId) == 0, "product layout drift: CloseMeshPreviewMsg.sessionId");

static_assert(sizeof(::zen::RenderAssetThumbnailMsg) == 24, "product layout drift: RenderAssetThumbnailMsg");
static_assert(alignof(::zen::RenderAssetThumbnailMsg) == 8, "product layout drift: RenderAssetThumbnailMsg");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, assetGuid) == 0, "product layout drift: RenderAssetThumbnailMsg.assetGuid");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, assetType) == 16, "product layout drift: RenderAssetThumbnailMsg.assetType");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, size) == 20, "product layout drift: RenderAssetThumbnailMsg.size");

static_assert(sizeof(::zen::MeshPreviewCollisionMsg) == 40, "product layout drift: MeshPreviewCollisionMsg");
static_assert(alignof(::zen::MeshPreviewCollisionMsg) == 8, "product layout drift: MeshPreviewCollisionMsg");
static_assert(offsetof(::zen::MeshPreviewCollisionMsg, sessionId) == 0, "product layout drift: MeshPreviewCollisionMsg.sessionId");
static_assert(offsetof(::zen::MeshPreviewCollisionMsg, hullPointCounts) == 8, "product layout drift: MeshPreviewCollisionMsg.hullPointCounts");
static_assert(offsetof(::zen::MeshPreviewCollisionMsg, hullIndexCounts) == 16, "product layout drift: MeshPreviewCollisionMsg.hullIndexCounts");
static_assert(offsetof(::zen::MeshPreviewCollisionMsg, pointsXyz) == 24, "product layout drift: MeshPreviewCollisionMsg.pointsXyz");
static_assert(offsetof(::zen::MeshPreviewCollisionMsg, indices) == 32, "product layout drift: MeshPreviewCollisionMsg.indices");

static_assert(sizeof(::zen::SceneBeginLoadMsg) == 16, "product layout drift: SceneBeginLoadMsg");
static_assert(alignof(::zen::SceneBeginLoadMsg) == 8, "product layout drift: SceneBeginLoadMsg");
static_assert(offsetof(::zen::SceneBeginLoadMsg, level) == 0, "product layout drift: SceneBeginLoadMsg.level");

static_assert(sizeof(::zen::SceneEndLoadMsg) == 1, "product layout drift: SceneEndLoadMsg");
static_assert(alignof(::zen::SceneEndLoadMsg) == 1, "product layout drift: SceneEndLoadMsg");
static_assert(offsetof(::zen::SceneEndLoadMsg, reserved) == 0, "product layout drift: SceneEndLoadMsg.reserved");

static_assert(sizeof(::zen::SceneSpawnMsg) == 32, "product layout drift: SceneSpawnMsg");
static_assert(alignof(::zen::SceneSpawnMsg) == 8, "product layout drift: SceneSpawnMsg");
static_assert(offsetof(::zen::SceneSpawnMsg, entityId) == 0, "product layout drift: SceneSpawnMsg.entityId");
static_assert(offsetof(::zen::SceneSpawnMsg, parentId) == 8, "product layout drift: SceneSpawnMsg.parentId");
static_assert(offsetof(::zen::SceneSpawnMsg, index) == 16, "product layout drift: SceneSpawnMsg.index");
static_assert(offsetof(::zen::SceneSpawnMsg, name) == 20, "product layout drift: SceneSpawnMsg.name");

static_assert(sizeof(::zen::SceneDestroyMsg) == 8, "product layout drift: SceneDestroyMsg");
static_assert(alignof(::zen::SceneDestroyMsg) == 8, "product layout drift: SceneDestroyMsg");
static_assert(offsetof(::zen::SceneDestroyMsg, entityId) == 0, "product layout drift: SceneDestroyMsg.entityId");

static_assert(sizeof(::zen::SceneRenameMsg) == 16, "product layout drift: SceneRenameMsg");
static_assert(alignof(::zen::SceneRenameMsg) == 8, "product layout drift: SceneRenameMsg");
static_assert(offsetof(::zen::SceneRenameMsg, entityId) == 0, "product layout drift: SceneRenameMsg.entityId");
static_assert(offsetof(::zen::SceneRenameMsg, name) == 8, "product layout drift: SceneRenameMsg.name");

static_assert(sizeof(::zen::SceneReparentMsg) == 24, "product layout drift: SceneReparentMsg");
static_assert(alignof(::zen::SceneReparentMsg) == 8, "product layout drift: SceneReparentMsg");
static_assert(offsetof(::zen::SceneReparentMsg, entityId) == 0, "product layout drift: SceneReparentMsg.entityId");
static_assert(offsetof(::zen::SceneReparentMsg, parentId) == 8, "product layout drift: SceneReparentMsg.parentId");
static_assert(offsetof(::zen::SceneReparentMsg, index) == 16, "product layout drift: SceneReparentMsg.index");

static_assert(sizeof(::zen::SceneAttachComponentMsg) == 24, "product layout drift: SceneAttachComponentMsg");
static_assert(alignof(::zen::SceneAttachComponentMsg) == 8, "product layout drift: SceneAttachComponentMsg");
static_assert(offsetof(::zen::SceneAttachComponentMsg, entityId) == 0, "product layout drift: SceneAttachComponentMsg.entityId");
static_assert(offsetof(::zen::SceneAttachComponentMsg, componentTypeName) == 8, "product layout drift: SceneAttachComponentMsg.componentTypeName");
static_assert(offsetof(::zen::SceneAttachComponentMsg, fields) == 16, "product layout drift: SceneAttachComponentMsg.fields");

static_assert(sizeof(::zen::SceneDetachComponentMsg) == 16, "product layout drift: SceneDetachComponentMsg");
static_assert(alignof(::zen::SceneDetachComponentMsg) == 8, "product layout drift: SceneDetachComponentMsg");
static_assert(offsetof(::zen::SceneDetachComponentMsg, entityId) == 0, "product layout drift: SceneDetachComponentMsg.entityId");
static_assert(offsetof(::zen::SceneDetachComponentMsg, componentTypeName) == 8, "product layout drift: SceneDetachComponentMsg.componentTypeName");

static_assert(sizeof(::zen::SceneRegisterAssetPathMsg) == 24, "product layout drift: SceneRegisterAssetPathMsg");
static_assert(alignof(::zen::SceneRegisterAssetPathMsg) == 8, "product layout drift: SceneRegisterAssetPathMsg");
static_assert(offsetof(::zen::SceneRegisterAssetPathMsg, asset) == 0, "product layout drift: SceneRegisterAssetPathMsg.asset");
static_assert(offsetof(::zen::SceneRegisterAssetPathMsg, absolutePath) == 16, "product layout drift: SceneRegisterAssetPathMsg.absolutePath");

static_assert(sizeof(::zen::SetGizmoStateMsg) == 2, "product layout drift: SetGizmoStateMsg");
static_assert(alignof(::zen::SetGizmoStateMsg) == 1, "product layout drift: SetGizmoStateMsg");
static_assert(offsetof(::zen::SetGizmoStateMsg, mode) == 0, "product layout drift: SetGizmoStateMsg.mode");
static_assert(offsetof(::zen::SetGizmoStateMsg, space) == 1, "product layout drift: SetGizmoStateMsg.space");

static_assert(sizeof(::zen::GizmoStateChangedMsg) == 2, "product layout drift: GizmoStateChangedMsg");
static_assert(alignof(::zen::GizmoStateChangedMsg) == 1, "product layout drift: GizmoStateChangedMsg");
static_assert(offsetof(::zen::GizmoStateChangedMsg, mode) == 0, "product layout drift: GizmoStateChangedMsg.mode");
static_assert(offsetof(::zen::GizmoStateChangedMsg, space) == 1, "product layout drift: GizmoStateChangedMsg.space");

static_assert(sizeof(::zen::LogMsg) == 20, "product layout drift: LogMsg");
static_assert(alignof(::zen::LogMsg) == 4, "product layout drift: LogMsg");
static_assert(offsetof(::zen::LogMsg, level) == 0, "product layout drift: LogMsg.level");
static_assert(offsetof(::zen::LogMsg, category) == 4, "product layout drift: LogMsg.category");
static_assert(offsetof(::zen::LogMsg, message) == 12, "product layout drift: LogMsg.message");

static_assert(sizeof(::zen::ConsoleCatalogEntry) == 28, "product layout drift: ConsoleCatalogEntry");
static_assert(alignof(::zen::ConsoleCatalogEntry) == 4, "product layout drift: ConsoleCatalogEntry");
static_assert(offsetof(::zen::ConsoleCatalogEntry, kind) == 0, "product layout drift: ConsoleCatalogEntry.kind");
static_assert(offsetof(::zen::ConsoleCatalogEntry, valueType) == 1, "product layout drift: ConsoleCatalogEntry.valueType");
static_assert(offsetof(::zen::ConsoleCatalogEntry, name) == 4, "product layout drift: ConsoleCatalogEntry.name");
static_assert(offsetof(::zen::ConsoleCatalogEntry, help) == 12, "product layout drift: ConsoleCatalogEntry.help");
static_assert(offsetof(::zen::ConsoleCatalogEntry, value) == 20, "product layout drift: ConsoleCatalogEntry.value");

static_assert(sizeof(::zen::ConsoleCatalogMsg) == 8, "product layout drift: ConsoleCatalogMsg");
static_assert(alignof(::zen::ConsoleCatalogMsg) == 4, "product layout drift: ConsoleCatalogMsg");
static_assert(offsetof(::zen::ConsoleCatalogMsg, entries) == 0, "product layout drift: ConsoleCatalogMsg.entries");

static_assert(sizeof(::zen::NotificationMsg) == 28, "product layout drift: NotificationMsg");
static_assert(alignof(::zen::NotificationMsg) == 4, "product layout drift: NotificationMsg");
static_assert(offsetof(::zen::NotificationMsg, severity) == 0, "product layout drift: NotificationMsg.severity");
static_assert(offsetof(::zen::NotificationMsg, message) == 4, "product layout drift: NotificationMsg.message");
static_assert(offsetof(::zen::NotificationMsg, linkLabel) == 12, "product layout drift: NotificationMsg.linkLabel");
static_assert(offsetof(::zen::NotificationMsg, linkPath) == 20, "product layout drift: NotificationMsg.linkPath");

static_assert(sizeof(::zen::PickResultMsg) == 16, "product layout drift: PickResultMsg");
static_assert(alignof(::zen::PickResultMsg) == 8, "product layout drift: PickResultMsg");
static_assert(offsetof(::zen::PickResultMsg, entityId) == 0, "product layout drift: PickResultMsg.entityId");
static_assert(offsetof(::zen::PickResultMsg, modifiers) == 8, "product layout drift: PickResultMsg.modifiers");

static_assert(sizeof(::zen::PlacementPreviewBeginMsg) == 24, "product layout drift: PlacementPreviewBeginMsg");
static_assert(alignof(::zen::PlacementPreviewBeginMsg) == 8, "product layout drift: PlacementPreviewBeginMsg");
static_assert(offsetof(::zen::PlacementPreviewBeginMsg, assetGuid) == 0, "product layout drift: PlacementPreviewBeginMsg.assetGuid");
static_assert(offsetof(::zen::PlacementPreviewBeginMsg, assetType) == 16, "product layout drift: PlacementPreviewBeginMsg.assetType");

static_assert(sizeof(::zen::PlacementPreviewMoveMsg) == 8, "product layout drift: PlacementPreviewMoveMsg");
static_assert(alignof(::zen::PlacementPreviewMoveMsg) == 4, "product layout drift: PlacementPreviewMoveMsg");
static_assert(offsetof(::zen::PlacementPreviewMoveMsg, u) == 0, "product layout drift: PlacementPreviewMoveMsg.u");
static_assert(offsetof(::zen::PlacementPreviewMoveMsg, v) == 4, "product layout drift: PlacementPreviewMoveMsg.v");

static_assert(sizeof(::zen::PlacementPreviewEndMsg) == 1, "product layout drift: PlacementPreviewEndMsg");
static_assert(alignof(::zen::PlacementPreviewEndMsg) == 1, "product layout drift: PlacementPreviewEndMsg");
static_assert(offsetof(::zen::PlacementPreviewEndMsg, reserved) == 0, "product layout drift: PlacementPreviewEndMsg.reserved");

static_assert(sizeof(::zen::PlacementPreviewTransformMsg) == 16, "product layout drift: PlacementPreviewTransformMsg");
static_assert(alignof(::zen::PlacementPreviewTransformMsg) == 4, "product layout drift: PlacementPreviewTransformMsg");
static_assert(offsetof(::zen::PlacementPreviewTransformMsg, translation) == 0, "product layout drift: PlacementPreviewTransformMsg.translation");
static_assert(offsetof(::zen::PlacementPreviewTransformMsg, valid) == 12, "product layout drift: PlacementPreviewTransformMsg.valid");

static_assert(sizeof(::zen::TransformChangedMsg) == 56, "product layout drift: TransformChangedMsg");
static_assert(alignof(::zen::TransformChangedMsg) == 8, "product layout drift: TransformChangedMsg");
static_assert(offsetof(::zen::TransformChangedMsg, entityId) == 0, "product layout drift: TransformChangedMsg.entityId");
static_assert(offsetof(::zen::TransformChangedMsg, phase) == 8, "product layout drift: TransformChangedMsg.phase");
static_assert(offsetof(::zen::TransformChangedMsg, translation) == 12, "product layout drift: TransformChangedMsg.translation");
static_assert(offsetof(::zen::TransformChangedMsg, qx) == 24, "product layout drift: TransformChangedMsg.qx");
static_assert(offsetof(::zen::TransformChangedMsg, qy) == 28, "product layout drift: TransformChangedMsg.qy");
static_assert(offsetof(::zen::TransformChangedMsg, qz) == 32, "product layout drift: TransformChangedMsg.qz");
static_assert(offsetof(::zen::TransformChangedMsg, qw) == 36, "product layout drift: TransformChangedMsg.qw");
static_assert(offsetof(::zen::TransformChangedMsg, scale) == 40, "product layout drift: TransformChangedMsg.scale");

static_assert(sizeof(::zen::EditorCommandMsg) == 8, "product layout drift: EditorCommandMsg");
static_assert(alignof(::zen::EditorCommandMsg) == 4, "product layout drift: EditorCommandMsg");
static_assert(offsetof(::zen::EditorCommandMsg, commandId) == 0, "product layout drift: EditorCommandMsg.commandId");

static_assert(sizeof(::zen::MeshPreviewReadyMsg) == 16, "product layout drift: MeshPreviewReadyMsg");
static_assert(alignof(::zen::MeshPreviewReadyMsg) == 8, "product layout drift: MeshPreviewReadyMsg");
static_assert(offsetof(::zen::MeshPreviewReadyMsg, sessionId) == 0, "product layout drift: MeshPreviewReadyMsg.sessionId");
static_assert(offsetof(::zen::MeshPreviewReadyMsg, hwnd) == 8, "product layout drift: MeshPreviewReadyMsg.hwnd");

static_assert(sizeof(::zen::AssetThumbnailReadyMsg) == 32, "product layout drift: AssetThumbnailReadyMsg");
static_assert(alignof(::zen::AssetThumbnailReadyMsg) == 8, "product layout drift: AssetThumbnailReadyMsg");
static_assert(offsetof(::zen::AssetThumbnailReadyMsg, assetGuid) == 0, "product layout drift: AssetThumbnailReadyMsg.assetGuid");
static_assert(offsetof(::zen::AssetThumbnailReadyMsg, width) == 16, "product layout drift: AssetThumbnailReadyMsg.width");
static_assert(offsetof(::zen::AssetThumbnailReadyMsg, height) == 20, "product layout drift: AssetThumbnailReadyMsg.height");
static_assert(offsetof(::zen::AssetThumbnailReadyMsg, rgba) == 24, "product layout drift: AssetThumbnailReadyMsg.rgba");

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorLinkSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(EditorLinkSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorPickingSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(EditorPickingSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(EditorSubsystem)
ZEN_END_REFLECT(EditorSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PlaySessionSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(PlaySessionSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(PreviewSessionSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(PreviewSessionSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SceneSyncSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(SceneSyncSubsystem)
}
