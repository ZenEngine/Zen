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
#include <ZnEditorRuntime/SceneViewportSubsystem.h>
#include <ZnEditorRuntime/ViewportCaptureSubsystem.h>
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

static_assert(sizeof(::zen::ConsoleCommandMsg) == 16, "product layout drift: ConsoleCommandMsg");
static_assert(alignof(::zen::ConsoleCommandMsg) == 8, "product layout drift: ConsoleCommandMsg");
static_assert(offsetof(::zen::ConsoleCommandMsg, commandLine) == 0, "product layout drift: ConsoleCommandMsg.commandLine");
static_assert(offsetof(::zen::ConsoleCommandMsg, requestId) == 8, "product layout drift: ConsoleCommandMsg.requestId");

static_assert(sizeof(::zen::CaptureViewportMsg) == 24, "product layout drift: CaptureViewportMsg");
static_assert(alignof(::zen::CaptureViewportMsg) == 8, "product layout drift: CaptureViewportMsg");
static_assert(offsetof(::zen::CaptureViewportMsg, requestId) == 0, "product layout drift: CaptureViewportMsg.requestId");
static_assert(offsetof(::zen::CaptureViewportMsg, sessionId) == 8, "product layout drift: CaptureViewportMsg.sessionId");
static_assert(offsetof(::zen::CaptureViewportMsg, maxWidth) == 16, "product layout drift: CaptureViewportMsg.maxWidth");
static_assert(offsetof(::zen::CaptureViewportMsg, maxHeight) == 20, "product layout drift: CaptureViewportMsg.maxHeight");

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

static_assert(sizeof(::zen::SetAnimPreviewContextMsg) == 64, "product layout drift: SetAnimPreviewContextMsg");
static_assert(alignof(::zen::SetAnimPreviewContextMsg) == 8, "product layout drift: SetAnimPreviewContextMsg");
static_assert(offsetof(::zen::SetAnimPreviewContextMsg, sessionId) == 0, "product layout drift: SetAnimPreviewContextMsg.sessionId");
static_assert(offsetof(::zen::SetAnimPreviewContextMsg, requestId) == 8, "product layout drift: SetAnimPreviewContextMsg.requestId");
static_assert(offsetof(::zen::SetAnimPreviewContextMsg, skeletonGuid) == 16, "product layout drift: SetAnimPreviewContextMsg.skeletonGuid");
static_assert(offsetof(::zen::SetAnimPreviewContextMsg, clipGuid) == 32, "product layout drift: SetAnimPreviewContextMsg.clipGuid");
static_assert(offsetof(::zen::SetAnimPreviewContextMsg, skinnedMeshGuid) == 48, "product layout drift: SetAnimPreviewContextMsg.skinnedMeshGuid");

static_assert(sizeof(::zen::SetAnimPreviewStateMsg) == 32, "product layout drift: SetAnimPreviewStateMsg");
static_assert(alignof(::zen::SetAnimPreviewStateMsg) == 8, "product layout drift: SetAnimPreviewStateMsg");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, sessionId) == 0, "product layout drift: SetAnimPreviewStateMsg.sessionId");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, playing) == 8, "product layout drift: SetAnimPreviewStateMsg.playing");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, loop) == 9, "product layout drift: SetAnimPreviewStateMsg.loop");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, _reserved) == 10, "product layout drift: SetAnimPreviewStateMsg._reserved");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, rate) == 12, "product layout drift: SetAnimPreviewStateMsg.rate");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, time) == 16, "product layout drift: SetAnimPreviewStateMsg.time");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, seekSeq) == 20, "product layout drift: SetAnimPreviewStateMsg.seekSeq");
static_assert(offsetof(::zen::SetAnimPreviewStateMsg, selectedJointPathHash) == 24, "product layout drift: SetAnimPreviewStateMsg.selectedJointPathHash");

