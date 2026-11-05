#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace zen
{
	class GpuUploadManager;
	class PsoCache;
	class ShaderLibrary;

	/**
	* アイコン 1 個の記述(binder が component + world transform から充填する純データ)。
	* アイコン名/色は登録面(EditorIconRegistry)由来で、Renderer は component 型を知らない。
	* icon はアイコン PNG のファイル名(拡張子なし)。未知の名前はプレースホルダ表示+警告(1 回)。
	*/
	struct EditorIconDesc final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		StringId icon{};
		LinearColor tint{ 1.0f, 1.0f, 1.0f, 1.0f };
	};

	struct EditorIconInstance final
	{
		EditorIconDesc desc{};
		// ピッキング/選択はインスタンス単位の永続データ(MeshInstance と同じ規約)。
		uint32_t pickingId{ 0 }; // 0 = ピック対象外(binder が entity と対応づけて採番)
		bool selected{ false };  // 選択中(アウトラインのマスク描画対象)
	};

	/** EditorIconFeature 内の 1 アイコンを指す安定ハンドル(取得側 = RenderSceneBinder が保持)。 */
	using EditorIconHandle = dod::slot_map_key64<EditorIconInstance>;

	/**
	* エディタ開発アイコンの feature(メッシュを持たないコンポーネントの選択可能ビルボード)。
	* MeshFeature と同形の単一走査で、view の DrawListMask に従い 3 リストへ提出する:
	*  - EditorIcon    : LDR カラー合成(EditorIconPass が消費。奥→手前ソート済み sortKey)
	*  - Picking       : pickingId != 0 のみ(パケットは専用ビルボード PSO を運ぶ =
	*                    ID パスの set-once メッシュ PSO を上書きする。**feature の登録順が
	*                    MeshFeature より後**であることが前提 = メッシュ packet が先に並ぶ)
	*  - SelectionMask : selected のみ(同上。選択アウトラインがタダで乗る)
	* 表示の真実は per-view の RenderViewSettings.showEditorIcons(false なら 3 リストとも提出しない
	* = 非表示のアイコンはクリックも奪わない)。
	* アトラス(R8 カバレッジ)は起動時に Engine/Assets/Icons/Editor/*.png(白絵+透明・64x64。
	* アルファ=カバレッジ)をディレクトリ走査して詰める。セル 0 は手続き生成のプレースホルダで、
	* PNG 欠落/未知名はそこへフォールバック(警告ログ 1 回)。3 つのビルボード PSO も本 feature が所有。
	*/
	class ZNRENDERER_API EditorIconFeature final : public IRenderFeature
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"EditorIconFeature" };

		EditorIconFeature(rhi::Device& device, GpuUploadManager& uploads,
			ShaderLibrary& shaders, PsoCache& psoCache);
		~EditorIconFeature() override;

		EditorIconFeature(const EditorIconFeature&) = delete;
		EditorIconFeature& operator=(const EditorIconFeature&) = delete;

		[[nodiscard]] EditorIconHandle AcquireIcon(const EditorIconDesc& desc);
		void UpdateIcon(EditorIconHandle handle, const EditorIconDesc& desc);
		/** アイコンを外す。無効ハンドルは no-op(冪等)。 */
		void ReleaseIcon(EditorIconHandle handle);

		/** GPU ピッキング ID を設定する(0 = ピック対象外。binder が entity と対応づけて採番)。 */
		void SetPickingId(EditorIconHandle handle, uint32_t pickingId);

		/** 選択状態を設定する(アウトラインのマスク描画対象)。無効ハンドルは no-op。 */
		void SetSelected(EditorIconHandle handle, bool selected);

		/** 全アイコンの選択を解除する(選択セット差し替えの起点)。 */
		void ClearSelection();

		/** 選択中のアイコンが 1 つでもあるか(SelectionMask リスト収集要否の判定)。 */
		[[nodiscard]] bool HasSelection() const noexcept { return _selectedCount > 0; }

		[[nodiscard]] uint32_t IconCount() const noexcept { return static_cast<uint32_t>(_icons.size()); }

		/** 画面上のアイコンサイズ(px)。 */
		void SetIconSizePx(float sizePx) noexcept { _iconSizePx = sizePx; }
		[[nodiscard]] float IconSizePx() const noexcept { return _iconSizePx; }

		/**
		* view の DrawListMask が要求するリストへ、アイコン 1 回走査で候補を提出する。
		* per-view の showEditorIcons が false なら何も提出しない(表示も選択も per-view で消える)。
		*/
		void CollectDrawPackets(RenderView& view) override;

	private:
		void CreateAtlas(GpuUploadManager& uploads);
		/** icon 名 → アトラスセル(未知はプレースホルダ 0 + 警告 1 回)。 */
		[[nodiscard]] uint32_t ResolveCell(StringId icon);

		rhi::Device& _device;
		rhi::TextureHandle _atlas{};                   // R8 カバレッジのアイコンアトラス(PNG 走査・所有)
		uint32_t _atlasSrv{ rhi::InvalidBindlessIndex };
		uint32_t _atlasCells{ 1 };                     // 詰めたセル数(0 = プレースホルダ込み)
		std::unordered_map<StringId, uint32_t> _iconCells{}; // icon 名 → セル index
		std::unordered_set<StringId> _warnedIcons{};   // 未知名の警告を 1 回に抑える
		LdrPipelines _colorPipeline{};                 // LDR 合成(EditorIcon リスト。深度は PS 手動)。FinalColor の 8 / 10 bit の 2 版
		rhi::PipelineHandle _idPipeline{};             // ピッキング ID(R32_Uint + シーン深度 GreaterEqual)
		rhi::PipelineHandle _maskPipeline{};           // 選択マスク(R8_Unorm・深度なし)
		dod::slot_map<EditorIconInstance> _icons{};    // 保持型(handle で増分更新)
		uint32_t _selectedCount{ 0 };                  // HasSelection の O(1) 判定
		float _iconSizePx{ 32.0f };                    // 画面上ほぼ一定のスプライトサイズ
	};
}
