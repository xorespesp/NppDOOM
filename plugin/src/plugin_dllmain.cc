#include "utils.hh"
#include "plugin_impl.hh"

BOOL APIENTRY DllMain(
	HINSTANCE hInstDLL, 
	DWORD fdwReason, 
	LPVOID /*lpvReserved*/)
{
	try {
		switch (fdwReason) {
		case DLL_PROCESS_ATTACH:
			PluginImpl::instance().onPluginModuleAttach(hInstDLL);
			break;
		case DLL_PROCESS_DETACH:
			PluginImpl::instance().onPluginModuleDetach();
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

extern "C" __declspec(dllexport) void setInfo(NppData notpadPlusData) {
	kExceptionGuard.invoke("plugin init", [&] {
		auto& pluginInst{ PluginImpl::instance() };
		pluginInst.setNppData(notpadPlusData);
		pluginInst.pluginInit();
	});
}

extern "C" __declspec(dllexport) LPCWSTR getName() {
	return PluginImpl::kPluginName.data();
}

extern "C" __declspec(dllexport) FuncItem* getFuncsArray(int* const pNumOfFuncs) {
	*pNumOfFuncs = PluginImpl::kNumOfCommands;
	return PluginImpl::instance().getPluginFuncsArray();
}

extern "C" __declspec(dllexport) void beNotified(SCNotification* const pNotify) {
	kExceptionGuard.invoke("notification", [&] {
		PluginImpl::instance().processNppNotifcation(*pNotify);
		switch (pNotify->nmhdr.code) {
		case NPPN_SHUTDOWN:
			PluginImpl::instance().pluginCleanUp();
			break;
		default:
			break;
		}
	});
}

extern "C" __declspec(dllexport) LRESULT messageProc(UINT uMsg, WPARAM wParam, LPARAM lParam) {
	return kExceptionGuard.invoke("message", LRESULT{ TRUE }, [&] { 
		return PluginImpl::instance().processNppMessage(uMsg, wParam, lParam);
	});
}

extern "C" __declspec(dllexport) BOOL isUnicode() {
#if !defined(UNICODE)
#  error !!
#endif // ^^^ !UNICODE ^^^
	return TRUE;
}