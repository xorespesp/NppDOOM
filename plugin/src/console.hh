#pragma once
#include <Windows.h>
#include <Shobjidl.h>
#include <fcntl.h>
#include <io.h>
#include <iostream>
#include <chrono>

namespace Console
{
	enum TextColor : WORD
	{
		BLACK = 0,
		DARKBLUE = FOREGROUND_BLUE,
		DARKGREEN = FOREGROUND_GREEN,
		DARKCYAN = FOREGROUND_GREEN | FOREGROUND_BLUE,
		DARKRED = FOREGROUND_RED,
		DARKMAGENTA = FOREGROUND_RED | FOREGROUND_BLUE,
		DARKYELLOW = FOREGROUND_RED | FOREGROUND_GREEN,
		DARKWHITE = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE,
		GRAY = FOREGROUND_INTENSITY,
		BLUE = FOREGROUND_BLUE | FOREGROUND_INTENSITY,
		GREEN = FOREGROUND_GREEN | FOREGROUND_INTENSITY,
		CYAN = FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
		RED = FOREGROUND_RED | FOREGROUND_INTENSITY,
		MAGENTA = FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
		YELLOW = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY,
		WHITE = FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY,
	};

	// https://stackoverflow.com/a/49853352
	// https://stackoverflow.com/questions/15543571/allocconsole-not-displaying-cout
	// https://stackoverflow.com/questions/15578540/allocconsole-not-printing-when-in-visual-studio
	// https://stackoverflow.com/questions/4362111/how-do-i-show-a-console-output-window-in-a-forms-application
	bool Open()
	{
		if (::GetConsoleWindow()) { return true; }
		if (!::AllocConsole()) { return false; }

		HANDLE hStdOut = ::GetStdHandle(STD_OUTPUT_HANDLE);
		if (hStdOut == INVALID_HANDLE_VALUE) { return false; }

		//get file descriptor from handle
		int hCrtOut = ::_open_osfhandle(reinterpret_cast<intptr_t>(hStdOut), _O_TEXT);
		if (hCrtOut == -1) { return false; }

		FILE* fpCrtOut = ::_fdopen(hCrtOut, "w");
		if (!fpCrtOut) { return false; }

		FILE* fpNotUsed;
		::freopen_s(&fpNotUsed, "CONOUT$", "w", stdout);
		::freopen_s(&fpNotUsed, "CONOUT$", "w", stderr);
		::freopen_s(&fpNotUsed, "CONIN$", "r", stdin);

		std::ios::sync_with_stdio(true);
		std::wcout.clear();
		std::wclog.clear();
		std::wcerr.clear();
		std::wcin.clear();

		//associate `m_pCrtFile` with `stdout`
		if (::_dup2(::_fileno(fpCrtOut), ::_fileno(stdout)) != 0) {
			return false;
		}

		::setvbuf(stdout, NULL, _IONBF, 0);
		//::_setmode(_fileno(stdout), _O_U16TEXT);

		{
			::SetConsoleCtrlHandler(
				[](DWORD dwCtrlType) -> BOOL {
					switch (dwCtrlType) {
					case CTRL_C_EVENT:
					case CTRL_CLOSE_EVENT:
					case CTRL_BREAK_EVENT:
						return TRUE; // Ignore signal
					default:
						return FALSE; // Pass other signals to the next handler. 
					}
				}, TRUE
			);

			//DWORD dwPrevMode;
			//HANDLE hConIn = ::GetStdHandle(STD_INPUT_HANDLE);
			//::GetConsoleMode(hConIn, &dwPrevMode);
			//::SetConsoleMode(hConIn, ENABLE_EXTENDED_FLAGS | (dwPrevMode & ~ENABLE_QUICK_EDIT_MODE));

			//HWND hWnd = ::GetConsoleWindow();
			//::DeleteMenu(::GetSystemMenu(hWnd, FALSE), SC_CLOSE, MF_BYCOMMAND);

			//ITaskbarList* pTask = NULL;
			//HRESULT hr = ::CoCreateInstance(CLSID_TaskbarList, NULL, CLSCTX_SERVER, IID_ITaskbarList, (LPVOID*)&pTask);
			//if (SUCCEEDED(hr)) { pTask->DeleteTab(hWnd); pTask->Release(); }
		}

		return true;
	}

	void Close()
	{
		::FreeConsole();
	}

	Console::TextColor GetTextColor()
	{
		CONSOLE_SCREEN_BUFFER_INFO csbi{};
		::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE), &csbi);
		return static_cast<Console::TextColor>(csbi.wAttributes);
	}

	void SetTextColor(Console::TextColor color)
	{
		::SetConsoleTextAttribute(::GetStdHandle(STD_OUTPUT_HANDLE), color);
	}

	COORD GetCursorPos()
	{
		CONSOLE_SCREEN_BUFFER_INFO csbi{};
		::GetConsoleScreenBufferInfo(::GetStdHandle(STD_OUTPUT_HANDLE), &csbi);

		COORD pos{};
		pos.X = csbi.dwCursorPosition.X;
		pos.Y = csbi.dwCursorPosition.Y;
		return pos;
	}

	void ClearLine()
	{
		std::wstring line;
		for (uint16_t i = 0; i < Console::GetCursorPos().X; i++) { line.append(L" "); }
		::wprintf(L"\r%s\r", line.c_str());
	}

	WORD WaitKey()
	{
		INPUT_RECORD record;
		DWORD dwNumReads = 0;
		HANDLE hConIn = ::GetStdHandle(STD_INPUT_HANDLE);

		// If the function succeeds, the return value is nonzero.
		// The function does not return until at least one input record has been read.
		while (::ReadConsoleInputW(hConIn, &record, 1, &dwNumReads)) {
			if (record.EventType == KEY_EVENT && record.Event.KeyEvent.bKeyDown) {
				//DBG_MSG(L"console key input %X", Record.Event.KeyEvent.wVirtualKeyCode);
				return record.Event.KeyEvent.wVirtualKeyCode;
			}
		}

		return 0;
	}

	void PauseTimeout(DWORD dwTimeOut)
	{
		::wprintf(L"\nPress any key to pause... (%u)", dwTimeOut);

		BOOL bInterrupt = FALSE;
		auto tp1 = std::chrono::system_clock::now();
		DWORD delta1 = 0, delta2 = 0;

		while (dwTimeOut > 0 && !bInterrupt)
		{
			auto tp2 = std::chrono::system_clock::now();
			delta2 = (DWORD)std::chrono::duration_cast<std::chrono::seconds>(tp2 - tp1).count();

			if (delta1 != delta2)
			{
				dwTimeOut -= (delta2 - delta1);
				delta1 = delta2;
				Console::ClearLine();
				::wprintf(L"Press any key to pause... (%u)", dwTimeOut);
			}

			{
				HANDLE hConIn = ::GetStdHandle(STD_INPUT_HANDLE);
				INPUT_RECORD Record;
				DWORD dwNumEvents, dwNumReads;
				::GetNumberOfConsoleInputEvents(hConIn, &dwNumEvents);
				for (DWORD i = 0; i < dwNumEvents; i++) {
					::ReadConsoleInputW(hConIn, &Record, 1, &dwNumReads);
					if (Record.EventType == KEY_EVENT && Record.Event.KeyEvent.bKeyDown) {
						bInterrupt = TRUE;
						break;
					}
				}
			}
		} // while

		if (bInterrupt)
		{
			Console::ClearLine();
			::wprintf(L"Press any key to continue...");
			Console::WaitKey();
		}
	}

}; // namespace