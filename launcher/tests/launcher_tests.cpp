// Offline tests of the launcher's profile logic: synthetic payloads and profiles in a temporary folder. No game, no
// network, nothing under %APPDATA% is touched. Exit code = number of failed checks.
#include "../src/profile.h"
#include "../src/sha256.h"
#include "../src/user_owned.h"
#include "../inject/inject_policy.h"
#include <windows.h>
#include <cstdio>
#include <fstream>

using namespace hcevr;

static int g_failed = 0;
static int g_passed = 0;
#define CHECK(cond)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (cond)                                                                                                      \
            ++g_passed;                                                                                                \
        else                                                                                                           \
        {                                                                                                              \
            ++g_failed;                                                                                                \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                                                     \
        }                                                                                                              \
    } while (0)

static void Write(const fs::path& file, const std::string& text)
{
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
}

static std::string Read(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// A payload of a few files and its manifest.
static Manifest MakePayload(const fs::path& modFiles, const std::string& dllText)
{
    Write(modFiles / "config.txt", "VR_RenderingMethod=0\n");
    Write(modFiles / "halo_vr.cfg", "calibver=3\n");
    Write(modFiles / "plugins" / "halo_vr.dll", dllText);
    Write(modFiles / "scripts" / "halo_vr_settings.lua", "-- menu\n");
    std::string manifest;
    for (const char* rel : {"config.txt", "halo_vr.cfg", "plugins/halo_vr.dll", "scripts\\halo_vr_settings.lua"})
        manifest += Sha256File(modFiles / rel) + "  " + rel + "\n";
    Write(modFiles / "INSTALL-MANIFEST.sha256", manifest);
    Manifest parsed;
    std::wstring error;
    if (!ReadManifest(modFiles / "INSTALL-MANIFEST.sha256", parsed, error))
        wprintf(L"manifest: %s\n", error.c_str());
    return parsed;
}

static void TestSha256()
{
    CHECK(Sha256Bytes("abc", 3) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(Sha256Bytes("", 0) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

static void TestUserOwned()
{
    CHECK(IsUserOwned(L"halo_vr_user.cfg"));
    CHECK(IsUserOwned(L"HALO_VR_USER.CFG"));
    CHECK(IsUserOwned(L"halo_vr_calib_left.cfg"));
    CHECK(IsUserOwned(L"halo_vr_calib_player2.cfg"));
    CHECK(IsUserOwned(L"data/Controls Presets/User Preset 1.cfg"));
    CHECK(!IsUserOwned(L"halo_vr.cfg"));
    CHECK(!IsUserOwned(L"halo_vr_dev.cfg"));
    CHECK(!IsUserOwned(L"plugins\\halo_vr_calib_x.cfg")); // only at the profile root
    CHECK(!IsUserOwned(L"data\\halo_vr_menu_set.txt"));
    CHECK(IsUevrRewrite(L"config.txt") && IsUevrRewrite(L"CVARS_DATA.TXT") && !IsUevrRewrite(L"user_script.txt"));
}

// UEVR's SHA256SUMS.txt: upper-case hex, forward slashes, sub-folders; a player's file name is not refused there.
static void TestUevrSums(const fs::path& root)
{
    const fs::path uevr = root / "uevr";
    Write(uevr / "UEVRBackend.dll", "backend");
    Write(uevr / "patches" / "a.patch", "diff");
    Write(uevr / "halo_vr_user.cfg", "not really");
    std::string sums;
    for (const char* rel : {"UEVRBackend.dll", "patches/a.patch", "halo_vr_user.cfg"})
    {
        std::string hash = Sha256File(uevr / rel);
        for (auto& c : hash)
            c = static_cast<char>(toupper(static_cast<unsigned char>(c)));
        sums += hash + "  " + rel + "\n";
    }
    Write(uevr / "SHA256SUMS.txt", sums);
    Manifest parsed;
    std::wstring error;
    bool antivirus = false;
    CHECK(ReadUevrSums(uevr / "SHA256SUMS.txt", parsed, error));
    CHECK(parsed.files.size() == 3);
    CHECK(VerifyPayload(uevr, parsed, error, antivirus));
    Write(uevr / "patches" / "a.patch", "changed");
    CHECK(!VerifyPayload(uevr, parsed, error, antivirus) && error.find(L"a.patch") != std::wstring::npos);
    Write(uevr / "SHA256SUMS.txt", sums + "nothex  x.dll\n");
    CHECK(!ReadUevrSums(uevr / "SHA256SUMS.txt", parsed, error) && error.find(L"SHA256SUMS.txt") != std::wstring::npos);
}
static void TestManifestRejects(const fs::path& root)
{
    const std::string h = std::string(64, 'a');
    Manifest m;
    std::wstring error;
    auto parse = [&](const std::string& text) {
        Write(root / "m.sha256", text);
        return ReadManifest(root / "m.sha256", m, error);
    };
    CHECK(parse(h + "  plugins/halo_vr.dll\n"));
    CHECK(!parse(""));
    CHECK(!parse(h + "  ../evil.dll\n"));
    CHECK(!parse(h + "  plugins/../../evil.dll\n"));
    CHECK(!parse(h + "  C:\\evil.dll\n"));
    CHECK(!parse(h + "  \\\\server\\share\\x\n"));
    CHECK(!parse(h + "  halo_vr_user.cfg\n"));
    CHECK(!parse(h + "  a.txt\n" + h + "  A.TXT\n"));
    CHECK(!parse("xyz  a.txt\n"));
    CHECK(!parse(h + " a.txt\n"));
}

static void TestInjectPolicy()
{
    using namespace inject_policy;
    CHECK(IsAllowedDll(L"C:\\x\\UEVR\\UEVRBackend.dll") && IsAllowedDll(L"C:\\x\\UEVR\\openxr_loader.dll"));
    CHECK(!IsAllowedDll(L"C:\\x\\UEVR\\openvr_api.dll") && !IsAllowedDll(L"C:\\x\\UEVR\\LuaVR.dll"));
    CHECK(InOwnFolder(L"C:\\Pkg\\UEVR\\UEVRBackend.dll", L"c:\\pkg\\uevr\\HaloCEVRInject.exe"));
    CHECK(!InOwnFolder(L"C:\\Pkg\\UEVRBackend.dll", L"C:\\Pkg\\UEVR\\HaloCEVRInject.exe"));
    CHECK(IsGameImage(L"D:\\Steam\\steamapps\\common\\Halo Campaign Evolved\\Meteorite\\Binaries\\Win64\\HaloCampaignEvolved.exe"));
    CHECK(IsGameImage(L"C:\\XboxGames\\Halo- Campaign Evolved\\Content\\Meteorite\\Binaries\\WinGDK\\HaloCampaignEvolved.exe"));
    CHECK(!IsGameImage(L"C:\\Temp\\HaloCampaignEvolved.exe"));
    CHECK(!IsGameImage(L"C:\\Windows\\notepad.exe"));
}

static void TestProfiles(const fs::path& root)
{
    const fs::path mod = root / "pkg" / "ModFiles";
    const fs::path appdata = root / "appdata" / "UnrealVRMod";
    const fs::path profile = appdata / "HaloCampaignEvolved";
    const Manifest manifest = MakePayload(mod, "dll v1");
    CHECK(manifest.files.size() == 4);
    std::wstring error;
    bool av = false;
    CHECK(VerifyPayload(mod, manifest, error, av));

    // ABSENT -> install.
    CHECK(CheckProfile(profile, manifest).state == ProfileState::Absent);
    fs::create_directories(profile);
    CHECK(CheckProfile(profile, manifest).state == ProfileState::Absent); // empty folder
    fs::remove(profile);
    InstallResult r = InstallFresh(mod, manifest, profile, false, L"20260101-000001", "release_tag=v1.0.0\n");
    CHECK(r.ok);
    CHECK(r.asideFolder.empty());
    CHECK(Read(profile / "plugins" / "halo_vr.dll") == "dll v1");
    CHECK(Read(profile / kInstallRecord).find("release_tag=v1.0.0") != std::string::npos);
    CHECK(Read(profile / kInstallRecord).find("manifest_sha256=" + manifest.selfSha256) != std::string::npos);
    CHECK(!fs::exists(appdata / "HaloCampaignEvolved.installing-20260101-000001"));

    // OURS, and UEVR rewriting config.txt does not change that.
    ProfileCheck c = CheckProfile(profile, manifest);
    CHECK(c.state == ProfileState::Ours);
    CHECK(c.installedFrom == L"v1.0.0");
    Write(profile / "config.txt", "VR_RenderingMethod=3\n");
    Write(profile / "halo_vr_user.cfg", "turnmode=2\n");
    Write(profile / "halo_vr_calib_left.cfg", "grip=1\n");
    Write(profile / "data" / "Controls Presets" / "Mine.cfg", "preset\n");
    Write(profile / "halo_vr_vehcams.decoupledpitch.restore", "marker\n");
    c = CheckProfile(profile, manifest);
    CHECK(c.state == ProfileState::Ours);
    CHECK(c.uevrRewritten.size() == 1);

    // DIFFERENT: a newer release.
    const fs::path mod2 = root / "pkg2" / "ModFiles";
    const Manifest manifest2 = MakePayload(mod2, "dll v2");
    c = CheckProfile(profile, manifest2);
    CHECK(c.state == ProfileState::Different);
    CHECK(c.differing.size() == 1 && c.differing[0] == L"plugins\\halo_vr.dll");
    CHECK(ListUserOwned(profile).size() == 3);

    // Install fresh WITHOUT keeping: the old profile is renamed aside whole, nothing carried, nothing deleted.
    r = InstallFresh(mod2, manifest2, profile, false, L"20260101-000002", "release_tag=v2.0.0\n");
    CHECK(r.ok);
    const fs::path aside1 = appdata / "HaloCampaignEvolved.replaced-20260101-000002";
    CHECK(r.asideFolder == aside1);
    CHECK(Read(aside1 / "halo_vr_user.cfg") == "turnmode=2\n");
    CHECK(Read(aside1 / "config.txt") == "VR_RenderingMethod=3\n");
    CHECK(!fs::exists(profile / "halo_vr_user.cfg"));
    CHECK(Read(profile / "plugins" / "halo_vr.dll") == "dll v2");
    CHECK(CheckProfile(profile, manifest2).state == ProfileState::Ours);

    // Install fresh KEEPING the player's files: user-owned files come across, the crash marker and UEVR's config do not.
    Write(profile / "halo_vr_user.cfg", "turnmode=1\n");
    Write(profile / "data" / "Controls Presets" / "Mine.cfg", "preset\n");
    Write(profile / "halo_vr_vehcams.decoupledpitch.restore", "marker\n");
    r = InstallFresh(mod, manifest, profile, true, L"20260101-000003", "release_tag=v1.0.0\n");
    CHECK(r.ok);
    CHECK(r.carried.size() == 2);
    CHECK(Read(profile / "halo_vr_user.cfg") == "turnmode=1\n");
    CHECK(Read(profile / "data" / "Controls Presets" / "Mine.cfg") == "preset\n");
    CHECK(!fs::exists(profile / "halo_vr_vehcams.decoupledpitch.restore"));
    CHECK(Read(profile / "config.txt") == "VR_RenderingMethod=0\n");
    unsigned long long bytes = 0;
    CHECK(ListSetAside(profile, &bytes).size() == 2);
    CHECK(bytes > 0);

    // NOMOD: UEVR made the folder itself (injected with nothing installed).
    fs::path bare = root / "appdata2" / "UnrealVRMod" / "HaloCampaignEvolved";
    Write(bare / "log.txt", "uevr\n");
    CHECK(CheckProfile(bare, manifest).state == ProfileState::NoMod);

    // A damaged payload is refused before anything is touched.
    Write(mod / "halo_vr.cfg", "tampered\n");
    CHECK(!VerifyPayload(mod, manifest, error, av));
    CHECK(error.find(L"halo_vr.cfg") != std::wstring::npos);
    r = InstallFresh(mod, manifest, profile, false, L"20260101-000004", "");
    CHECK(!r.ok);
    CHECK(CheckProfile(profile, manifest2).state != ProfileState::Absent);
    CHECK(Read(profile / "halo_vr_user.cfg") == "turnmode=1\n"); // untouched
    CHECK(!fs::exists(appdata / "HaloCampaignEvolved.installing-20260101-000004"));
    CHECK(!fs::exists(appdata / "HaloCampaignEvolved.replaced-20260101-000004"));

    // A locked profile (a file held open, as a running game holds its plugin) cannot be renamed: nothing changes.
    Write(mod / "halo_vr.cfg", "calibver=3\n");
    HANDLE held = CreateFileW((profile / "plugins" / "halo_vr.dll").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    r = InstallFresh(mod2, manifest2, profile, false, L"20260101-000005", "");
    CloseHandle(held);
    CHECK(!r.ok);
    CHECK(Read(profile / "halo_vr_user.cfg") == "turnmode=1\n");
    CHECK(!fs::exists(appdata / "HaloCampaignEvolved.installing-20260101-000005"));
    CHECK(!fs::exists(appdata / "HaloCampaignEvolved.replaced-20260101-000005"));
}

int wmain()
{
    wchar_t temp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, temp);
    const fs::path root = fs::path(temp) / (L"hcevr_launcher_tests_" + std::to_wstring(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root);

    TestSha256();
    TestUserOwned();
    TestManifestRejects(root);
    TestUevrSums(root);
    TestInjectPolicy();
    TestProfiles(root);

    fs::remove_all(root, ec); // the test's own temporary folder
    printf("%d passed, %d failed\n", g_passed, g_failed);
    return g_failed;
}
