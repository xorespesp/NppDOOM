#include "utils.hh"
#include "plugin.hh"

BOOL APIENTRY DllMain(
    HINSTANCE dll_instance, 
    DWORD reason, 
    LPVOID /*reserved*/)
{
    try {
        switch (reason) {
        case DLL_PROCESS_ATTACH:
            nppdoom::plugin::instance().on_module_attach(dll_instance);
            break;
        case DLL_PROCESS_DETACH:
            nppdoom::plugin::instance().on_module_detach();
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
// Functions the Notepad++ plugin manager calls
//

extern "C" __declspec(dllexport) void setInfo(::NppData npp_data) {
    nppdoom::kGlobalExceptionGuard.invoke("plugin init", [&] {
        auto& inst{ nppdoom::plugin::instance() };
        inst.set_npp_data(npp_data);
        inst.init();
    });
}

extern "C" __declspec(dllexport) LPCWSTR getName() {
    return nppdoom::plugin::kPluginName.data();
}

extern "C" __declspec(dllexport) ::FuncItem* getFuncsArray(int* const num_funcs) {
    const std::span<::FuncItem> items = nppdoom::plugin::instance().get_func_items();
    *num_funcs = static_cast<int>(items.size());
    return items.data();
}

extern "C" __declspec(dllexport) void beNotified(::SCNotification* const notify) {
    nppdoom::kGlobalExceptionGuard.invoke("notification", [&] {
        nppdoom::plugin::instance().process_npp_notification(*notify);
        switch (notify->nmhdr.code) {
        case NPPN_SHUTDOWN:
            nppdoom::plugin::instance().shutdown();
            break;
        default:
            break;
        }
    });
}

extern "C" __declspec(dllexport) LRESULT messageProc(UINT msg, WPARAM wparam, LPARAM lparam) {
    return nppdoom::kGlobalExceptionGuard.invoke("message", LRESULT{ TRUE }, [&] { 
        return nppdoom::plugin::instance().process_npp_message(msg, wparam, lparam);
    });
}

extern "C" __declspec(dllexport) BOOL isUnicode() {
#if !defined(UNICODE)
#  error !!
#endif
    return TRUE;
}