#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEngine/Subsystems/SubsystemCollection.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	class EditorEngine;
	class EditorSubsystem;

	// コレクション/依存ビルダーの実装は共通テンプレ(SubsystemCollection.h)。ここはエディタ版の別名のみ。
	using EditorSubsystemDependencyBuilder = TSubsystemDependencyBuilder<EditorSubsystem>;
	using EditorSubsystemCollection = TSubsystemCollection<EditorEngine, EditorSubsystem>;

	/**
	* エディタ常駐サービスの基底。派生は ZEN_REFLECT_BODY を持ち(型キー登録に使う)、
	* EditorEngine::RegisterSubsystem<T>() で登録される。初期化順は DeclareDependencies の宣言から
	* コレクションが解決する(Initialize 時に依存先が初期化済みであることを保証)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		explicit EditorSubsystem(EditorEngine& editor) noexcept;
		virtual ~EditorSubsystem();

		EditorSubsystem(const EditorSubsystem&) = delete;
		EditorSubsystem& operator=(const EditorSubsystem&) = delete;
		EditorSubsystem(EditorSubsystem&&) noexcept = delete;
		EditorSubsystem& operator=(EditorSubsystem&&) noexcept = delete;

		virtual void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const;
		virtual void Initialize(EditorSubsystemCollection& collection);
		virtual void Deinitialize();

	protected:
		[[nodiscard]] EditorEngine& GetEditor() noexcept { return _editor; }
		[[nodiscard]] const EditorEngine& GetEditor() const noexcept { return _editor; }

	private:
		EditorEngine& _editor;
	};
}
