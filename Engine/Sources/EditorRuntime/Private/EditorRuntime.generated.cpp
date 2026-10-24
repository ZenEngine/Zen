// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。
// 再生成: ZenHeaderTool <SourcesRoot>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstddef> // offsetof(product レイアウト検証)
#include <ZnEditorRuntime/AssetPlacementSubsystem.h>
#include <ZnEditorRuntime/AssetThumbnailSubsystem.h>
#include <ZnEditorRuntime/ComponentEditVisualizerSubsystem.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorPickingSubsystem.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/PreviewSessionSubsystem.h>
#include <ZnEditorRuntime/RuntimeOperationSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
#include <ZnEditorRuntime/SceneViewportSubsystem.h>
#include <ZnEditorRuntime/TerrainBrushSubsystem.h>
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

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ComponentEditVisualizerSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(ComponentEditVisualizerSubsystem)
}

static_assert(sizeof(::zen::ConsoleCommandMsg) == 16, "product layout drift: ConsoleCommandMsg");
static_assert(alignof(::zen::ConsoleCommandMsg) == 8, "product layout drift: ConsoleCommandMsg");
static_assert(offsetof(::zen::ConsoleCommandMsg, commandLine) == 0, "product layout drift: ConsoleCommandMsg.commandLine");
static_assert(offsetof(::zen::ConsoleCommandMsg, requestId) == 8, "product layout drift: ConsoleCommandMsg.requestId");

static_assert(sizeof(::zen::CaptureViewportMsg) == 32, "product layout drift: CaptureViewportMsg");
static_assert(alignof(::zen::CaptureViewportMsg) == 8, "product layout drift: CaptureViewportMsg");
static_assert(offsetof(::zen::CaptureViewportMsg, requestId) == 0, "product layout drift: CaptureViewportMsg.requestId");
static_assert(offsetof(::zen::CaptureViewportMsg, sessionId) == 8, "product layout drift: CaptureViewportMsg.sessionId");
static_assert(offsetof(::zen::CaptureViewportMsg, maxWidth) == 16, "product layout drift: CaptureViewportMsg.maxWidth");
static_assert(offsetof(::zen::CaptureViewportMsg, maxHeight) == 20, "product layout drift: CaptureViewportMsg.maxHeight");
static_assert(offsetof(::zen::CaptureViewportMsg, source) == 24, "product layout drift: CaptureViewportMsg.source");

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

static_assert(sizeof(::zen::RenderAssetThumbnailMsg) == 56, "product layout drift: RenderAssetThumbnailMsg");
static_assert(alignof(::zen::RenderAssetThumbnailMsg) == 8, "product layout drift: RenderAssetThumbnailMsg");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, assetGuid) == 0, "product layout drift: RenderAssetThumbnailMsg.assetGuid");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, assetType) == 16, "product layout drift: RenderAssetThumbnailMsg.assetType");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, size) == 20, "product layout drift: RenderAssetThumbnailMsg.size");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, skeletonGuid) == 24, "product layout drift: RenderAssetThumbnailMsg.skeletonGuid");
static_assert(offsetof(::zen::RenderAssetThumbnailMsg, skinnedMeshGuid) == 40, "product layout drift: RenderAssetThumbnailMsg.skinnedMeshGuid");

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

static_assert(sizeof(::zen::AnimPreviewTimeMsg) == 88, "product layout drift: AnimPreviewTimeMsg");
static_assert(alignof(::zen::AnimPreviewTimeMsg) == 8, "product layout drift: AnimPreviewTimeMsg");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, sessionId) == 0, "product layout drift: AnimPreviewTimeMsg.sessionId");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, time) == 8, "product layout drift: AnimPreviewTimeMsg.time");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, playing) == 12, "product layout drift: AnimPreviewTimeMsg.playing");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, selectedJointPathHash) == 16, "product layout drift: AnimPreviewTimeMsg.selectedJointPathHash");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localTranslationX) == 24, "product layout drift: AnimPreviewTimeMsg.localTranslationX");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localTranslationY) == 28, "product layout drift: AnimPreviewTimeMsg.localTranslationY");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localTranslationZ) == 32, "product layout drift: AnimPreviewTimeMsg.localTranslationZ");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localRotationX) == 36, "product layout drift: AnimPreviewTimeMsg.localRotationX");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localRotationY) == 40, "product layout drift: AnimPreviewTimeMsg.localRotationY");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localRotationZ) == 44, "product layout drift: AnimPreviewTimeMsg.localRotationZ");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localRotationW) == 48, "product layout drift: AnimPreviewTimeMsg.localRotationW");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, localScale) == 52, "product layout drift: AnimPreviewTimeMsg.localScale");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelTranslationX) == 56, "product layout drift: AnimPreviewTimeMsg.modelTranslationX");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelTranslationY) == 60, "product layout drift: AnimPreviewTimeMsg.modelTranslationY");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelTranslationZ) == 64, "product layout drift: AnimPreviewTimeMsg.modelTranslationZ");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelRotationX) == 68, "product layout drift: AnimPreviewTimeMsg.modelRotationX");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelRotationY) == 72, "product layout drift: AnimPreviewTimeMsg.modelRotationY");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelRotationZ) == 76, "product layout drift: AnimPreviewTimeMsg.modelRotationZ");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelRotationW) == 80, "product layout drift: AnimPreviewTimeMsg.modelRotationW");
static_assert(offsetof(::zen::AnimPreviewTimeMsg, modelScale) == 84, "product layout drift: AnimPreviewTimeMsg.modelScale");

