#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Misc/StringId.h>
#include <vector>

namespace zen
{
	class TypeInfo;

	/** コンポーネント型 1 件ぶんのアイコン登録(icon = アイコン名、tint = 系統色)。 */
	struct EditorIconRegistration final
	{
		const TypeInfo* type{ nullptr }; // 対象 component 型(派生も含めてマッチ = TypeInfo::IsChildOf)
		StringId icon{};                 // Engine/Assets/Icons/Editor/<名前>.png(拡張子なし・大文字小文字非依存)
		LinearColor tint{ 1.0f, 1.0f, 1.0f, 1.0f };
	};

	/**
	* エディタ開発アイコンの登録面(**グローバルサービス**。WorldDebugVisualizer と同格・同居)。
	* 「メッシュを持たないコンポーネント型 → ビルボードアイコン」の宣言的な対応表で、
	* 描画そのもの(アトラス/PSO)は Renderer の EditorIconFeature、結線(component → アイコン
	* インスタンス+ピッキング ID)は RenderSceneBinder が担う。ここはデータだけを持つ。
	*
	* アイコンの実体は Engine/Assets/Icons/Editor/*.png(白絵+透明背景・64x64。アルファ=カバレッジ)。
	* EditorIconFeature が起動時にディレクトリを走査してアトラス化し、名前(ファイル名)で引く。
	* 未登録名はプレースホルダ表示+警告ログ(気づける形で運転は続ける)。
	*
	* - 登録: 起動時に <see cref="RegisterEngineEditorIcons"/>(明示登録。static 登録は不採用)。
	*   プラグイン/上位モジュールは Register で自型のアイコンを足せる(1 件追加 = PNG 1 枚+登録 1 行)。
	* - 表示トグル: per-view の RenderViewSettings.showEditorIcons(viz.Mode とは独立)。
	*/
	class ZNENGINE_API EditorIconRegistry final
	{
	public:
		[[nodiscard]] static EditorIconRegistry& Get() noexcept;

		EditorIconRegistry(const EditorIconRegistry&) = delete;
		EditorIconRegistry& operator=(const EditorIconRegistry&) = delete;

		/** 登録(同一型の再登録は上書き = 冪等)。icon はアイコン PNG のファイル名(拡張子なし)。 */
		void Register(const TypeInfo& type, StringId icon, const LinearColor& tint);

		/**
		* component 型に対応する登録を引く(完全一致優先 → IsChildOf マッチ)。無ければ null。
		* 返値は登録テーブル所有(Register で無効化され得るので保持しない)。
		*/
		[[nodiscard]] const EditorIconRegistration* Find(const TypeInfo& type) const;

		[[nodiscard]] size_t Count() const noexcept { return _registrations.size(); }

	private:
		EditorIconRegistry() = default;

		std::vector<EditorIconRegistration> _registrations{};
	};

	/**
	* エンジン標準のアイコン登録(ライト/プローブ/デカール/カメラ/スカイ)。起動時に 1 回
	* (RegisterEngineVisualizers と同じ場所)。
	*/
	ZNENGINE_API void RegisterEngineEditorIcons();
}
