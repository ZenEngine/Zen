#pragma once
#include <ZnRenderCore/DebugDrawCategory.h>
#include <cstdint>

namespace zen
{
	/**
	* view の表示モード(表示の真実は **per-view** の RenderViewSettings.viewMode ただ一つ)。
	* 先頭はユーザー向けの curated セット、Depth 以降は開発者向けのバッファ可視化
	* (旧グローバル CVar r.DebugView = DebugViewMode をここへ統合した。グローバル系統は廃止済みで、
	* メインビューポートは viewport.viewmode、プレビュー窓は preview.viewmode がこれを書く)。
	*/
	enum class ViewMode : uint8_t
	{
		Lit = 0,
		Unlit,       // 1: ライティング無し(ジオメトリ=アルベド、背景=空。DebugViewPass の Unlit モード)
		BaseColor,   // 2
		WorldNormal, // 3
		Roughness,   // 4
		Metallic,    // 5
		Wireframe,   // 6: ワイヤフレーム(全ジオメトリを線描画で置き換え。WireframePass)

		// ---- ここから開発者向けバッファ可視化(旧 DebugViewMode の統合分) ----
		Depth,               // 7: 線形化深度
		Ssao,                // 8: SSAO AO term
		SceneColorHdr,       // 9: HDR シーンカラー(トーンマップ前)
		RtAlbedo,            // 10: カメラレイの RayQuery(TLAS/シェーディングテーブル検証)
		RtNormal,            // 11: レイヒットの幾何法線
		RtInstance,          // 12: エントリ index の色分け(インスタンス/ジオメトリ境界)
		AmbientSh,           // 13: 現在の拡散アンビエント SH(gi.bakeprobe 前後の比較)
		Hzb,                 // 14: 深度ピラミッド(Hi-Z)。GPU オクルージョンカリングの土台の確認用
		Meshlet,             // 15: VisBuffer のメッシュレット分割(要 r.VisBuffer 1)
		PipelineAttribution, // 16: 経路色分け(緑=VisBuffer/メッシュレット 赤=レガシー)
		// ---- マイクロポリゴン(MPH)デバッグビュー(GDC2026 Anvil p91/p94 相当。要 r.VisBuffer 1) ----
		TriangleDensity,     // 17: 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満=SW ラスタ向き)
		ClusterLod,          // 18: クラスタ LOD 段(cullInfo.lodError×maxScale の log2 バンドで着色)
		RasterClass,         // 19: SW/HW ラスタ帰属(hybrid の slotClass。非 hybrid は全 HW 色)
		Overdraw,            // 20: 画素あたりのラスタ回数(HW 経路の PS カウンタ。SW/masked は非計上)
		// ---- シェーディング/ライティングの内訳(G-Buffer と各段の中間結果をそのまま見る) ----
		ShadingModel,        // 21: G-Buffer0 alpha のシェーディングモデル(灰=既定 赤=肌SSS 緑=植生 青=クリアコート)
		WorldPosition,       // 22: 深度から復元したワールド座標(1m グリッドの色帯。スケール/原点ずれの確認)
		Velocity,            // 23: 速度バッファ(色相=向き・明度=大きさ。TAA/モーションブラーの入力)
		LightComplexity,     // 24: クラスタあたりのローカルライト件数ヒートマップ(0=暗 → 上限=赤)
		Luminance,           // 25: 露出後輝度の false color(EV 段。露出合わせ/白飛び黒潰れの判定)
		NumericCheck,        // 26: SceneColor の NaN(マゼンタ)/Inf(黄)/負値(シアン)検出
		Ssr,                 // 27: SSR term(rgb=放射輝度)。不在 = r.SSR 0 か履歴未確定
		VolumetricFog,       // 28: フォグの inscatter(rgb)と透過率。froxel を画素深度で引く
		SssDiffuse,          // 29: 肌の拡散放射照度(r.SSS のぼかし入力)
		// ---- ライティング内訳(**通常描画のまま**ライティングパスの入出力を差し替える。
		//      DebugViewPass ではなく LightingNode が view の ViewMode を見て切り替える) ----
		LightingOnly,        // 30: アルベドを中間グレーに潰し完全拡散で描く(光と影の分布だけを見る)
		DetailLighting,      // 31: アルベドだけ潰し粗さ/金属度は保つ(法線マップのディテールを見る)
		DirectOnly,          // 32: 直接光のみ(環境光/IBL/GI/SSR を落とす)
		IndirectOnly,        // 33: 間接光のみ(直接光の全灯を落とす)
		// ---- アセット/マテリアルの同定(要 r.VisBuffer 1。payload → インスタンス → スロットで復元) ----
		MaterialId,          // 34: マテリアル同一性(パラメータオフセット)のハッシュ色
		ObjectId,            // 35: インスタンス同一性(ピッキング ID)のハッシュ色
		TexelDensity,        // 36: テクセル密度(1px あたりのテクセル数。緑=1:1・赤=不足・青=過剰)
		ShaderComplexity,    // 37: マテリアル PS のコスト熱図(cook 済み DXIL 長。緑=軽 → 赤=重)
		// ---- 地形(ProceduralLandscape.md §13.7) ----
		TerrainWorldData,    // 38: 地形 WorldData 層(r.Terrain.WorldDataView のスロット。既定 = Paint0)を Lit の上に熱図で重ねる
		// ---- テクスチャストリーミング(VideoMemoryBudget.md §8)----
		TextureStreaming,    // 39: 画素が要る mip と常駐 mip の比較(緑 = 適正 / 黄・橙 = 不足 / 水色 = 過剰 / 赤 = 最高解像度でも不足 / 灰 = 対象外)
		// ---- G-Buffer3(GBufferEmissiveAoUnlit.md)----
		Emissive,            // 40: G-Buffer3 rgb(エミッシブ / Unlit の色)に露出だけ掛けた値
		MaterialAo,          // 41: G-Buffer3 a(マテリアル AO。白 = 遮蔽なし。SSAO とは別の項)
		// ---- 肌 SSS(SubsurfaceScattering.md §8.5)----
		SssProfile,          // 42: プロファイルの枠番号を色分け(明度 = Subsurface Scale。灰 = 肌でない)
		SssThickness,        // 43: 太陽の透過に使った厚み(シャドウ深度差 + 厚みピン。青 = 薄い → 赤 = 厚い。灰 = 情報なし)
		// ---- テクスチャストリーミングの見積もりの検証(VideoMemoryBudget.md §8.4)----
		MeshUvDensity,       // 44: cook の UV0 の密度と、画素の三角形の実際の密度の比較(緑 = 一致 / 水色・青 = 見積もりが細かすぎる / 黄・橙 = 粗すぎる)
		PrimitiveDistance,   // 45: 見積もりの距離(箱の一番近い点まで)と、画素の実際の距離の比較(緑 = 一致 / 水色・青 = 実際の方が遠い = 見積もりが細かすぎる)

