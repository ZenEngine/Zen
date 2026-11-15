#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <new>
#include <type_traits>
#include <utility>

// 描画フレーム 1 回ぶんの、ゲーム側 → 描画側の受け渡し(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5)。
//  - XxxFramePacket : 機能ごとの入力の型(固定の struct。名前と範囲を自分で宣言する)
//  - FramePacketSet : 1 フレームぶんの XxxFramePacket の入れ物(型で作る・型で引く)
//  - FrameHandoff   : FramePacketSet の持ち主と位相(組み立て → 公開 → 退役)
namespace zen
{
	class FramePacketSet;
	class RenderScene;
	class RenderSystem;

	/** XxxFramePacket の範囲(1 フレームにいくつ・何をキーに置くか)。 */
	enum class FramePacketScope : uint8_t
	{
		Frame, // フレームに 1 つ
		View,  // viewport ごとに 1 つ
		Scene, // RenderScene ごとに 1 つ
		Window, // ウィンドウごとに 1 つ(FrameWindowKey)
	};

	/**
	* ウィンドウの識別(ウィンドウごとの XxxFramePacket のキー)。値はウィンドウのオブジェクトのアドレス(描画側は比べるだけで、
	* 指す先を読まない)。結線層はウィンドウの型を知らないので、型の無いキーで受ける。
	*/
	struct FrameWindowKey final
	{
		uint64_t value{ 0 };
		[[nodiscard]] static FrameWindowKey Of(const void* const window) noexcept
		{
			return FrameWindowKey{ static_cast<uint64_t>(reinterpret_cast<uintptr_t>(window)) };
		}
	};

	/**
	* FramePacketSet に置ける型の条件: 自分の名前(キーと診断)と範囲を宣言していること。
	*   static constexpr const char8_t* kFramePacketName{ u8"GizmoFramePacket" };
	*   static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
	* 中央の一覧は無い(機能が自分の型を定義して置く)。同じ名前を別の型に付けてはいけない。
	*/
	template<class T>
	concept FramePacketType = requires
	{
		{ T::kFramePacketName } -> std::convertible_to<const char8_t*>;
		{ T::kScope } -> std::convertible_to<FramePacketScope>;
	} && std::is_default_constructible_v<T> && std::is_destructible_v<T>;

	namespace frame_packet_detail
	{
		/** 置かれた XxxFramePacket 1 つの管理情報(本体は NodeOf<T> の後ろに続く)。 */
		struct Node
		{
			Node* nextOfType{ nullptr };     // 同じ型の次(登録順)
			Node* nextCreated{ nullptr };    // 作った順の逆(破棄用)
			void (*destroy)(Node*){ nullptr };
			uint64_t scopeKey{ 0 };          // Frame = 0 / View = ViewportId / Scene = RenderScene のアドレス / Window = FrameWindowKey
			bool alive{ false };             // 本体のデストラクタをまだ呼んでいない
		};

		template<class T>
		struct NodeOf final : Node
		{
			T packet{};
		};

		[[nodiscard]] constexpr uint64_t HashName(const char8_t* name) noexcept
		{
			uint64_t hash{ 14695981039346656037ull };
			for (const char8_t* p{ name }; *p != u8'\0'; ++p)
			{
				hash = (hash ^ static_cast<uint8_t>(*p)) * 1099511628211ull;
			}
			return hash;
		}
	}

	/**
	* 作っている間だけ XxxFramePacket へ書けるハンドル(FramePacketSet::Create が返す)。
	* Register を呼ぶかスコープを抜けると FramePacketSet に登録され、以後このハンドルからは触れない(中身は変更不可になる)。
	* Cancel は登録せずにその場で壊す。
	*/
	template<FramePacketType T>
	class FramePacketWriter final
	{
	public:
		FramePacketWriter(FramePacketSet& set, frame_packet_detail::NodeOf<T>& node) noexcept
			: _set{ &set }
			, _node{ &node }
		{
		}
		FramePacketWriter(FramePacketWriter&& other) noexcept
			: _set{ other._set }
			, _node{ std::exchange(other._node, nullptr) }
		{
		}
		FramePacketWriter(const FramePacketWriter&) = delete;
		FramePacketWriter& operator=(const FramePacketWriter&) = delete;
		FramePacketWriter& operator=(FramePacketWriter&&) = delete;
		~FramePacketWriter() { Register(); }

		[[nodiscard]] explicit operator bool() const noexcept { return _node != nullptr; }
		[[nodiscard]] T* operator->() const
		{
			ZEN_ASSERT_MSG(_node != nullptr, u8"FramePacketWriter: 登録した後の XxxFramePacket へ書こうとした");
			return &_node->packet;
		}
		[[nodiscard]] T& operator*() const { return *operator->(); }

		void Register();
		void Cancel();