static_assert(sizeof(::zen::AnimPreviewJointPickedMsg) == 16, "product layout drift: AnimPreviewJointPickedMsg");
static_assert(alignof(::zen::AnimPreviewJointPickedMsg) == 8, "product layout drift: AnimPreviewJointPickedMsg");
static_assert(offsetof(::zen::AnimPreviewJointPickedMsg, sessionId) == 0, "product layout drift: AnimPreviewJointPickedMsg.sessionId");
static_assert(offsetof(::zen::AnimPreviewJointPickedMsg, jointPathHash) == 8, "product layout drift: AnimPreviewJointPickedMsg.jointPathHash");

static_assert(sizeof(::zen::SetEffectPreviewStateMsg) == 32, "product layout drift: SetEffectPreviewStateMsg");
static_assert(alignof(::zen::SetEffectPreviewStateMsg) == 8, "product layout drift: SetEffectPreviewStateMsg");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, sessionId) == 0, "product layout drift: SetEffectPreviewStateMsg.sessionId");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, restartSeq) == 8, "product layout drift: SetEffectPreviewStateMsg.restartSeq");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, loop) == 12, "product layout drift: SetEffectPreviewStateMsg.loop");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, floor) == 13, "product layout drift: SetEffectPreviewStateMsg.floor");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, move) == 14, "product layout drift: SetEffectPreviewStateMsg.move");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, paused) == 15, "product layout drift: SetEffectPreviewStateMsg.paused");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, snapshotSeq) == 16, "product layout drift: SetEffectPreviewStateMsg.snapshotSeq");
static_assert(offsetof(::zen::SetEffectPreviewStateMsg, hiddenParts) == 20, "product layout drift: SetEffectPreviewStateMsg.hiddenParts");

static_assert(sizeof(::zen::SetUiLayoutPreviewStateMsg) == 32, "product layout drift: SetUiLayoutPreviewStateMsg");
static_assert(alignof(::zen::SetUiLayoutPreviewStateMsg) == 8, "product layout drift: SetUiLayoutPreviewStateMsg");
static_assert(offsetof(::zen::SetUiLayoutPreviewStateMsg, sessionId) == 0, "product layout drift: SetUiLayoutPreviewStateMsg.sessionId");
static_assert(offsetof(::zen::SetUiLayoutPreviewStateMsg, markup) == 8, "product layout drift: SetUiLayoutPreviewStateMsg.markup");
static_assert(offsetof(::zen::SetUiLayoutPreviewStateMsg, selectedPath) == 16, "product layout drift: SetUiLayoutPreviewStateMsg.selectedPath");
static_assert(offsetof(::zen::SetUiLayoutPreviewStateMsg, designWidth) == 24, "product layout drift: SetUiLayoutPreviewStateMsg.designWidth");
static_assert(offsetof(::zen::SetUiLayoutPreviewStateMsg, designHeight) == 28, "product layout drift: SetUiLayoutPreviewStateMsg.designHeight");

static_assert(sizeof(::zen::UiLayoutPreviewEventMsg) == 24, "product layout drift: UiLayoutPreviewEventMsg");
static_assert(alignof(::zen::UiLayoutPreviewEventMsg) == 8, "product layout drift: UiLayoutPreviewEventMsg");
static_assert(offsetof(::zen::UiLayoutPreviewEventMsg, sessionId) == 0, "product layout drift: UiLayoutPreviewEventMsg.sessionId");
static_assert(offsetof(::zen::UiLayoutPreviewEventMsg, kind) == 8, "product layout drift: UiLayoutPreviewEventMsg.kind");
static_assert(offsetof(::zen::UiLayoutPreviewEventMsg, _reserved) == 12, "product layout drift: UiLayoutPreviewEventMsg._reserved");
static_assert(offsetof(::zen::UiLayoutPreviewEventMsg, text) == 16, "product layout drift: UiLayoutPreviewEventMsg.text");

static_assert(sizeof(::zen::EffectPreviewPartStats) == 48, "product layout drift: EffectPreviewPartStats");
static_assert(alignof(::zen::EffectPreviewPartStats) == 4, "product layout drift: EffectPreviewPartStats");
static_assert(offsetof(::zen::EffectPreviewPartStats, capacity) == 0, "product layout drift: EffectPreviewPartStats.capacity");
static_assert(offsetof(::zen::EffectPreviewPartStats, alive) == 4, "product layout drift: EffectPreviewPartStats.alive");
static_assert(offsetof(::zen::EffectPreviewPartStats, spawnedPerSecond) == 8, "product layout drift: EffectPreviewPartStats.spawnedPerSecond");
static_assert(offsetof(::zen::EffectPreviewPartStats, nanCount) == 12, "product layout drift: EffectPreviewPartStats.nanCount");
static_assert(offsetof(::zen::EffectPreviewPartStats, maxAlive) == 16, "product layout drift: EffectPreviewPartStats.maxAlive");
static_assert(offsetof(::zen::EffectPreviewPartStats, hasBounds) == 20, "product layout drift: EffectPreviewPartStats.hasBounds");
static_assert(offsetof(::zen::EffectPreviewPartStats, outOfBounds) == 21, "product layout drift: EffectPreviewPartStats.outOfBounds");
static_assert(offsetof(::zen::EffectPreviewPartStats, _reserved) == 22, "product layout drift: EffectPreviewPartStats._reserved");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMinX) == 24, "product layout drift: EffectPreviewPartStats.boundsMinX");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMinY) == 28, "product layout drift: EffectPreviewPartStats.boundsMinY");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMinZ) == 32, "product layout drift: EffectPreviewPartStats.boundsMinZ");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMaxX) == 36, "product layout drift: EffectPreviewPartStats.boundsMaxX");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMaxY) == 40, "product layout drift: EffectPreviewPartStats.boundsMaxY");
static_assert(offsetof(::zen::EffectPreviewPartStats, boundsMaxZ) == 44, "product layout drift: EffectPreviewPartStats.boundsMaxZ");

