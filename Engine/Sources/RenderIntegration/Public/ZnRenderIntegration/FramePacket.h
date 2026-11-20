#pragma once
#include <ZnRenderIntegration/RenderIntegrationApi.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/ViewportContext.h> // ViewportCaptureResult(結果の値)・ViewportContextRegistry(結果の配り先)
#include <ZnEngine/ViewportId.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderer/RenderCommandList.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderer/RenderMeshSystem.h> // PrepareRequest / PrepareResult(メッシュの準備の要求と結果)
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/RenderObjectId.h>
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
#include <vector>

// 描画フレーム 1 回ぶんの、ゲーム側 → 描画側の受け渡し(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5)。
//  - XxxFramePacket : 機能ごとの型(固定の struct。名前・範囲・種類を自分で宣言する)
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
		Scene, // RenderScene ごとに 1 つ(FrameSceneKey)
		Window, // ウィンドウごとに 1 つ(FrameWindowKey)
	};

	/**
	* XxxFramePacket の種類。**物の性質で決める**(渡し方の都合で決めない):
	*  - Input  : そのフレームの値そのもの。真実はゲーム側にあり、毎フレーム今の値を置く。描画側は次のフレームへ持ち越さない
	*             (持ち越すとしても、次の入力だけで正しい状態に戻れる)。1 フレーム届かなくても壊れない。
	*  - Change : 描画側が保持している状態(保持型シーン・GPU の資源)への変更。**ちょうど 1 回、置いた順に適用する**。
	*             適用したら FramePacketSet::MarkApplied で印を付ける。印の無いまま退役させるのは契約違反(状態がずれる)。
	*  - Request: 1 回だけの依頼(ピック・撮影)。結果は別の道で戻る。描けなかったフレームでは落ちてよい。
	* 見分け方: 「描画側が、その値から作った物をフレームをまたいで持ち続け、次の入力だけでは元に戻せないか」。はい = Change。
	* 入力が大きいことは Change にする理由にならない(重さは受け渡しの内側で減らす)。
	*/
	enum class FramePacketKind : uint8_t
	{
		Input,
		Change,
		Request,
	};

	/**
	* scene の識別(scene ごとの XxxFramePacket のキー)。値は RenderScene の世代(RenderScene::Epoch。プロセス内で一意・生成ごとに増える)。
	* アドレスではない = 公開した後に scene が破棄され、同じアドレスに別の scene が作られても、前の scene 宛ての物を取り違えない。
	* 描画側は、ViewFramePacket::sceneEpoch など手元の世代からそのまま作れる(scene のポインタを読まない)。0 = scene なし。
	*/
	struct FrameSceneKey final
	{
		uint64_t epoch{ 0 };
		/** scene の世代からキーを作る(null は 0 = scene なし)。**生きている scene** のポインタを渡すこと。 */
		[[nodiscard]] ZNRENDERINTEGRATION_API static FrameSceneKey Of(const RenderScene* scene) noexcept;
	};

	/**
	* ウィンドウの識別(ウィンドウごとの XxxFramePacket のキー)。値はウィンドウのオブジェクトのアドレス(描画側は比べるだけで、
	* 指す先を読まない)。結線層はウィンドウの型を知らないので、型の無いキーで受ける。
	* ウィンドウには世代つきの id が無いので、いまはアドレスのまま(ウィンドウを閉じて同じアドレスに開き直すと取り違えうる。
	* モデル A では公開から退役の間にウィンドウの生成・破棄が挟まらないので起きない。重ねる段で id を持たせる)。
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
	* FramePacketSet に置ける型の条件: 自分の名前(キーと診断)・範囲・種類を宣言していること。
	*   static constexpr const char8_t* kFramePacketName{ u8"GizmoFramePacket" };
	*   static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
	*   static constexpr FramePacketKind kKind{ FramePacketKind::Input };
	* 中央の一覧は無い(機能が自分の型を定義して置く)。同じ名前を別の型に付けてはいけない。
	*/
	template<class T>
	concept FramePacketType = requires
	{
		{ T::kFramePacketName } -> std::convertible_to<const char8_t*>;
		{ T::kScope } -> std::convertible_to<FramePacketScope>;
		{ T::kKind } -> std::convertible_to<FramePacketKind>;
	} && std::is_default_constructible_v<T> && std::is_destructible_v<T>;

	namespace frame_packet_detail
	{
		/** 置かれた XxxFramePacket 1 つの管理情報(本体は NodeOf<T> の後ろに続く)。 */
		struct Node
		{
			Node* nextOfType{ nullptr };     // 同じ型の次(登録順)
			Node* nextCreated{ nullptr };    // 作った順の逆(破棄用)
			void (*destroy)(Node*){ nullptr };
			uint64_t scopeKey{ 0 };          // Frame = 0 / View = ViewportId / Scene = FrameSceneKey(世代)/ Window = FrameWindowKey
			const char8_t* name{ nullptr };  // 型の名前(診断用)
			FramePacketKind kind{ FramePacketKind::Input };
			bool alive{ false };             // 本体のデストラクタをまだ呼んでいない
			bool registered{ false };        // FramePacketSet に登録済み(Cancel した物は false のまま)
			mutable bool applied{ false };   // Change だけ: 適用済みの印(FramePacketSet::MarkApplied)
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
	* 種類が Change の物は、適用した側が MarkApplied で印を付ける。印の無い Change を残したまま退役させない。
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
		[[nodiscard]] FramePacketWriter<T> Create(const FrameSceneKey scene) { return CreateWithKey<T>(scene.epoch); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Window)
		[[nodiscard]] FramePacketWriter<T> Create(const FrameWindowKey window) { return CreateWithKey<T>(window.value); }

		// ---- 引く(登録済みの物だけ。無ければ null = その入力はこのフレームに無い)----
		template<FramePacketType T> requires (T::kScope == FramePacketScope::Frame)
		[[nodiscard]] const T* Find() const noexcept { return FindWithKey<T>(0); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::View)
		[[nodiscard]] const T* Find(const ViewportId viewport) const noexcept { return FindWithKey<T>(static_cast<uint64_t>(viewport)); }

		template<FramePacketType T> requires (T::kScope == FramePacketScope::Scene)
		[[nodiscard]] const T* Find(const FrameSceneKey scene) const noexcept { return FindWithKey<T>(scene.epoch); }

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

		/**
		* 変更(種類が Change の XxxFramePacket)を適用し終えた印を付ける。適用した側が呼ぶ(宛先が破棄済みで捨てた場合も
		* 「処理した」として呼ぶ)。packet はこの入れ物から Find / All で引いた物であること。
		*/
		template<FramePacketType T> requires (T::kKind == FramePacketKind::Change)
		void MarkApplied(const T& packet) const
		{
			for (const frame_packet_detail::Node* node{ FirstNode(KeyOf<T>()) }; node != nullptr; node = node->nextOfType)
			{
				if (&static_cast<const frame_packet_detail::NodeOf<T>*>(node)->packet == &packet)
				{
					node->applied = true;
					return;
				}
			}
			ZEN_ASSERT_MSG(false, u8"FramePacketSet::MarkApplied: この入れ物に登録されていない XxxFramePacket を渡した");
		}

		/** 登録済みの Change のうち、まだ適用の印が無い物の数(0 でなければ、このまま退役させると状態がずれる)。 */
		[[nodiscard]] uint32_t UnappliedChangeCount() const noexcept;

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

		template<FramePacketType T>
		[[nodiscard]] FramePacketWriter<T> CreateWithKey(const uint64_t scopeKey)
		{
			using NodeType = frame_packet_detail::NodeOf<T>;
			NodeType* const node{ new (Allocate(sizeof(NodeType), alignof(NodeType))) NodeType{} };
			node->scopeKey = scopeKey;
			node->name = T::kFramePacketName;
			node->kind = T::kKind;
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
	*                適用の印が無い Change が残っていたら契約違反(止める)。
	*  - Discard   : 公開したフレームを**描かずに捨てる**(終了時など)。Change が未適用でも止めない(描画側の状態ごと捨てる時だけ使う)。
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
		void Discard();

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
	// 機能ごとの XxxFramePacket。値だけを持つ: 描画はこれと描画側の状態(ViewState / パイプライン / RenderScene)
	// だけを読み、ゲーム側のオブジェクト(ViewportContext 等)を読まない・書かない。種類(kKind)は FramePacketKind の説明を参照。
	// ============================================================================================

	/**
	* view 1 つの視点と出力(viewport ごと)。scene は描画側の所有物への参照で、生存は描画側が sceneEpoch で確かめる
	* (破棄済みなら空シーンとして描く)。これが無い viewport は、そのフレームは描かない。
	*/
	struct ViewFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"ViewFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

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
	* view のポストプロセスの基底(viewport ごと。Override 付きの Params。例: プレビューの固定露出)。**入力**:
	* 真実は view の持ち主の値(ViewportContext::PostProcessBase)で、基底を持つ view には毎フレームその写しを置く。
	* 無い = その view に基底は無い。描画側はこの値から何も持ち越さない(ポストプロセスの解決は毎フレームやり直す)。
	* ViewFramePacket の欄にしない理由: PostProcessSnapshot は作った時点で全 slot の値を確保する(ヒープ)。欄にすると、基底を持たない
	* view(ほとんどの view)でも毎フレーム確保と破棄が走る。別の型にして「無い = 基底なし」を置かないことで表す。
	*/
	struct PostProcessFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"PostProcessFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

		PostProcessSnapshot base{};
	};

	/** GPU ピックの要求(viewport ごと。座標は出力解像度のピクセル)。ある = 要求あり。 */
	struct PickRequestFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"PickRequestFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };
		static constexpr FramePacketKind kKind{ FramePacketKind::Request };

		uint32_t x{ 0 };
		uint32_t y{ 0 };
	};

	/** view の絵の読み戻しの要求(viewport ごと。サムネイル・viewport の撮影)。ある = 要求あり。 */
	struct CaptureRequestFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"CaptureRequestFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::View };
		static constexpr FramePacketKind kKind{ FramePacketKind::Request };
	};

	/** シーンのデバッグ線(scene ごと。同期点で公開された線分の写し。配列は FramePacketSet が持つ)。 */
	struct DebugLinesFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"DebugLinesFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

		Span<const DebugLineSegment> lines{};
	};

	/**
	* ギズモの見た目(フレームに 1 つ。TransformGizmo::PublishDrawState の公開値の写し)。
	* フレームに 1 つなのは、ギズモが「エディタの選択」に 1 つだからで、view や scene の物ではない(分割したどのペインにも同じ物が出る)。
	* どの view に描くかは view の側が決める(パイプラインの desc.showGizmo。プレビュー窓とサムネイルは持たない)。
	*/
	struct GizmoFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"GizmoFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

		GizmoDrawState state{};
	};

	/**
	* 保持型の物への変更のコマンド列(フレームに 1 つ。全 scene で 1 本。§7-7 の最終形)。**変更**: 描画の前に、積んだ順に、
	* ちょうど 1 回適用する(ApplyRenderCommands)。同期点の締めで、ゲーム側が積んだ列(RenderSystem::PendingCommands)を
	* ここへ移す(PublishRenderCommands)。ゲーム側は、移した後すぐ次の列へ積み始めてよい。
	* 適用は列の中身を消費するので、列は mutable(公開後に書き換わるのは、この「適用して空にする」1 回だけ)。
	*/
	struct RenderCommandsFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"RenderCommandsFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Frame };
		static constexpr FramePacketKind kKind{ FramePacketKind::Change };

		mutable RenderCommandList commands{};
	};

	/** 積まれたコマンドの列を取り出して、フレームパケットへ載せる(同期点の締め。ゲームスレッド。積まれた物が無ければ何も置かない)。 */
	ZNRENDERINTEGRATION_API void PublishRenderCommands(RenderSystem& system, FramePacketSet& packets);
	/**
	* 公開されたフレームパケットのコマンド列を、積んだ順に適用して、適用の印を付ける(描画側の仕事。今は公開の直後に同じスレッドで呼ぶ。
	* 重ねる段では描画の連鎖の先頭)。**資産の退役・スキニングの入力より前**に呼ぶ。
	* 戻り値 = 適用した件数(列が無ければ 0)。
	*/
	ZNRENDERINTEGRATION_API size_t ApplyRenderCommands(RenderSystem& system, const FramePacketSet& published);

	/**
	* スキニングの毎フレームの入力(scene ごと。結線層が同期点で求めたパレット・境界・LOD。§7-5 の段 4)。**入力**:
	* どの値も今フレームの値そのもので、前のフレームとの差ではない(LOD の切り替え・ポーズが止まった時の戻しは、
	* ApplySkinFrame が描画側の今の状態と比べて行う)。描画の前に ApplySkinFrame で書く。保持型シーンへの変更
	* (コマンド列 = RenderCommandsFramePacket)の**後**に適用する(新しく足されたスキンメッシュを先に作る)。
	*/
	struct SkinFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"SkinFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };
		static constexpr FramePacketKind kKind{ FramePacketKind::Input };

		RenderScene* scene{ nullptr }; // 宛先(描画側の所有物。適用の前に生存と世代を確かめる)
		SkinFrameUpdate update{};
	};

	/**
	* メッシュの GPU への準備の要求(scene ごと = 結線層の bridge ごと。§7-6 の段 2)。**変更**: 描画側の準備の待ち行列へ
	* ちょうど 1 回渡す(ApplyMeshPrepare → FramePacketSet::MarkApplied)。要求が指す CPU のデータは、結果が返るまで
	* ゲーム側の準備待ちの表が生かす(パケットはピンを持たない)。
	*/
	struct MeshPrepareFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"MeshPrepareFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };
		static constexpr FramePacketKind kKind{ FramePacketKind::Change };

		std::vector<RenderMeshSystem::PrepareRequest> requests{};
		std::vector<RenderMeshSystem::SkinnedPrepareRequest> skinnedRequests{};
	};

	/** 準備の要求を描画側の待ち行列へ渡す(描画側の仕事。今は公開の直後に同じスレッドで呼ぶ)。実際に作るのは次の描画フレームの頭。 */
	ZNRENDERINTEGRATION_API void ApplyMeshPrepare(RenderSystem& system, const MeshPrepareFramePacket& prepare);

	/**
	* 静的メッシュの GPU 実体の退役(scene ごと = 結線層の bridge ごと。§7-6 の段 2)。**変更**: その世代の資産がゲーム側で消えた。
	* 宛先は scene ではなく、全 scene が共有する資産の表(RenderMeshSystem)。**コマンド列(RenderCommandsFramePacket)の後**に適用する:
	* その世代を使っていた描画物の差し替え / 取り外しは、同じフレームか、それより前のフレームのコマンド列に載っている
	* (結線層は、差し替えを積むまで資産をピンで生かす)。複数の scene が同じキーを送ってもよい(2 回目以降は何もしない)。
	*/
	struct MeshRetireFramePacket final
	{
		static constexpr const char8_t* kFramePacketName{ u8"MeshRetireFramePacket" };
		static constexpr FramePacketScope kScope{ FramePacketScope::Scene };
		static constexpr FramePacketKind kKind{ FramePacketKind::Change };

		std::vector<RenderAssetKey> keys{};
		std::vector<RenderAssetKey> skinnedKeys{}; // スキンメッシュ
	};

	/** 退役を資産の表へ適用する(描画側の仕事。全 scene の更新を適用した後に呼ぶ)。 */
	ZNRENDERINTEGRATION_API void ApplyMeshRetire(RenderSystem& system, const MeshRetireFramePacket& retire);

	// ============================================================================================
	// 描画側 → ゲーム側の結果(要求への返事)。フレームパケットの逆向き。
	//  - 描画側は、GPU の完了した読み戻しを自分の中に回収しておく(ピック = RenderSystem、撮影 = UiRenderer)。
	//  - フレーム駆動側が、**描画の走っていない 1 点**で回収済みの分を FrameResults に集め(CollectPickResults など)、
	//    DeliverFrameResults で宛先の ViewportContext へ配る。結果が描画側からゲーム側へ越えるのはここだけ。
	//  - 要求した側は ViewportContext::TryTakePickResult / TryTakeCapture で受け取る(要求も ViewportContext に置く)。
	// ============================================================================================
	struct FrameResults final
	{
		struct Pick final
		{
			ViewportId viewport{};
			uint32_t pickingId{ 0 }; // 0 = 何もない場所
		};
		struct Capture final
		{
			ViewportId viewport{};
			ViewportCaptureResult result{};
		};
		std::vector<Pick> picks{};
		std::vector<Capture> captures{};
		/** メッシュの GPU への準備の結果(§7-6)。宛先は viewport ではなく、頼んだ結線層(RenderSceneBinder::OnMeshPreparationResults)。 */
		std::vector<RenderMeshSystem::PrepareResult> preparedMeshes{};

		[[nodiscard]] bool IsEmpty() const noexcept { return picks.empty() && captures.empty() && preparedMeshes.empty(); }
		void Clear() noexcept
		{
			picks.clear();
			captures.clear();
			preparedMeshes.clear();
		}
	};

	/** 描画側(RenderMeshSystem)で終わったメッシュの準備の結果を results へ移す。描画が走っていない時に、フレーム駆動側が呼ぶ。 */
	ZNRENDERINTEGRATION_API void CollectMeshPreparationResults(RenderSystem& system, FrameResults& results);

	/** 描画側(RenderSystem)が回収したピックの結果を results へ移す。描画が走っていない時に、フレーム駆動側が呼ぶ。 */
	ZNRENDERINTEGRATION_API void CollectPickResults(RenderSystem& system, FrameResults& results);

	/**
	* 集めた結果を宛先の ViewportContext へ配り、results を空にする。宛先の viewport がもう無い結果は捨てる
	* (閉じた viewport 宛て。ViewportId は世代つきなので、同じ枠を使い回した別の viewport へは届かない)。戻り値 = 配った数。
	* 配るのは viewport 宛ての物(ピック・撮影)。メッシュの準備の結果は、呼び手が先に結線層へ配る(results.preparedMeshes)。
	*/
	ZNRENDERINTEGRATION_API uint32_t DeliverFrameResults(FrameResults& results, ViewportContextRegistry& viewports);
}