		Count
	};

	/**
	* view 単位のショーフラグ(描画機能のオンオフ)。
	*
	* 判定は **「グローバル CVar AND このフラグ」**: CVar はエンジン全体のキルスイッチ/品質段
	* (r.Bloom 0 で全 view から Bloom が消える)、フラグは**この viewport だけ**落とす口。
	* DOF / モーションブラーが先にこの形(r.DOF 0 = 全 view Off / 1 = view 設定に従う)で入っていたので、
	* 残りの機能をそれに揃えたもの。4 分割で「左は SSR あり・右は無し」の並置比較ができる。
	*
	* ここに無い機能は**既に per-view が真実**なので足していない:
	*  - 露出(自動/固定)= ポストプロセスの基底(ViewState.postProcessBase の ExposureParams)/ グリッド・アイコン・軸ナビ = show* の bool
	*  - トーンマップの素通し = ViewMode::SceneColorHdr(露出のみの生 HDR)が同じ絵を出す
	*/
	enum class ShowFlags : uint32_t
	{
		None = 0,
		/**
		* ポストプロセス群の親。落とすと Bloom / 被写界深度 / モーションブラーがまとめて止まる
		* (UE の Show ▸ Post Processing のグループトグルと同じ役割)。アンチエイリアスと
		* ライティング機能は**この親に含めない**(UE も別グループ = 個別に切りたい対象)。
		*/
		PostProcessing = 1u << 0,
		Bloom = 1u << 1,
		DepthOfField = 1u << 2,
		MotionBlur = 1u << 3,
		/** TAA / FXAA / 外部テンポラルアップスケーラ(XeSS 等)。落とすとジッタ注入も止まる。 */
		AntiAliasing = 1u << 4,
		// ---- ライティング機能(UE の Lighting Features 相当。ポスト群の親には従わない) ----
		Ssao = 1u << 5,
		Ssr = 1u << 6,
		VolumetricFog = 1u << 7,
		VolumetricClouds = 1u << 8,
		// ---- コンポーネント可視化(配置ギズモ。DebugDrawCategory と 1 対 1) ----
		/** コライダー形状のワイヤ(ボックス/球/カプセル/メッシュコリジョン)。 */
		Collision = 1u << 9,
		/** ライトの影響範囲(減衰球・スポットの外角コーン)。 */
		LightGizmos = 1u << 10,
		/** リフレクションプローブの影響境界・遷移内枠・キャプチャ点。 */
		ReflectionProbeGizmos = 1u << 11,
		/** デカールの投影ボックス。 */
		DecalGizmos = 1u << 12,
		/** プレイヤー開始地点のカプセルと向き矢印。 */
		PlayerStartGizmos = 1u << 13,
		/** スプラインの曲線と制御点・接線のハンドル。 */
		SplineGizmos = 1u << 14,
		/** 地形ボリュームの足跡の輪郭。 */
		TerrainVolumeGizmos = 1u << 15,

