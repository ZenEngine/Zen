#include "ZenEdGlobals.h"
#include "MainFrame.h"
#include <ContentsBrowser/Views/UiContentBrowser.h>
#include <QApplication>

namespace zen
{
	namespace ed
	{
		int EditorInit()
		{
			int argc = 0;
			char** argv = nullptr;

			QApplication app(argc, argv);
			MainFrame mainFrame{};
			UiContentBrowser* cb = new UiContentBrowser(nullptr);
			mainFrame.CreateDefaultMainFrame(cb);
			return app.exec();
		}
	}
}