static_assert(sizeof(::zen::AnimPreviewJoint) == 56, "product layout drift: AnimPreviewJoint");
static_assert(alignof(::zen::AnimPreviewJoint) == 8, "product layout drift: AnimPreviewJoint");
static_assert(offsetof(::zen::AnimPreviewJoint, pathHash) == 0, "product layout drift: AnimPreviewJoint.pathHash");
static_assert(offsetof(::zen::AnimPreviewJoint, parentIndex) == 8, "product layout drift: AnimPreviewJoint.parentIndex");
static_assert(offsetof(::zen::AnimPreviewJoint, _reserved) == 12, "product layout drift: AnimPreviewJoint._reserved");
static_assert(offsetof(::zen::AnimPreviewJoint, translationX) == 16, "product layout drift: AnimPreviewJoint.translationX");
static_assert(offsetof(::zen::AnimPreviewJoint, translationY) == 20, "product layout drift: AnimPreviewJoint.translationY");
static_assert(offsetof(::zen::AnimPreviewJoint, translationZ) == 24, "product layout drift: AnimPreviewJoint.translationZ");
static_assert(offsetof(::zen::AnimPreviewJoint, rotationX) == 28, "product layout drift: AnimPreviewJoint.rotationX");
static_assert(offsetof(::zen::AnimPreviewJoint, rotationY) == 32, "product layout drift: AnimPreviewJoint.rotationY");
static_assert(offsetof(::zen::AnimPreviewJoint, rotationZ) == 36, "product layout drift: AnimPreviewJoint.rotationZ");
static_assert(offsetof(::zen::AnimPreviewJoint, rotationW) == 40, "product layout drift: AnimPreviewJoint.rotationW");
static_assert(offsetof(::zen::AnimPreviewJoint, scaleX) == 44, "product layout drift: AnimPreviewJoint.scaleX");
static_assert(offsetof(::zen::AnimPreviewJoint, scaleY) == 48, "product layout drift: AnimPreviewJoint.scaleY");
static_assert(offsetof(::zen::AnimPreviewJoint, scaleZ) == 52, "product layout drift: AnimPreviewJoint.scaleZ");

static_assert(sizeof(::zen::AnimPreviewMarker) == 16, "product layout drift: AnimPreviewMarker");
static_assert(alignof(::zen::AnimPreviewMarker) == 8, "product layout drift: AnimPreviewMarker");
static_assert(offsetof(::zen::AnimPreviewMarker, markerHash) == 0, "product layout drift: AnimPreviewMarker.markerHash");
static_assert(offsetof(::zen::AnimPreviewMarker, time) == 8, "product layout drift: AnimPreviewMarker.time");
static_assert(offsetof(::zen::AnimPreviewMarker, _reserved) == 12, "product layout drift: AnimPreviewMarker._reserved");

static_assert(sizeof(::zen::AnimPreviewDocumentMsg) == 104, "product layout drift: AnimPreviewDocumentMsg");
static_assert(alignof(::zen::AnimPreviewDocumentMsg) == 8, "product layout drift: AnimPreviewDocumentMsg");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, sessionId) == 0, "product layout drift: AnimPreviewDocumentMsg.sessionId");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, requestId) == 8, "product layout drift: AnimPreviewDocumentMsg.requestId");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, skeletonGuid) == 16, "product layout drift: AnimPreviewDocumentMsg.skeletonGuid");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, clipGuid) == 32, "product layout drift: AnimPreviewDocumentMsg.clipGuid");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, joints) == 48, "product layout drift: AnimPreviewDocumentMsg.joints");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, jointNames) == 56, "product layout drift: AnimPreviewDocumentMsg.jointNames");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, duration) == 64, "product layout drift: AnimPreviewDocumentMsg.duration");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, frameRate) == 68, "product layout drift: AnimPreviewDocumentMsg.frameRate");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, frameCount) == 72, "product layout drift: AnimPreviewDocumentMsg.frameCount");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, trackCount) == 76, "product layout drift: AnimPreviewDocumentMsg.trackCount");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, matchedTrackCount) == 80, "product layout drift: AnimPreviewDocumentMsg.matchedTrackCount");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, hasClip) == 84, "product layout drift: AnimPreviewDocumentMsg.hasClip");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, hasRootMotion) == 85, "product layout drift: AnimPreviewDocumentMsg.hasRootMotion");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, _reserved) == 86, "product layout drift: AnimPreviewDocumentMsg._reserved");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, missingTrackHashes) == 88, "product layout drift: AnimPreviewDocumentMsg.missingTrackHashes");
static_assert(offsetof(::zen::AnimPreviewDocumentMsg, markers) == 96, "product layout drift: AnimPreviewDocumentMsg.markers");

static_assert(sizeof(::zen::AnimPreviewTimeMsg) == 16, "product layout drift: AnimPreviewTimeMsg");
static_assert(alignof(::zen::AnimPreviewTimeMsg) == 8, "product layout drift: AnimPreviewTimeMsg");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, sessionId) == 0, "product layout drift: AnimPreviewTimeMsg.sessionId");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, time) == 8, "product layout drift: AnimPreviewTimeMsg.time");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, playing) == 12, "product layout drift: AnimPreviewTimeMsg.playing");

static_assert(sizeof(::zen::AnimPreviewJointPickedMsg) == 16, "product layout drift: AnimPreviewJointPickedMsg");
static_assert(alignof(::zen::AnimPreviewJointPickedMsg) == 8, "product layout drift: AnimPreviewJointPickedMsg");
static_assert(offsetof(::zen::AnimPreviewJointPickedMsg, sessionId) == 0, "product layout drift: AnimPreviewJointPickedMsg.sessionId");
static_assert(offsetof(::zen::AnimPreviewJointPickedMsg, jointPathHash) == 8, "product layout drift: AnimPreviewJointPickedMsg.jointPathHash");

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
static_assert(offsetof(::zen::SceneSpawnMsg, visible) == 28, "product layout drift: SceneSpawnMsg.visible");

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

