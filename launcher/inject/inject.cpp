// HaloCEVRInject.exe <game process id> <full path of a DLL in this folder>
//
// Loads UEVR into Halo: Campaign Evolved, one DLL per run, and nothing else (inject_policy.h). The launcher runs it
// twice: openxr_loader.dll, then UEVRBackend.dll. Keeping it apart from the launcher means the program that installs
// files contains no code that writes into another process; antivirus scores one program that does both as a trojan.
// It is small and rarely changes, so its hash stays the same from one release to the next.
//
// Method: CreateRemoteThread + LoadLibraryW. Exit code 0 when the DLL is loaded in the game; otherwise 1, with the
// reason as one line of UTF-8 on standard error for the launcher to show.
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>
#include <iterator>
#include <string>
#include "inject_policy.h"

namespace {

std::wstring WinErr(DWORD code)
{
    wchar_t* text = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   code, 0, reinterpret_cast<wchar_t*>(&text), 0, nullptr);
    std::wstring message = text ? text : L"";
    if (text)
        LocalFree(text);
    while (!message.empty() && (message.back() == L'\n' || message.back() == L'\r' || message.back() == L' '))
        message.pop_back();
    return message + L" (" + std::to_wstring(code) + L")";
}

int Fail(const std::wstring& why)
{
    const int length = WideCharToMultiByte(CP_UTF8, 0, why.c_str(), static_cast<int>(why.size()), nullptr, 0, nullptr, nullptr);
    std::string text(length > 0 ? length : 0, '\0');
    if (length > 0)
        WideCharToMultiByte(CP_UTF8, 0, why.c_str(), static_cast<int>(why.size()), text.data(), length, nullptr, nullptr);
    fprintf(stderr, "%s\n", text.c_str());
    return 1;
}

std::wstring FullPath(const wchar_t* path)
{
    wchar_t full[MAX_PATH * 4]{};
    const DWORD length = GetFullPathNameW(path, static_cast<DWORD>(std::size(full)), full, nullptr);
    return length && length < std::size(full) ? std::wstring(full) : std::wstring();
}

// Whether a module of this file name is loaded in the process. A snapshot can fail while a process is still starting
// (ERROR_PARTIAL_COPY / ERROR_BAD_LENGTH); retry briefly.
bool ModuleLoaded(DWORD pid, const std::wstring& fileName, bool& known)
{
    for (int attempt = 0; attempt < 20; ++attempt)
    {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
        if (snap == INVALID_HANDLE_VALUE)
        {
            Sleep(50);
            continue;
        }
        MODULEENTRY32W entry{sizeof(entry)};
        bool found = false;
        if (Module32FirstW(snap, &entry))
            do
                if (_wcsicmp(entry.szModule, fileName.c_str()) == 0)
                {
                    found = true;
                    break;
                }
            while (Module32NextW(snap, &entry));
        CloseHandle(snap);
        known = true;
        return found;
    }
    known = false;
    return false;
}

bool InjectDll(HANDLE process, const std::wstring& dllPath, std::wstring& failWhy)
{
    const SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remoteMem = VirtualAllocEx(process, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remoteMem)
    {
        failWhy = L"VirtualAllocEx: " + WinErr(GetLastError());
        return false;
    }
    bool injected = false;
    bool freeMem = true;
    if (!WriteProcessMemory(process, remoteMem, dllPath.c_str(), bytes, nullptr))
        failWhy = L"WriteProcessMemory: " + WinErr(GetLastError());
    else
    {
        // kernel32 is mapped at the same address in every process of a boot session.
        auto loadLibrary =
            reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"));
        HANDLE thread = CreateRemoteThread(process, nullptr, 0, loadLibrary, remoteMem, 0, nullptr);
        if (!thread)
            failWhy = L"CreateRemoteThread: " + WinErr(GetLastError());
        else
        {
            if (WaitForSingleObject(thread, 20000) == WAIT_OBJECT_0)
            {
                DWORD exitCode = 0;
                GetExitCodeThread(thread, &exitCode);
                if (exitCode != 0) // the low half of the module handle; 0 means LoadLibraryW failed
                    injected = true;
                else
                    failWhy = L"LoadLibraryW failed inside the game (a missing dependency, or the file was blocked)";
            }
            else
            {
                // The thread may still be reading the path: leave the memory in place rather than free it under it.
                freeMem = false;
                failWhy = L"the game did not finish loading the DLL within 20 seconds";
            }
            CloseHandle(thread);
        }
    }
    if (freeMem)
        VirtualFreeEx(process, remoteMem, 0, MEM_RELEASE);
    return injected;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc != 3)
        return Fail(L"Usage: HaloCEVRInject.exe <game process id> <full path of openxr_loader.dll or UEVRBackend.dll>");
    wchar_t* end = nullptr;
    const unsigned long pid = wcstoul(argv[1], &end, 10);
    if (!pid || !end || *end)
        return Fail(L"Not a process id: " + std::wstring(argv[1]));

    wchar_t self[MAX_PATH * 4]{};
    const DWORD selfLength = GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    const std::wstring dllPath = FullPath(argv[2]);
    if (!selfLength || selfLength >= std::size(self) || dllPath.empty())
        return Fail(L"Cannot resolve the helper's or the DLL's folder.");
    if (!inject_policy::IsAllowedDll(dllPath) || !inject_policy::InOwnFolder(dllPath, self))
        return Fail(L"Only UEVR's openxr_loader.dll or UEVRBackend.dll, from the helper's own folder, is loaded: " + dllPath);
    const DWORD attributes = GetFileAttributesW(dllPath.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY))
        return Fail(dllPath + L" is missing. An antivirus may have removed it.");

    HANDLE process = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_OPERATION |
                                     PROCESS_VM_WRITE | PROCESS_VM_READ | SYNCHRONIZE,
                                 FALSE, pid);
    if (!process)
        return Fail(L"OpenProcess: " + WinErr(GetLastError()));
    wchar_t image[MAX_PATH * 4]{};
    DWORD imageLength = static_cast<DWORD>(std::size(image));
    if (!QueryFullProcessImageNameW(process, 0, image, &imageLength) || !inject_policy::IsGameImage(image))
    {
        CloseHandle(process);
        return Fail(L"Process " + std::to_wstring(pid) + L" is not Halo: Campaign Evolved; nothing was loaded.");
    }

    // One backend per game. A second UEVR in the same process crashes it.
    const std::wstring name = inject_policy::FileName(dllPath);
    bool known = false;
    if (ModuleLoaded(pid, name, known))
    {
        CloseHandle(process);
        return inject_policy::IsRuntimeLoader(dllPath) ? 0 : Fail(L"UEVR is already loaded in this game.");
    }
    // The backend only after the runtime loader: without it UEVR runs with no VR, silently.
    if (!inject_policy::IsRuntimeLoader(dllPath))
    {
        bool loaderKnown = false;
        if (!ModuleLoaded(pid, L"openxr_loader.dll", loaderKnown) && loaderKnown)
        {
            CloseHandle(process);
            return Fail(L"openxr_loader.dll is not loaded in the game, so UEVR would start with no VR runtime. Load it first.");
        }
    }

    std::wstring failWhy;
    const bool injected = InjectDll(process, dllPath, failWhy);
    CloseHandle(process);
    return injected ? 0 : Fail(failWhy);
}