static_assert(sizeof(::zen::EffectPreviewChannelStats) == 12, "product layout drift: EffectPreviewChannelStats");
static_assert(alignof(::zen::EffectPreviewChannelStats) == 4, "product layout drift: EffectPreviewChannelStats");
static_assert(offsetof(::zen::EffectPreviewChannelStats, written) == 0, "product layout drift: EffectPreviewChannelStats.written");
static_assert(offsetof(::zen::EffectPreviewChannelStats, overflow) == 4, "product layout drift: EffectPreviewChannelStats.overflow");
static_assert(offsetof(::zen::EffectPreviewChannelStats, droppedByGeneration) == 8, "product layout drift: EffectPreviewChannelStats.droppedByGeneration");

static_assert(sizeof(::zen::EffectPreviewStatsMsg) == 32, "product layout drift: EffectPreviewStatsMsg");
static_assert(alignof(::zen::EffectPreviewStatsMsg) == 8, "product layout drift: EffectPreviewStatsMsg");
static_assert(offsetof(::zen::EffectPreviewStatsMsg, sessionId) == 0, "product layout drift: EffectPreviewStatsMsg.sessionId");
static_assert(offsetof(::zen::EffectPreviewStatsMsg, time) == 8, "product layout drift: EffectPreviewStatsMsg.time");
static_assert(offsetof(::zen::EffectPreviewStatsMsg, restarts) == 12, "product layout drift: EffectPreviewStatsMsg.restarts");
static_assert(offsetof(::zen::EffectPreviewStatsMsg, parts) == 16, "product layout drift: EffectPreviewStatsMsg.parts");
static_assert(offsetof(::zen::EffectPreviewStatsMsg, channels) == 24, "product layout drift: EffectPreviewStatsMsg.channels");

static_assert(sizeof(::zen::EffectPreviewSnapshotPart) == 32, "product layout drift: EffectPreviewSnapshotPart");
static_assert(alignof(::zen::EffectPreviewSnapshotPart) == 4, "product layout drift: EffectPreviewSnapshotPart");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, capacity) == 0, "product layout drift: EffectPreviewSnapshotPart.capacity");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, alive) == 4, "product layout drift: EffectPreviewSnapshotPart.alive");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, slotOffset) == 8, "product layout drift: EffectPreviewSnapshotPart.slotOffset");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, particleOffset) == 12, "product layout drift: EffectPreviewSnapshotPart.particleOffset");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, particleBytes) == 16, "product layout drift: EffectPreviewSnapshotPart.particleBytes");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, displayOffset) == 20, "product layout drift: EffectPreviewSnapshotPart.displayOffset");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, displayBytes) == 24, "product layout drift: EffectPreviewSnapshotPart.displayBytes");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, omitted) == 28, "product layout drift: EffectPreviewSnapshotPart.omitted");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, _reserved0) == 29, "product layout drift: EffectPreviewSnapshotPart._reserved0");
static_assert(offsetof(::zen::EffectPreviewSnapshotPart, _reserved1) == 30, "product layout drift: EffectPreviewSnapshotPart._reserved1");

static_assert(sizeof(::zen::EffectPreviewSnapshotMsg) == 48, "product layout drift: EffectPreviewSnapshotMsg");
static_assert(alignof(::zen::EffectPreviewSnapshotMsg) == 8, "product layout drift: EffectPreviewSnapshotMsg");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, sessionId) == 0, "product layout drift: EffectPreviewSnapshotMsg.sessionId");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, snapshotSeq) == 8, "product layout drift: EffectPreviewSnapshotMsg.snapshotSeq");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, step) == 12, "product layout drift: EffectPreviewSnapshotMsg.step");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, time) == 16, "product layout drift: EffectPreviewSnapshotMsg.time");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, _reserved) == 20, "product layout drift: EffectPreviewSnapshotMsg._reserved");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, parts) == 24, "product layout drift: EffectPreviewSnapshotMsg.parts");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, slots) == 32, "product layout drift: EffectPreviewSnapshotMsg.slots");
static_assert(offsetof(::zen::EffectPreviewSnapshotMsg, bytes) == 40, "product layout drift: EffectPreviewSnapshotMsg.bytes");

static_assert(sizeof(::zen::SceneBeginLoadMsg) == 16, "product layout drift: SceneBeginLoadMsg");
static_assert(alignof(::zen::SceneBeginLoadMsg) == 8, "product layout drift: SceneBeginLoadMsg");
static_assert(offsetof(::zen::SceneBeginLoadMsg, level) == 0, "product layout drift: SceneBeginLoadMsg.level");