	private:
		FramePacketSet* _set;
		frame_packet_detail::NodeOf<T>* _node;
	};

	/** FramePacketSet::All<T>() が返す、登録順の読み取り専用の列。 */
	template<FramePacketType T>
	class FramePacketRange final
	{
	public:
		class Iterator final
		{
		public:
			explicit Iterator(const frame_packet_detail::Node* node) noexcept : _node{ node } {}
			[[nodiscard]] const T& operator*() const noexcept { return static_cast<const frame_packet_detail::NodeOf<T>*>(_node)->packet; }
			Iterator& operator++() noexcept { _node = _node->nextOfType; return *this; }
			[[nodiscard]] bool operator!=(const Iterator& other) const noexcept { return _node != other._node; }

		private:
			const frame_packet_detail::Node* _node;
		};

		explicit FramePacketRange(const frame_packet_detail::Node* first) noexcept : _first{ first } {}
		[[nodiscard]] Iterator begin() const noexcept { return Iterator{ _first }; }
		[[nodiscard]] Iterator end() const noexcept { return Iterator{ nullptr }; }
		[[nodiscard]] bool empty() const noexcept { return _first == nullptr; }

	private:
		const frame_packet_detail::Node* _first;
	};

	/**
	* **1 フレームぶんの XxxFramePacket の入れ物**。同期点の後(描画発行の直前)にゲーム側が Create で置き、
	* 公開の後は描画側が Find / All で読むだけ。描画フレームの完了(FrameHandoff::Retire)で中身を壊す(デストラクタを呼ぶ)。
	* 規則: 置けるのは組み立て中だけ。登録した XxxFramePacket は変更しない。同じ型は範囲のキーごとに 1 つ。
	*/
	class ZNRENDERINTEGRATION_API FramePacketSet final
	{
	public:
		FramePacketSet();
		~FramePacketSet();
		FramePacketSet(const FramePacketSet&) = delete;
		FramePacketSet& operator=(const FramePacketSet&) = delete;

		// ---- 識別と時刻(FrameHandoff::BeginBuild が入れる)----
		uint64_t packetId{ 0 };     // 公開の連番(1 始まり。0 = 無効)
		uint64_t simFrame{ 0 };     // 組み立てたときの sim のフレーム番号
		double timeSeconds{ 0.0 };
		float deltaSeconds{ 0.0f };

		// ---- 作る(組み立て中だけ)。範囲に合わない引数はコンパイルできない ----
		template<FramePacketType T> requires (T::kScope == FramePacketScope::Frame)
		[[nodiscard]] FramePacketWriter<T> Create() { return CreateWithKey<T>(0); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::View)
		[[nodiscard]] FramePacketWriter<T> Create(const ViewportId viewport) { return CreateWithKey<T>(static_cast<uint64_t>(viewport)); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Scene)
		[[nodiscard]] FramePacketWriter<T> Create(const RenderScene* const scene) { return CreateWithKey<T>(SceneKey(scene)); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Window)
		[[nodiscard]] FramePacketWriter<T> Create(const FrameWindowKey window) { return CreateWithKey<T>(window.value); }

		// ---- 引く(登録済みの物だけ。無ければ null = その入力はこのフレームに無い)----
		template<FramePacketType T> requires (T::kScope == FramePacketScope::Frame)
		[[nodiscard]] const T* Find() const noexcept { return FindWithKey<T>(0); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::View)
		[[nodiscard]] const T* Find(const ViewportId viewport) const noexcept { return FindWithKey<T>(static_cast<uint64_t>(viewport)); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Scene)
		[[nodiscard]] const T* Find(const RenderScene* const scene) const noexcept { return FindWithKey<T>(SceneKey(scene)); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Window)
		[[nodiscard]] const T* Find(const FrameWindowKey window) const noexcept { return FindWithKey<T>(window.value); }

		/** その型の登録済みの物を登録順に全部(view ごと・scene ごとの型を回すとき)。 */
		template<FramePacketType T>
		[[nodiscard]] FramePacketRange<T> All() const noexcept { return FramePacketRange<T>{ FirstNode(KeyOf<T>()) }; }

		/** 組み立て中に、未初期化の T 配列を取る(寿命 = 退役まで。XxxFramePacket が指す大きい配列の置き場)。 */
		template<class T>
		[[nodiscard]] Span<T> AllocateArray(const size_t count)
		{
			static_assert(std::is_trivially_destructible_v<T>, "FramePacketSet の配列は trivially destructible のみ(要素のデストラクタは呼ばない)");
			if (count == 0)
			{
				return {};
			}
			return Span<T>{ static_cast<T*>(Allocate(sizeof(T) * count, alignof(T))), count };
		}

