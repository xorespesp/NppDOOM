#include "utils.hh"
#include "plugin.hh"

BOOL APIENTRY DllMain(
	HINSTANCE hInstDLL, 
	DWORD fdwReason, 
	LPVOID /*lpvReserved*/)
{
	try {
		switch (fdwReason) {
		case DLL_PROCESS_ATTACH:
			plugin::instance().onPluginModuleAttach(hInstDLL);
			break;
		case DLL_PROCESS_DETACH:
			plugin::instance().onPluginModuleDetach();
			break;
		case DLL_THREAD_ATTACH:
			break;
		case DLL_THREAD_DETACH:
			break;
		}
	}
	catch (...) {
		return FALSE;
	}

	return TRUE;
}


//
// those functions which are called by Notepad++ plugin manager
//

extern "C" __declspec(dllexport) void setInfo(NppData nppData) {
	kExceptionGuard.invoke("plugin init", [&] {
		auto& pluginInst{ plugin::instance() };
		pluginInst.setNppData(nppData);
		pluginInst.pluginInit();
	});
}

extern "C" __declspec(dllexport) LPCWSTR getName() {
	return plugin::kPluginName.data();
}

extern "C" __declspec(dllexport) FuncItem* getFuncsArray(int* const pNumOfFuncs) {
	*pNumOfFuncs = plugin::kNumOfCommands;
	return plugin::instance().getPluginFuncsArray();
}

extern "C" __declspec(dllexport) void beNotified(SCNotification* const pNotify) {
	kExceptionGuard.invoke("notification", [&] {
		plugin::instance().processNppNotification(*pNotify);
		switch (pNotify->nmhdr.code) {
		case NPPN_SHUTDOWN:
			plugin::instance().pluginCleanUp();
			break;
		default:
			break;
		}
	});
}

extern "C" __declspec(dllexport) LRESULT messageProc(UINT uMsg, WPARAM wParam, LPARAM lParam) {
	return kExceptionGuard.invoke("message", LRESULT{ TRUE }, [&] { 
		return plugin::instance().processNppMessage(uMsg, wParam, lParam);
	});
}

extern "C" __declspec(dllexport) BOOL isUnicode() {
#if !defined(UNICODE)
#  error !!
#endif // ^^^ !UNICODE ^^^
	return TRUE;
}