static_assert(sizeof(::zen::SceneCollisionChannelEntry) == 12, "product layout drift: SceneCollisionChannelEntry");
static_assert(alignof(::zen::SceneCollisionChannelEntry) == 4, "product layout drift: SceneCollisionChannelEntry");
static_assert(offsetof(::zen::SceneCollisionChannelEntry, name) == 0, "product layout drift: SceneCollisionChannelEntry.name");
static_assert(offsetof(::zen::SceneCollisionChannelEntry, bit) == 8, "product layout drift: SceneCollisionChannelEntry.bit");
static_assert(offsetof(::zen::SceneCollisionChannelEntry, defaultResponse) == 9, "product layout drift: SceneCollisionChannelEntry.defaultResponse");

static_assert(sizeof(::zen::SceneCollisionPresetEntry) == 24, "product layout drift: SceneCollisionPresetEntry");
static_assert(alignof(::zen::SceneCollisionPresetEntry) == 8, "product layout drift: SceneCollisionPresetEntry");
static_assert(offsetof(::zen::SceneCollisionPresetEntry, name) == 0, "product layout drift: SceneCollisionPresetEntry.name");
static_assert(offsetof(::zen::SceneCollisionPresetEntry, responses) == 8, "product layout drift: SceneCollisionPresetEntry.responses");
static_assert(offsetof(::zen::SceneCollisionPresetEntry, objectChannel) == 16, "product layout drift: SceneCollisionPresetEntry.objectChannel");

static_assert(sizeof(::zen::SceneGameSettingsMsg) == 64, "product layout drift: SceneGameSettingsMsg");
static_assert(alignof(::zen::SceneGameSettingsMsg) == 8, "product layout drift: SceneGameSettingsMsg");
static_assert(offsetof(::zen::SceneGameSettingsMsg, levelExperience) == 0, "product layout drift: SceneGameSettingsMsg.levelExperience");
static_assert(offsetof(::zen::SceneGameSettingsMsg, projectExperience) == 16, "product layout drift: SceneGameSettingsMsg.projectExperience");
static_assert(offsetof(::zen::SceneGameSettingsMsg, projectDefaultRules) == 32, "product layout drift: SceneGameSettingsMsg.projectDefaultRules");
static_assert(offsetof(::zen::SceneGameSettingsMsg, levelExperienceChoice) == 40, "product layout drift: SceneGameSettingsMsg.levelExperienceChoice");
static_assert(offsetof(::zen::SceneGameSettingsMsg, collisionChannels) == 44, "product layout drift: SceneGameSettingsMsg.collisionChannels");
static_assert(offsetof(::zen::SceneGameSettingsMsg, collisionPresets) == 52, "product layout drift: SceneGameSettingsMsg.collisionPresets");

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

static_assert(sizeof(::zen::SceneAttachComponentMsg) == 32, "product layout drift: SceneAttachComponentMsg");
static_assert(alignof(::zen::SceneAttachComponentMsg) == 8, "product layout drift: SceneAttachComponentMsg");
static_assert(offsetof(::zen::SceneAttachComponentMsg, entityId) == 0, "product layout drift: SceneAttachComponentMsg.entityId");
static_assert(offsetof(::zen::SceneAttachComponentMsg, componentTypeName) == 8, "product layout drift: SceneAttachComponentMsg.componentTypeName");
static_assert(offsetof(::zen::SceneAttachComponentMsg, fields) == 16, "product layout drift: SceneAttachComponentMsg.fields");
static_assert(offsetof(::zen::SceneAttachComponentMsg, componentId) == 24, "product layout drift: SceneAttachComponentMsg.componentId");

static_assert(sizeof(::zen::SceneDetachComponentMsg) == 24, "product layout drift: SceneDetachComponentMsg");
static_assert(alignof(::zen::SceneDetachComponentMsg) == 8, "product layout drift: SceneDetachComponentMsg");
static_assert(offsetof(::zen::SceneDetachComponentMsg, entityId) == 0, "product layout drift: SceneDetachComponentMsg.entityId");
static_assert(offsetof(::zen::SceneDetachComponentMsg, componentTypeName) == 8, "product layout drift: SceneDetachComponentMsg.componentTypeName");
static_assert(offsetof(::zen::SceneDetachComponentMsg, componentId) == 16, "product layout drift: SceneDetachComponentMsg.componentId");

static_assert(sizeof(::zen::SceneEntityReadyMsg) == 8, "product layout drift: SceneEntityReadyMsg");
static_assert(alignof(::zen::SceneEntityReadyMsg) == 8, "product layout drift: SceneEntityReadyMsg");
static_assert(offsetof(::zen::SceneEntityReadyMsg, entityId) == 0, "product layout drift: SceneEntityReadyMsg.entityId");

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

static_assert(sizeof(::zen::CameraSpeedChangedMsg) == 1, "product layout drift: CameraSpeedChangedMsg");
static_assert(alignof(::zen::CameraSpeedChangedMsg) == 1, "product layout drift: CameraSpeedChangedMsg");
static_assert(offsetof(::zen::CameraSpeedChangedMsg, level) == 0, "product layout drift: CameraSpeedChangedMsg.level");

static_assert(sizeof(::zen::PlayStateMsg) == 3, "product layout drift: PlayStateMsg");
static_assert(alignof(::zen::PlayStateMsg) == 1, "product layout drift: PlayStateMsg");
static_assert(offsetof(::zen::PlayStateMsg, playing) == 0, "product layout drift: PlayStateMsg.playing");
static_assert(offsetof(::zen::PlayStateMsg, pauseRequested) == 1, "product layout drift: PlayStateMsg.pauseRequested");
static_assert(offsetof(::zen::PlayStateMsg, pauseEffective) == 2, "product layout drift: PlayStateMsg.pauseEffective");

