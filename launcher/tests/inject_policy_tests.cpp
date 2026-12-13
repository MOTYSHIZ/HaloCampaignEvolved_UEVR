// What the inject helper agrees to do. Exit code = number of failed checks.
#include "../inject/inject_policy.h"
#include <cstdio>

using namespace inject_policy;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { ++g_failed; printf("FAIL line %d  %s\n", __LINE__, #cond); } } while (0)

int main()
{
    CHECK(IsAllowedDll(L"C:\\x\\UEVRBackend.dll") && IsAllowedDll(L"C:\\x\\OPENXR_LOADER.dll") && IsAllowedDll(L"C:\\x\\UEVRPluginNullifier.dll"));
    CHECK(!IsAllowedDll(L"C:\\x\\evil.dll") && !IsAllowedDll(L"C:\\UEVRBackend.dll\\evil.dll") && !IsAllowedDll(L""));
    CHECK(IsNullifier(L"C:\\x\\uevrpluginnullifier.dll") && !IsNullifier(L"C:\\x\\UEVRBackend.dll"));
    CHECK(!IsAllowedDll(L"C:\\x\\UEVR\\openvr_api.dll") && !IsAllowedDll(L"C:\\x\\UEVR\\LuaVR.dll"));
    CHECK(InOwnFolder(L"C:\\Pkg\\UEVR\\UEVRBackend.dll", L"c:\\pkg\\uevr\\HaloCEVRInject.exe"));
    CHECK(!InOwnFolder(L"C:\\Pkg\\UEVRBackend.dll", L"C:\\Pkg\\UEVR\\HaloCEVRInject.exe"));
    CHECK(IsGameImage(L"D:\\Steam\\steamapps\\common\\Halo Campaign Evolved\\Meteorite\\Binaries\\Win64\\HaloCampaignEvolved.exe"));
    CHECK(IsGameImage(L"C:\\XboxGames\\Halo- Campaign Evolved\\Content\\Meteorite\\Binaries\\WinGDK\\HaloCampaignEvolved.exe"));
    CHECK(!IsGameImage(L"C:\\Temp\\HaloCampaignEvolved.exe") && !IsGameImage(L"C:\\Windows\\notepad.exe"));
    printf("inject policy: %s\n", g_failed ? "FAILED" : "ok");
    return g_failed;
}
