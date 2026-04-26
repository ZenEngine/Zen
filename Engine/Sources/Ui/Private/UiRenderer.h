#pragma once

namespace zen
{
	class CommandList;

	class UiWindow;

	class UiRenderer
	{
	public:
		void CreateViewport(UiWindow& window);
		void DrawWindows();

	private:
		void PresentWindow(CommandList& commandList);
	};
}