static_assert(sizeof(::zen::ConsoleCommandResultMsg) == 24, "product layout drift: ConsoleCommandResultMsg");
static_assert(alignof(::zen::ConsoleCommandResultMsg) == 8, "product layout drift: ConsoleCommandResultMsg");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, requestId) == 0, "product layout drift: ConsoleCommandResultMsg.requestId");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, ok) == 8, "product layout drift: ConsoleCommandResultMsg.ok");
static_assert(offsetof(::zen::ConsoleCommandResultMsg, text) == 12, "product layout drift: ConsoleCommandResultMsg.text");

static_assert(sizeof(::zen::RuntimeOperationMsg) == 24, "product layout drift: RuntimeOperationMsg");
static_assert(alignof(::zen::RuntimeOperationMsg) == 8, "product layout drift: RuntimeOperationMsg");
static_assert(offsetof(::zen::RuntimeOperationMsg, requestId) == 0, "product layout drift: RuntimeOperationMsg.requestId");
static_assert(offsetof(::zen::RuntimeOperationMsg, name) == 8, "product layout drift: RuntimeOperationMsg.name");
static_assert(offsetof(::zen::RuntimeOperationMsg, paramsJson) == 16, "product layout drift: RuntimeOperationMsg.paramsJson");

static_assert(sizeof(::zen::RuntimeOperationResultMsg) == 32, "product layout drift: RuntimeOperationResultMsg");
static_assert(alignof(::zen::RuntimeOperationResultMsg) == 8, "product layout drift: RuntimeOperationResultMsg");
static_assert(offsetof(::zen::RuntimeOperationResultMsg, requestId) == 0, "product layout drift: RuntimeOperationResultMsg.requestId");
static_assert(offsetof(::zen::RuntimeOperationResultMsg, ok) == 8, "product layout drift: RuntimeOperationResultMsg.ok");
static_assert(offsetof(::zen::RuntimeOperationResultMsg, resultJson) == 12, "product layout drift: RuntimeOperationResultMsg.resultJson");
static_assert(offsetof(::zen::RuntimeOperationResultMsg, error) == 20, "product layout drift: RuntimeOperationResultMsg.error");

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

static_assert(sizeof(::zen::TargetHelloMsg) == 40, "product layout drift: TargetHelloMsg");
static_assert(alignof(::zen::TargetHelloMsg) == 4, "product layout drift: TargetHelloMsg");
static_assert(offsetof(::zen::TargetHelloMsg, runtimeInstanceId) == 0, "product layout drift: TargetHelloMsg.runtimeInstanceId");
static_assert(offsetof(::zen::TargetHelloMsg, launchId) == 8, "product layout drift: TargetHelloMsg.launchId");
static_assert(offsetof(::zen::TargetHelloMsg, purpose) == 16, "product layout drift: TargetHelloMsg.purpose");
static_assert(offsetof(::zen::TargetHelloMsg, instanceName) == 20, "product layout drift: TargetHelloMsg.instanceName");
static_assert(offsetof(::zen::TargetHelloMsg, processId) == 28, "product layout drift: TargetHelloMsg.processId");
static_assert(offsetof(::zen::TargetHelloMsg, projectDir) == 32, "product layout drift: TargetHelloMsg.projectDir");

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

static_assert(sizeof(::zen::ComponentFieldsChangedMsg) == 32, "product layout drift: ComponentFieldsChangedMsg");
static_assert(alignof(::zen::ComponentFieldsChangedMsg) == 8, "product layout drift: ComponentFieldsChangedMsg");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, entityId) == 0, "product layout drift: ComponentFieldsChangedMsg.entityId");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, componentId) == 8, "product layout drift: ComponentFieldsChangedMsg.componentId");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, phase) == 16, "product layout drift: ComponentFieldsChangedMsg.phase");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, _reserved0) == 17, "product layout drift: ComponentFieldsChangedMsg._reserved0");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, _reserved1) == 18, "product layout drift: ComponentFieldsChangedMsg._reserved1");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, _reserved2) == 20, "product layout drift: ComponentFieldsChangedMsg._reserved2");
static_assert(offsetof(::zen::ComponentFieldsChangedMsg, fields) == 24, "product layout drift: ComponentFieldsChangedMsg.fields");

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

static_assert(sizeof(::zen::SetSceneViewportSettingsMsg) == 24, "product layout drift: SetSceneViewportSettingsMsg");
static_assert(alignof(::zen::SetSceneViewportSettingsMsg) == 8, "product layout drift: SetSceneViewportSettingsMsg");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, sessionId) == 0, "product layout drift: SetSceneViewportSettingsMsg.sessionId");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, viewMode) == 8, "product layout drift: SetSceneViewportSettingsMsg.viewMode");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showGrid) == 9, "product layout drift: SetSceneViewportSettingsMsg.showGrid");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showEditorIcons) == 10, "product layout drift: SetSceneViewportSettingsMsg.showEditorIcons");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showViewAxes) == 11, "product layout drift: SetSceneViewportSettingsMsg.showViewAxes");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, axisView) == 12, "product layout drift: SetSceneViewportSettingsMsg.axisView");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, _reserved0) == 13, "product layout drift: SetSceneViewportSettingsMsg._reserved0");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, _reserved1) == 14, "product layout drift: SetSceneViewportSettingsMsg._reserved1");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, showFlags) == 16, "product layout drift: SetSceneViewportSettingsMsg.showFlags");
static_assert(offsetof(::zen::SetSceneViewportSettingsMsg, _reserved2) == 20, "product layout drift: SetSceneViewportSettingsMsg._reserved2");