		All = PostProcessing | Bloom | DepthOfField | MotionBlur | AntiAliasing
			| Ssao | Ssr | VolumetricFog | VolumetricClouds
			| Collision | LightGizmos | ReflectionProbeGizmos | DecalGizmos | PlayerStartGizmos | SplineGizmos
			| TerrainVolumeGizmos,
		/**
		* 新しいビューポートの既定。コリジョンだけ落とす(全コライダーのワイヤは調べるときに出すもの)。
		* 他の配置ギズモは既定で出す(どの個体を描くか = 全個体 / 選択中だけ、は visualizer ごとの方針)。
		*/
		Default = All & ~Collision,
	};

	[[nodiscard]] constexpr ShowFlags operator|(const ShowFlags a, const ShowFlags b) noexcept
	{
		return static_cast<ShowFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
	}

	[[nodiscard]] constexpr ShowFlags operator&(const ShowFlags a, const ShowFlags b) noexcept
	{
		return static_cast<ShowFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
	}

	[[nodiscard]] constexpr ShowFlags operator~(const ShowFlags a) noexcept
	{
		return static_cast<ShowFlags>(~static_cast<uint32_t>(a) & static_cast<uint32_t>(ShowFlags::All));
	}

	constexpr ShowFlags& operator|=(ShowFlags& a, const ShowFlags b) noexcept { a = a | b; return a; }
	constexpr ShowFlags& operator&=(ShowFlags& a, const ShowFlags b) noexcept { a = a & b; return a; }

	/** flag が集合に含まれるか(単一ビット前提。親の判定は RenderViewSettings::IsShown が担う)。 */
	[[nodiscard]] constexpr bool HasFlag(const ShowFlags set, const ShowFlags flag) noexcept
	{
		return (static_cast<uint32_t>(set) & static_cast<uint32_t>(flag)) != 0;
	}

