#pragma once

namespace zen
{
	class IViewportClient;
	class ResourceManager;
	class WorldContext;

	/**
	* エフェクトの検証用コンソールコマンド(effect.spawn / effect.clear。Docs/Design/EffectSystem.md §9 E1)。
	* EngineLoop が初期化時に対象を渡し(終了時は nullptr で外す)、毎フレーム Tick を呼ぶ(周回移動の更新)。
	*/
	void SetEffectConsoleTargets(WorldContext* worlds, ResourceManager* resources, IViewportClient* viewportClient);
	void TickEffectConsole(float deltaSeconds);
}