		/** いま置かれている XxxFramePacket の数と、アロケータから取ったバイト数(統計用)。 */
		[[nodiscard]] uint32_t PacketCount() const noexcept { return _packetCount; }
		[[nodiscard]] size_t AllocatedBytes() const noexcept { return _allocatedBytes; }

	private:
		friend class FrameHandoff;
		template<FramePacketType T> friend class FramePacketWriter;

		struct TypeList final
		{
			uint64_t typeKey{ 0 };
			frame_packet_detail::Node* first{ nullptr };
			frame_packet_detail::Node* last{ nullptr };
		};
		static constexpr uint32_t kMaxTypes{ 64 };

		template<FramePacketType T>
		[[nodiscard]] static constexpr uint64_t KeyOf() noexcept { return frame_packet_detail::HashName(T::kFramePacketName); }
		[[nodiscard]] static uint64_t SceneKey(const RenderScene* const scene) noexcept { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(scene)); }

		template<FramePacketType T>
		[[nodiscard]] FramePacketWriter<T> CreateWithKey(const uint64_t scopeKey)
		{
			using NodeType = frame_packet_detail::NodeOf<T>;
			NodeType* const node{ new (Allocate(sizeof(NodeType), alignof(NodeType))) NodeType{} };
			node->scopeKey = scopeKey;
			node->destroy = [](frame_packet_detail::Node* const base) { static_cast<NodeType*>(base)->packet.~T(); };
			TrackCreated(*node);
			return FramePacketWriter<T>{ *this, *node };
		}

		template<FramePacketType T>
		[[nodiscard]] const T* FindWithKey(const uint64_t scopeKey) const noexcept
		{
			const frame_packet_detail::Node* const node{ FindNode(KeyOf<T>(), scopeKey) };
			return node != nullptr ? &static_cast<const frame_packet_detail::NodeOf<T>*>(node)->packet : nullptr;
		}

		[[nodiscard]] void* Allocate(size_t bytes, size_t alignment);
		void TrackCreated(frame_packet_detail::Node& node);
		void RegisterNode(uint64_t typeKey, const char8_t* name, frame_packet_detail::Node& node);
		void CancelNode(frame_packet_detail::Node& node);
		[[nodiscard]] const frame_packet_detail::Node* FindNode(uint64_t typeKey, uint64_t scopeKey) const noexcept;
		[[nodiscard]] const frame_packet_detail::Node* FirstNode(uint64_t typeKey) const noexcept;
		/** 置かれた物を作った順の逆に壊し、空に戻す(退役時 / 破棄時)。 */
		void DestroyAll() noexcept;