static_assert(sizeof(::zen::SceneSetVisibilityMsg) == 16, "product layout drift: SceneSetVisibilityMsg");
static_assert(alignof(::zen::SceneSetVisibilityMsg) == 8, "product layout drift: SceneSetVisibilityMsg");
static_assert(offsetof(::zen::SceneSetVisibilityMsg, entityId) == 0, "product layout drift: SceneSetVisibilityMsg.entityId");
static_assert(offsetof(::zen::SceneSetVisibilityMsg, visible) == 8, "product layout drift: SceneSetVisibilityMsg.visible");
static_assert(offsetof(::zen::SceneSetVisibilityMsg, editorHidden) == 9, "product layout drift: SceneSetVisibilityMsg.editorHidden");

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

static_assert(sizeof(::zen::ConsoleCommandResultMsg) == 24, "product layout drift: ConsoleCommandResultMsg");
static_assert(alignof(::zen::ConsoleCommandResultMsg) == 8, "product layout drift: ConsoleCommandResultMsg");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, requestId) == 0, "product layout drift: ConsoleCommandResultMsg.requestId");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, ok) == 8, "product layout drift: ConsoleCommandResultMsg.ok");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, text) == 12, "product layout drift: ConsoleCommandResultMsg.text");

static_assert(sizeof(::zen::ViewportCaptureReadyMsg) == 40, "product layout drift: ViewportCaptureReadyMsg");
static_assert(alignof(::zen::ViewportCaptureReadyMsg) == 8, "product layout drift: ViewportCaptureReadyMsg");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, requestId) == 0, "product layout drift: ViewportCaptureReadyMsg.requestId");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, ok) == 8, "product layout drift: ViewportCaptureReadyMsg.ok");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, width) == 12, "product layout drift: ViewportCaptureReadyMsg.width");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, height) == 16, "product layout drift: ViewportCaptureReadyMsg.height");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, png) == 20, "product layout drift: ViewportCaptureReadyMsg.png");
static_assert(offsetof(::zen::ViewportCaptureReadyMsg, error) == 28, "product layout drift: ViewportCaptureReadyMsg.error");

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

static_assert(sizeof(::zen::OpenSceneViewportMsg) == 8, "product layout drift: OpenSceneViewportMsg");
static_assert(alignof(::zen::OpenSceneViewportMsg) == 8, "product layout drift: OpenSceneViewportMsg");
static_assert(offsetof(::zen::OpenSceneViewportMsg, sessionId) == 0, "product layout drift: OpenSceneViewportMsg.sessionId");

static_assert(sizeof(::zen::CloseSceneViewportMsg) == 8, "product layout drift: CloseSceneViewportMsg");
static_assert(alignof(::zen::CloseSceneViewportMsg) == 8, "product layout drift: CloseSceneViewportMsg");
static_assert(offsetof(::zen::CloseSceneViewportMsg, sessionId) == 0, "product layout drift: CloseSceneViewportMsg.sessionId");

static_assert(sizeof(::zen::SetSceneViewportSettingsMsg) == 16, "product layout drift: SetSceneViewportSettingsMsg");
static_assert(alignof(::zen::SetSceneViewportSettingsMsg) == 8, "product layout drift: SetSceneViewportSettingsMsg");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, sessionId) == 0, "product layout drift: SetSceneViewportSettingsMsg.sessionId");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, viewMode) == 8, "product layout drift: SetSceneViewportSettingsMsg.viewMode");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showGrid) == 9, "product layout drift: SetSceneViewportSettingsMsg.showGrid");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showEditorIcons) == 10, "product layout drift: SetSceneViewportSettingsMsg.showEditorIcons");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showViewAxes) == 11, "product layout drift: SetSceneViewportSettingsMsg.showViewAxes");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, axisView) == 12, "product layout drift: SetSceneViewportSettingsMsg.axisView");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, _reserved0) == 13, "product layout drift: SetSceneViewportSettingsMsg._reserved0");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, _reserved1) == 14, "product layout drift: SetSceneViewportSettingsMsg._reserved1");

static_assert(sizeof(::zen::SceneViewportReadyMsg) == 16, "product layout drift: SceneViewportReadyMsg");
static_assert(alignof(::zen::SceneViewportReadyMsg) == 8, "product layout drift: SceneViewportReadyMsg");
static_assert(offsetof(::zen::SceneViewportReadyMsg, sessionId) == 0, "product layout drift: SceneViewportReadyMsg.sessionId");
static_assert(offsetof(::zen::SceneViewportReadyMsg, hwnd) == 8, "product layout drift: SceneViewportReadyMsg.hwnd");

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

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(SceneViewportSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(SceneViewportSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ViewportCaptureSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(ViewportCaptureSubsystem)
}