	/**
	* デバッグ線分の用途分類 → ショーフラグ。Default(分類なし)は None を返す = ショーフラグで
	* 消えない(ビューは常に描く)。<see cref="ShowFlags::None"/> 以外が返ったビットだけ照合する。
	*/
	[[nodiscard]] constexpr ShowFlags ShowFlagForDebugCategory(const DebugDrawCategory category) noexcept
	{
		switch (category)
		{
		case DebugDrawCategory::Collision: return ShowFlags::Collision;
		case DebugDrawCategory::LightGizmo: return ShowFlags::LightGizmos;
		case DebugDrawCategory::ReflectionProbeGizmo: return ShowFlags::ReflectionProbeGizmos;
		case DebugDrawCategory::DecalGizmo: return ShowFlags::DecalGizmos;
		case DebugDrawCategory::PlayerStartGizmo: return ShowFlags::PlayerStartGizmos;
		case DebugDrawCategory::SplineGizmo: return ShowFlags::SplineGizmos;
		case DebugDrawCategory::TerrainVolumeGizmo: return ShowFlags::TerrainVolumeGizmos;
		case DebugDrawCategory::Default: break;
		}
		return ShowFlags::None;
	}

	/** ポストプロセス群の親(PostProcessing)に従う子フラグか。 */
	[[nodiscard]] constexpr bool IsPostProcessChild(const ShowFlags flag) noexcept
	{
		return HasFlag(ShowFlags::Bloom | ShowFlags::DepthOfField | ShowFlags::MotionBlur, flag);
	}

	/**
	* view 単位の永続的な描画設定。**所有者は ViewportContext**(Engine)で、結線層(RenderViewport)が
	* 毎フレーム RenderView へコピーし、RenderPipeline はそれを読むだけ。
	* CVar は新規 viewport の既定値やデバッグ操作に限定し、描画中の真実にはしない。
	*/
	struct RenderViewSettings final
	{
		ViewMode viewMode{ ViewMode::Lit };
		/**
		* 画面フェード(0 = そのまま / 1 = 黒)。トーンマップの出力に掛かる(暗転・暗転明け)。書き手はフレーム駆動側の
		* ScreenFade(暗転明けはテクスチャの先読みのゲートが開くまで黒を保てる。上限つき = 待ち続けない)。
		*/
		float screenFade{ 0.0f };
		/**
		* 描画機能のショーフラグ(既定 = コリジョン以外 ON = <see cref="ShowFlags::Default"/>)。各ノードは「グローバル CVar AND ここ」で判定する
		* (<see cref="IsShown"/>)。サムネイル/プレビュー viewport が個別に軽くしたいときもここを落とす。
		*/
		ShowFlags showFlags{ ShowFlags::Default };
		/**
		* <see cref="showFlags"/> を実際に効かせるか。false = **中身を残したまま全機能 ON として扱う**。
		*
		* ショーフラグはエディタの「表示 ▾」= **編集中の見え方**を弄る道具なので、PIE(GameWorld を
		* 描いているフレーム)では効かせない。書き手は EngineLoop で、毎フレーム「この viewport が
		* GameWorld のシーンを描いているか」で決める(プレビュー/サムネイル窓は play 中でも自分の
		* シーンを描くので影響を受けない)。
		*
		* **false のとき showFlags をクリアする実装にはしないこと** — Stop で編集中のトグルへ戻せなくなる。
		*/
		bool applyShowFlags{ true };
		/** エディタ床グリッドの表示(editorOverlays パイプラインのみ有効)。 */
		bool showGrid{ true };
		/**
		* エディタ開発アイコン(ライト/プローブ等のビルボードスプライト)の表示
		* (editorOverlays パイプラインのみ有効)。プレビュー/サムネイル viewport は false にする。
		*/
		bool showEditorIcons{ true };
		/**
		* メッシュ統計オーバーレイ(editorOverlays パイプラインのみ有効)。アセットプレビュー窓が
		* 表示中メッシュの値を毎フレーム書く(値も per-view のここが真実。MeshStatsPass が S2H 印字)。
		*/
		bool showMeshStats{ false };
		uint32_t meshStatsTriangleCount{ 0 }; // ポリゴン数(三角形)
		uint32_t meshStatsVertexCount{ 0 };   // 頂点数(cooked レンダー頂点)
		uint32_t meshStatsUvChannelCount{ 0 }; // UV チャネル数
		/**
		* ビューポート右上のワールド座標軸ナビ表示(editorOverlays パイプラインのみ有効)。
		* サムネイル viewport は false にする。
		*/
		bool showViewAxes{ true };
		/**
		* HDR 環境(外部キューブ)を背景に描くか。false = 環境は IBL にだけ使い、背景は無地チェッカー
		* (アセットプレビューの「背景表示」トグル。パイプライン desc の environmentBackground=false は
		* サムネイル用の恒久 OFF で、こちらは view 単位の切替)。
		*/
		bool showEnvironmentBackground{ true };
		/** 環境背景のぼかし(サンプルする mip。0 = 鮮明)。IBL には影響しない(背景の見た目だけ)。 */
		float environmentBackgroundBlur{ 0.0f };