		std::pmr::monotonic_buffer_resource _memory;
		TypeList _types[kMaxTypes]{};
		uint32_t _typeCount{ 0 };
		frame_packet_detail::Node* _created{ nullptr };
		uint32_t _packetCount{ 0 };
		size_t _allocatedBytes{ 0 };
		bool _writable{ false }; // 組み立て中だけ true(FrameHandoff が切り替える)
	};

	template<FramePacketType T>
	void FramePacketWriter<T>::Register()
	{
		if (_node != nullptr)
		{
			_set->RegisterNode(FramePacketSet::KeyOf<T>(), T::kFramePacketName, *_node);
			_node = nullptr;
		}
	}

	template<FramePacketType T>
	void FramePacketWriter<T>::Cancel()
	{
		if (_node != nullptr)
		{
			_set->CancelNode(*_node);
			_node = nullptr;
		}
	}

	/**
	* FramePacketSet の持ち主と位相。フレーム駆動側(EngineLoop)が 1 つ持つ。
	* 重ね方はモデル A(§7-5): 同時に生きるフレームは 1 つ。前のフレームが退役するまで次を組み立てない。
	*  - BeginBuild: 組み立て中の FramePacketSet を返す。公開中のまま呼んだら契約違反。
	*  - Publish   : 書き込みを閉じる。以後は Published() で読むだけ。
	*  - Retire    : 描画フレームが完了した(全窓の Execute と EndRenderFrame の後)。中身を壊し、LastCompletedPacketId が進む。
	*/
	class ZNRENDERINTEGRATION_API FrameHandoff final
	{
	public:
		FrameHandoff();
		~FrameHandoff();
		FrameHandoff(const FrameHandoff&) = delete;
		FrameHandoff& operator=(const FrameHandoff&) = delete;

		[[nodiscard]] FramePacketSet& BeginBuild(uint64_t simFrame, double timeSeconds, float deltaSeconds);
		void Publish();
		/** 公開済みの FramePacketSet(組み立て中・退役後は null)。 */
		[[nodiscard]] const FramePacketSet* Published() const noexcept;
		void Retire();

		/** 最後に退役したフレームの連番(0 = まだ無い)。「フレーム X を描画が使い終えたか」の判定に使う。 */
		[[nodiscard]] uint64_t LastCompletedPacketId() const noexcept { return _lastCompletedPacketId; }

	private:
		enum class Phase : uint8_t
		{
			Idle,      // 中身なし(初期 / 退役後)
			Building,  // BeginBuild 〜 Publish
			Published, // Publish 〜 Retire
		};

		FramePacketSet _set{};
		Phase _phase{ Phase::Idle };
		uint64_t _nextPacketId{ 1 };
		uint64_t _lastCompletedPacketId{ 0 };
	};

	// ============================================================================================
	// 機能ごとの入力(XxxFramePacket)。値だけを持つ: 描画はこれと描画側の状態(ViewState / パイプライン / RenderScene)
	// だけを読み、ゲーム側のオブジェクト(ViewportContext 等)を読まない・書かない。
	// ============================================================================================

	/**
	* view 1 つの視点と出力(viewport ごと)。scene は描画側の所有物への参照で、生存は描画側が sceneEpoch で確かめる
	* (破棄済みなら空シーンとして描く)。これが無い viewport は、そのフレームは描かない。
	*/
	struct ViewFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"ViewFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };

		ViewportId viewport{};          // ViewState とパイプラインのキー
		uint32_t outputWidth{ 0 };      // 出力(合成先の矩形)の寸法。内部解像度は描画側がここから決める
		uint32_t outputHeight{ 0 };
		bool hasCamera{ false };        // false = 寸法だけの view(カメラ未設定)
		CameraState camera{};
		RenderScene* scene{ nullptr };
		uint64_t sceneEpoch{ 0 };       // scene の世代(RenderScene::Epoch。0 = scene なし)
		uint64_t frameCount{ 0 };       // 描画フレーム番号(履歴のパリティ・ノイズの index)
		double timeSeconds{ 0.0 };
		RenderViewSettings settings{};
		/**
		* テンポラル履歴の世代(ViewportContext::InvalidateTemporalHistory で進む)。描画側が持つ前フレームの視点行列
		* (ViewState::viewMatrices)は、この値が前回と違えば無効として扱う。
		*/
		uint32_t historyEpoch{ 0 };
	};

	/**
	* view のポストプロセスの基底の差し替え(viewport ごと。Override 付きの Params。例: プレビューの固定露出)。
	* **変えたフレームだけ**置く(ある = 差し替え)。描画側が ViewState::postProcessBase へ写して保持する。
	*/
	struct PostProcessFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"PostProcessFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };

		PostProcessSnapshot base{};
	};

	/** GPU ピックの要求(viewport ごと。座標は出力解像度のピクセル)。ある = 要求あり。 */
	struct PickRequestFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"PickRequestFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };

		uint32_t x{ 0 };
		uint32_t y{ 0 };
	};

	/** view の絵の読み戻しの要求(viewport ごと。サムネイル・viewport の撮影)。ある = 要求あり。 */
	struct CaptureRequestFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"CaptureRequestFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };
	};

	/** シーンのデバッグ線(scene ごと。同期点で公開された線分の写し。配列は FramePacketSet が持つ)。 */
	struct DebugLinesFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"DebugLinesFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };

		Span<const DebugLineSegment> lines{};
	};

	/** ギズモの見た目(フレームに 1 つ。TransformGizmo::PublishDrawState の公開値の写し)。 */
	struct GizmoFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"GizmoFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Frame };

		GizmoDrawState state{};
	};

	/** 保持型シーンへの変更(scene ごと。結線層が同期点で積んだ所有 packet。§7-4)。描画の前に適用する。 */
	struct SceneUpdateFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"SceneUpdateFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };

		RenderScene* scene{ nullptr }; // 宛先(描画側の所有物。適用の前に生存と世代を確かめる)
		RenderSceneUpdate update{};
	};

	/**
	* スキニングの毎フレームの入力(scene ごと。結線層が同期点で求めたパレット・境界・LOD。§7-5 の段 4)。描画の前に
	* ApplySkinFrame で書く。保持型シーンへの変更(SceneUpdateFramePacket)の**後**に適用する(新しく足されたスキンメッシュを先に作る)。
	*/
	struct SkinFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"SkinFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };

		RenderScene* scene{ nullptr }; // 宛先(描画側の所有物。適用の前に生存と世代を確かめる)
		SkinFrameUpdate update{};
	};

	/**
	* scene の変更 1 件を保持型シーンへ適用する(描画側の仕事。今は公開の直後に同じスレッドで呼ぶ。重ねる段では
	* 描画の連鎖の先頭)。宛先の scene が破棄済み / 世代違いなら rejected を返す(破棄済みの scene には触らない)。
	*/
	[[nodiscard]] ZNRENDERINTEGRATION_API RenderSceneUpdateResult ApplyFrameSceneUpdate(
		const RenderSystem& system, const SceneUpdateFramePacket& sceneUpdate);
}