static_assert(sizeof(::zen::SceneViewportReadyMsg) == 16, "product layout drift: SceneViewportReadyMsg");
static_assert(alignof(::zen::SceneViewportReadyMsg) == 8, "product layout drift: SceneViewportReadyMsg");
static_assert(offsetof(::zen::SceneViewportReadyMsg, sessionId) == 0, "product layout drift: SceneViewportReadyMsg.sessionId");
static_assert(offsetof(::zen::SceneViewportReadyMsg, hwnd) == 8, "product layout drift: SceneViewportReadyMsg.hwnd");

static_assert(sizeof(::zen::TerrainBrushToolMsg) == 72, "product layout drift: TerrainBrushToolMsg");
static_assert(alignof(::zen::TerrainBrushToolMsg) == 8, "product layout drift: TerrainBrushToolMsg");
static_assert(offsetof(::zen::TerrainBrushToolMsg, enabled) == 0, "product layout drift: TerrainBrushToolMsg.enabled");
static_assert(offsetof(::zen::TerrainBrushToolMsg, mode) == 1, "product layout drift: TerrainBrushToolMsg.mode");
static_assert(offsetof(::zen::TerrainBrushToolMsg, canWrite) == 2, "product layout drift: TerrainBrushToolMsg.canWrite");
static_assert(offsetof(::zen::TerrainBrushToolMsg, flattenFromStart) == 3, "product layout drift: TerrainBrushToolMsg.flattenFromStart");
static_assert(offsetof(::zen::TerrainBrushToolMsg, radius) == 4, "product layout drift: TerrainBrushToolMsg.radius");
static_assert(offsetof(::zen::TerrainBrushToolMsg, hardness) == 8, "product layout drift: TerrainBrushToolMsg.hardness");
static_assert(offsetof(::zen::TerrainBrushToolMsg, strength) == 12, "product layout drift: TerrainBrushToolMsg.strength");
static_assert(offsetof(::zen::TerrainBrushToolMsg, targetHeight) == 16, "product layout drift: TerrainBrushToolMsg.targetHeight");
static_assert(offsetof(::zen::TerrainBrushToolMsg, heightAlpha) == 20, "product layout drift: TerrainBrushToolMsg.heightAlpha");
static_assert(offsetof(::zen::TerrainBrushToolMsg, heightUnit) == 24, "product layout drift: TerrainBrushToolMsg.heightUnit");
static_assert(offsetof(::zen::TerrainBrushToolMsg, layerId) == 32, "product layout drift: TerrainBrushToolMsg.layerId");
static_assert(offsetof(::zen::TerrainBrushToolMsg, target) == 48, "product layout drift: TerrainBrushToolMsg.target");
static_assert(offsetof(::zen::TerrainBrushToolMsg, penPressure) == 49, "product layout drift: TerrainBrushToolMsg.penPressure");
static_assert(offsetof(::zen::TerrainBrushToolMsg, liveSession) == 50, "product layout drift: TerrainBrushToolMsg.liveSession");
static_assert(offsetof(::zen::TerrainBrushToolMsg, falloff) == 51, "product layout drift: TerrainBrushToolMsg.falloff");
static_assert(offsetof(::zen::TerrainBrushToolMsg, buildup) == 52, "product layout drift: TerrainBrushToolMsg.buildup");
static_assert(offsetof(::zen::TerrainBrushToolMsg, shape) == 56, "product layout drift: TerrainBrushToolMsg.shape");
static_assert(offsetof(::zen::TerrainBrushToolMsg, maskRotation) == 60, "product layout drift: TerrainBrushToolMsg.maskRotation");
static_assert(offsetof(::zen::TerrainBrushToolMsg, patternScale) == 64, "product layout drift: TerrainBrushToolMsg.patternScale");
static_assert(offsetof(::zen::TerrainBrushToolMsg, invert) == 68, "product layout drift: TerrainBrushToolMsg.invert");

static_assert(sizeof(::zen::TerrainBrushMaskMsg) == 16, "product layout drift: TerrainBrushMaskMsg");
static_assert(alignof(::zen::TerrainBrushMaskMsg) == 4, "product layout drift: TerrainBrushMaskMsg");
static_assert(offsetof(::zen::TerrainBrushMaskMsg, width) == 0, "product layout drift: TerrainBrushMaskMsg.width");
static_assert(offsetof(::zen::TerrainBrushMaskMsg, height) == 4, "product layout drift: TerrainBrushMaskMsg.height");
static_assert(offsetof(::zen::TerrainBrushMaskMsg, data) == 8, "product layout drift: TerrainBrushMaskMsg.data");

static_assert(sizeof(::zen::TerrainBrushStampsMsg) == 64, "product layout drift: TerrainBrushStampsMsg");
static_assert(alignof(::zen::TerrainBrushStampsMsg) == 8, "product layout drift: TerrainBrushStampsMsg");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, terrainGuid) == 0, "product layout drift: TerrainBrushStampsMsg.terrainGuid");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, strokeId) == 16, "product layout drift: TerrainBrushStampsMsg.strokeId");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, target) == 20, "product layout drift: TerrainBrushStampsMsg.target");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, phase) == 24, "product layout drift: TerrainBrushStampsMsg.phase");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, invert) == 28, "product layout drift: TerrainBrushStampsMsg.invert");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, radius) == 32, "product layout drift: TerrainBrushStampsMsg.radius");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, hardness) == 36, "product layout drift: TerrainBrushStampsMsg.hardness");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, strength) == 40, "product layout drift: TerrainBrushStampsMsg.strength");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, stamps) == 44, "product layout drift: TerrainBrushStampsMsg.stamps");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, translationX) == 52, "product layout drift: TerrainBrushStampsMsg.translationX");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, translationY) == 56, "product layout drift: TerrainBrushStampsMsg.translationY");
static_assert(offsetof(::zen::TerrainBrushStampsMsg, translationZ) == 60, "product layout drift: TerrainBrushStampsMsg.translationZ");

