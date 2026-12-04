#include "win32_scenario_builder_platform.hpp"

#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl.h>

#include <algorithm>
#include <stdexcept>
#include <string>

namespace divergencesplitter::scenario_builder {
namespace {

using Microsoft::WRL::ComPtr;

std::wstring to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0
    );
    if (length <= 0) {
        return L"invalid UTF-8";
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        length
    );
    return result;
}

std::filesystem::path run_open_dialog(
    HWND owner,
    const wchar_t* filter,
    const std::filesystem::path& initial_directory
) {
    std::wstring buffer(32768, L'\0');
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    if (!initial_directory.empty()) {
        dialog.lpstrInitialDir = initial_directory.c_str();
    }
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&dialog)) {
        return {};
    }
    return std::filesystem::path{buffer.c_str()};
}

}  // namespace

std::filesystem::path Win32ScenarioBuilderPlatform::pick_open_scenario(
    const std::filesystem::path& initial_directory
) {
    return run_open_dialog(
        owner_,
        L"Scenario YAML (*.yaml;*.yml)\0*.yaml;*.yml\0All files (*.*)\0*.*\0",
        initial_directory
    );
}

std::filesystem::path Win32ScenarioBuilderPlatform::pick_save_scenario(
    const std::filesystem::path& current,
    const std::filesystem::path& initial_directory
) {
    std::wstring buffer(32768, L'\0');
    const std::wstring suggested = current.empty()
        ? std::wstring{L"scenario.yaml"}
        : current.filename().wstring();
    if (suggested.size() < buffer.size()) {
        std::copy(suggested.begin(), suggested.end(), buffer.begin());
    }

    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner_;
    dialog.lpstrFilter = L"Scenario YAML (*.yaml;*.yml)\0*.yaml;*.yml\0All files (*.*)\0*.*\0";
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.lpstrDefExt = L"yaml";
    if (!initial_directory.empty()) {
        dialog.lpstrInitialDir = initial_directory.c_str();
    }
    dialog.Flags = OFN_PATHMUSTEXIST | OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog)) {
        return {};
    }
    return std::filesystem::path{buffer.c_str()};
}

std::filesystem::path Win32ScenarioBuilderPlatform::pick_image(
    const std::filesystem::path& initial_directory
) {
    return run_open_dialog(
        owner_,
        L"Images (*.png;*.jpg;*.jpeg;*.bmp;*.tif;*.tiff;*.webp;*.ppm;*.pgm)\0"
        L"*.png;*.jpg;*.jpeg;*.bmp;*.tif;*.tiff;*.webp;*.ppm;*.pgm\0All files (*.*)\0*.*\0",
        initial_directory
    );
}

std::filesystem::path Win32ScenarioBuilderPlatform::pick_workspace() {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(
            CLSID_FileOpenDialog,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&dialog)
        ))) {
        throw std::runtime_error("could not open the workspace folder picker");
    }
    DWORD options = 0;
    if (FAILED(dialog->GetOptions(&options))
        || FAILED(dialog->SetOptions(
            options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST
        ))) {
        throw std::runtime_error("could not configure the workspace folder picker");
    }
    if (FAILED(dialog->Show(owner_))) {
        return {};
    }
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) {
        return {};
    }
    PWSTR raw = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw)) || raw == nullptr) {
        return {};
    }
    std::filesystem::path result{raw};
    CoTaskMemFree(raw);
    return result;
}

DiscardChangesDecision Win32ScenarioBuilderPlatform::confirm_discard_changes() {
    const int answer = MessageBoxW(
        owner_,
        L"保存されていない変更があります。保存しますか？",
        L"Scenario Builder",
        MB_YESNOCANCEL | MB_ICONWARNING
    );
    if (answer == IDYES) {
        return DiscardChangesDecision::save;
    }
    if (answer == IDNO) {
        return DiscardChangesDecision::discard;
    }
    return DiscardChangesDecision::cancel;
}

void Win32ScenarioBuilderPlatform::show_warning(std::string_view message) {
    const std::wstring text = to_wide(message);
    MessageBoxW(owner_, text.c_str(), L"Scenario Builder", MB_ICONWARNING);
}

void Win32ScenarioBuilderPlatform::show_error(std::string_view message) {
    const std::wstring text = to_wide(message);
    MessageBoxW(owner_, text.c_str(), L"Scenario Builder", MB_ICONERROR);
}

}  // namespace divergencesplitter::scenario_builder