		// ---- 以前はグローバル CVar だった「この view の見え方」(2026-11-15 に移した。グローバル系統は無い)----
		// CVar のままだと、1 つの viewport の見え方を変えるつもりが全 viewport(プレビュー窓・サムネイル)へ波及する。
		// メインビューポートは viewport.* のコンソールコマンドが書く(エディタのツールバーも同じコマンドを送る)。

		/**
		* リファレンス・パストレーサで描く(DXR 必須。NEE+MIS・プログレッシブ蓄積。旧 r.PathTracer)。
		* 非対応の機種・TLAS が未完成のフレームは通常の描画になる。バウンス数などの調整は r.PathTracer.* の CVar のまま。
		*/
		bool pathTracing{ false };
		/** GI のプローブボリュームのデバッグ球を重ねる(gi.bakevolume 後。ベイク中も進捗が見える。旧 r.GI.ShowProbes)。 */
		bool showGiProbes{ false };
		/**
		* 表示モード TerrainWorldData で重ねる WorldData 層のスロット(旧 r.Terrain.WorldDataView。既定 10 = Paint0):
		* 0 Height 1 Slope 2 Curvature 3 MaterialId 4 Flow 5 Occlusion 6 DistWater 7 DistRoad 8 DistObject 9 Occupancy 10〜 Paint / 属性。
		* 範囲外は描画側が丸める。
		*/
		uint8_t terrainWorldDataSlot{ 10 };
		/**
		* メッシュレットの遮蔽カリングの可視化(旧 r.VisBuffer.OcclusionDebug): 0 = Off / 1 = カリングせずに判定を記録し、
		* 表示モード Meshlet で赤く塗る(見えているのに消える物の可視化)/ 2 = 1 に加えて、代わりの判定の結果も数える(分類の診断)。
		*/
		uint8_t occlusionDebug{ 0 };

		/**
		* この view でその機能を表示するか。ポストプロセス群の子(Bloom / DOF / モーションブラー)は
		* **親 PostProcessing も同時に要求する**ので、呼び出し側が親を気にする必要はない。
		* グローバル CVar との AND は各ノードの責務(CVar = エンジン全体のキルスイッチ)。
		*/
		[[nodiscard]] constexpr bool IsShown(const ShowFlags flag) const noexcept
		{
			if (!applyShowFlags)
			{
				return true; // PIE / ゲーム描画: エディタのショーフラグは見ない(機能は CVar だけで決まる)
			}
			if (IsPostProcessChild(flag) && !HasFlag(showFlags, ShowFlags::PostProcessing))
			{
				return false;
			}
			return HasFlag(showFlags, flag);
		}
	};
}