static_assert(sizeof(::zen::FoliageBrushMsg) == 24, "product layout drift: FoliageBrushMsg");
static_assert(alignof(::zen::FoliageBrushMsg) == 4, "product layout drift: FoliageBrushMsg");
static_assert(offsetof(::zen::FoliageBrushMsg, strokeId) == 0, "product layout drift: FoliageBrushMsg.strokeId");
static_assert(offsetof(::zen::FoliageBrushMsg, phase) == 4, "product layout drift: FoliageBrushMsg.phase");
static_assert(offsetof(::zen::FoliageBrushMsg, erase) == 8, "product layout drift: FoliageBrushMsg.erase");
static_assert(offsetof(::zen::FoliageBrushMsg, radius) == 12, "product layout drift: FoliageBrushMsg.radius");
static_assert(offsetof(::zen::FoliageBrushMsg, data) == 16, "product layout drift: FoliageBrushMsg.data");

static_assert(sizeof(::zen::TerrainWorldDataUploadMsg) == 40, "product layout drift: TerrainWorldDataUploadMsg");
static_assert(alignof(::zen::TerrainWorldDataUploadMsg) == 8, "product layout drift: TerrainWorldDataUploadMsg");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, terrainGuid) == 0, "product layout drift: TerrainWorldDataUploadMsg.terrainGuid");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, slot) == 16, "product layout drift: TerrainWorldDataUploadMsg.slot");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, lod) == 20, "product layout drift: TerrainWorldDataUploadMsg.lod");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, gridX) == 24, "product layout drift: TerrainWorldDataUploadMsg.gridX");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, gridZ) == 28, "product layout drift: TerrainWorldDataUploadMsg.gridZ");
static_assert(offsetof(::zen::TerrainWorldDataUploadMsg, data) == 32, "product layout drift: TerrainWorldDataUploadMsg.data");

static_assert(sizeof(::zen::TerrainEditUploadDeltaMsg) == 48, "product layout drift: TerrainEditUploadDeltaMsg");
static_assert(alignof(::zen::TerrainEditUploadDeltaMsg) == 8, "product layout drift: TerrainEditUploadDeltaMsg");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, sectorX) == 0, "product layout drift: TerrainEditUploadDeltaMsg.sectorX");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, sectorZ) == 4, "product layout drift: TerrainEditUploadDeltaMsg.sectorZ");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, initial) == 8, "product layout drift: TerrainEditUploadDeltaMsg.initial");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, _reserved0) == 12, "product layout drift: TerrainEditUploadDeltaMsg._reserved0");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, delta) == 16, "product layout drift: TerrainEditUploadDeltaMsg.delta");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, sessionId) == 24, "product layout drift: TerrainEditUploadDeltaMsg.sessionId");
static_assert(offsetof(::zen::TerrainEditUploadDeltaMsg, layerId) == 32, "product layout drift: TerrainEditUploadDeltaMsg.layerId");

static_assert(sizeof(::zen::TerrainEditBaseAdjustMsg) == 24, "product layout drift: TerrainEditBaseAdjustMsg");
static_assert(alignof(::zen::TerrainEditBaseAdjustMsg) == 4, "product layout drift: TerrainEditBaseAdjustMsg");
static_assert(offsetof(::zen::TerrainEditBaseAdjustMsg, sessionId) == 0, "product layout drift: TerrainEditBaseAdjustMsg.sessionId");
static_assert(offsetof(::zen::TerrainEditBaseAdjustMsg, sectorX) == 4, "product layout drift: TerrainEditBaseAdjustMsg.sectorX");
static_assert(offsetof(::zen::TerrainEditBaseAdjustMsg, sectorZ) == 8, "product layout drift: TerrainEditBaseAdjustMsg.sectorZ");
static_assert(offsetof(::zen::TerrainEditBaseAdjustMsg, _reserved0) == 12, "product layout drift: TerrainEditBaseAdjustMsg._reserved0");
static_assert(offsetof(::zen::TerrainEditBaseAdjustMsg, offsets) == 16, "product layout drift: TerrainEditBaseAdjustMsg.offsets");

static_assert(sizeof(::zen::TerrainEditSessionBeganMsg) == 48, "product layout drift: TerrainEditSessionBeganMsg");
static_assert(alignof(::zen::TerrainEditSessionBeganMsg) == 8, "product layout drift: TerrainEditSessionBeganMsg");
static_assert(offsetof(::zen::TerrainEditSessionBeganMsg, terrainGuid) == 0, "product layout drift: TerrainEditSessionBeganMsg.terrainGuid");
static_assert(offsetof(::zen::TerrainEditSessionBeganMsg, sectorsX) == 16, "product layout drift: TerrainEditSessionBeganMsg.sectorsX");
static_assert(offsetof(::zen::TerrainEditSessionBeganMsg, sectorsZ) == 20, "product layout drift: TerrainEditSessionBeganMsg.sectorsZ");
static_assert(offsetof(::zen::TerrainEditSessionBeganMsg, sessionId) == 24, "product layout drift: TerrainEditSessionBeganMsg.sessionId");
static_assert(offsetof(::zen::TerrainEditSessionBeganMsg, layerId) == 32, "product layout drift: TerrainEditSessionBeganMsg.layerId");

static_assert(sizeof(::zen::TerrainEditSectorDeltaMsg) == 72, "product layout drift: TerrainEditSectorDeltaMsg");
static_assert(alignof(::zen::TerrainEditSectorDeltaMsg) == 8, "product layout drift: TerrainEditSectorDeltaMsg");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, terrainGuid) == 0, "product layout drift: TerrainEditSectorDeltaMsg.terrainGuid");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, strokeId) == 16, "product layout drift: TerrainEditSectorDeltaMsg.strokeId");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorX) == 20, "product layout drift: TerrainEditSectorDeltaMsg.sectorX");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorZ) == 24, "product layout drift: TerrainEditSectorDeltaMsg.sectorZ");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorsX) == 28, "product layout drift: TerrainEditSectorDeltaMsg.sectorsX");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorsZ) == 32, "product layout drift: TerrainEditSectorDeltaMsg.sectorsZ");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorCount) == 36, "product layout drift: TerrainEditSectorDeltaMsg.sectorCount");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, sectorIndex) == 40, "product layout drift: TerrainEditSectorDeltaMsg.sectorIndex");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, delta) == 44, "product layout drift: TerrainEditSectorDeltaMsg.delta");
static_assert(offsetof(::zen::TerrainEditSectorDeltaMsg, layerId) == 56, "product layout drift: TerrainEditSectorDeltaMsg.layerId");

static_assert(sizeof(::zen::TerrainErosionBakeMsg) == 72, "product layout drift: TerrainErosionBakeMsg");
static_assert(alignof(::zen::TerrainErosionBakeMsg) == 4, "product layout drift: TerrainErosionBakeMsg");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, seed) == 0, "product layout drift: TerrainErosionBakeMsg.seed");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, dropletCount) == 4, "product layout drift: TerrainErosionBakeMsg.dropletCount");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, maxLifetime) == 8, "product layout drift: TerrainErosionBakeMsg.maxLifetime");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, erosionRadius) == 12, "product layout drift: TerrainErosionBakeMsg.erosionRadius");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, thermalIterations) == 16, "product layout drift: TerrainErosionBakeMsg.thermalIterations");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, _reserved0) == 20, "product layout drift: TerrainErosionBakeMsg._reserved0");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, inertia) == 24, "product layout drift: TerrainErosionBakeMsg.inertia");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, sedimentCapacityFactor) == 28, "product layout drift: TerrainErosionBakeMsg.sedimentCapacityFactor");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, minSedimentCapacity) == 32, "product layout drift: TerrainErosionBakeMsg.minSedimentCapacity");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, depositSpeed) == 36, "product layout drift: TerrainErosionBakeMsg.depositSpeed");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, erodeSpeed) == 40, "product layout drift: TerrainErosionBakeMsg.erodeSpeed");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, evaporateSpeed) == 44, "product layout drift: TerrainErosionBakeMsg.evaporateSpeed");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, gravity) == 48, "product layout drift: TerrainErosionBakeMsg.gravity");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, initialWater) == 52, "product layout drift: TerrainErosionBakeMsg.initialWater");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, initialSpeed) == 56, "product layout drift: TerrainErosionBakeMsg.initialSpeed");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, thermalTalusTan) == 60, "product layout drift: TerrainErosionBakeMsg.thermalTalusTan");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, thermalRate) == 64, "product layout drift: TerrainErosionBakeMsg.thermalRate");
static_assert(offsetof(::zen::TerrainErosionBakeMsg, heightUnit) == 68, "product layout drift: TerrainErosionBakeMsg.heightUnit");

static_assert(sizeof(::zen::TerrainErosionStatusMsg) == 32, "product layout drift: TerrainErosionStatusMsg");
static_assert(alignof(::zen::TerrainErosionStatusMsg) == 8, "product layout drift: TerrainErosionStatusMsg");
static_assert(offsetof(::zen::TerrainErosionStatusMsg, terrainGuid) == 0, "product layout drift: TerrainErosionStatusMsg.terrainGuid");
static_assert(offsetof(::zen::TerrainErosionStatusMsg, bakeId) == 16, "product layout drift: TerrainErosionStatusMsg.bakeId");
static_assert(offsetof(::zen::TerrainErosionStatusMsg, state) == 20, "product layout drift: TerrainErosionStatusMsg.state");
static_assert(offsetof(::zen::TerrainErosionStatusMsg, progress) == 24, "product layout drift: TerrainErosionStatusMsg.progress");
static_assert(offsetof(::zen::TerrainErosionStatusMsg, _reserved0) == 28, "product layout drift: TerrainErosionStatusMsg._reserved0");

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
ZEN_BEGIN_REFLECT_CLASS(RuntimeOperationSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(RuntimeOperationSubsystem)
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
ZEN_BEGIN_REFLECT_CLASS(TerrainBrushSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(TerrainBrushSubsystem)
}

namespace zen
{
ZEN_BEGIN_REFLECT_CLASS(ViewportCaptureSubsystem)
	ZEN_REFLECT_SUPER(EditorSubsystem)
ZEN_END_REFLECT(ViewportCaptureSubsystem)
}
