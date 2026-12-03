#include "webview_host.hpp"

#include <windows.h>
#include <shlobj.h>
#include <wrl.h>

#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "resource.h"
#include "scenario_builder_application.hpp"
#include "scenario_builder_bridge.hpp"
#include "win32_scenario_builder_platform.hpp"

namespace divergencesplitter::scenario_builder {
namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr wchar_t window_class[] = L"DivergenceSplitterScenarioBuilder";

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

std::string to_utf8(std::wstring_view text) {
    if (text.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr
    );
    if (length <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        length,
        nullptr,
        nullptr
    );
    return result;
}

std::filesystem::path executable_directory() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        throw std::runtime_error("could not locate the Scenario Builder executable");
    }
    buffer.resize(length);
    return std::filesystem::path{buffer}.parent_path();
}

std::filesystem::path local_app_data() {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &raw))) {
        throw std::runtime_error("could not locate LOCALAPPDATA for the WebView2 profile");
    }
    std::filesystem::path result{raw};
    CoTaskMemFree(raw);
    return result;
}

class WebViewHost {
public:
    WebViewHost(std::filesystem::path initial_document, bool smoke_test)
        : application_(std::move(initial_document), smoke_test, platform_),
          bridge_(application_) {}

    int run() {
        const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        const bool com_initialized = SUCCEEDED(com_result);
        if (FAILED(com_result) && com_result != RPC_E_CHANGED_MODE) {
            MessageBoxW(nullptr, L"COM initialization failed.", L"Scenario Builder", MB_ICONERROR);
            return 1;
        }

        if (!application_.initialize()) {
            if (com_initialized) {
                CoUninitialize();
            }
            return 1;
        }

        create_window();
        initialize_webview();

        MSG message{};
        int exit_code = 0;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (message.message == WM_QUIT) {
            exit_code = static_cast<int>(message.wParam);
        }

        webview_.Reset();
        controller_.Reset();
        if (!webview_user_data_.empty()) {
            std::error_code cleanup_error;
            std::filesystem::remove_all(webview_user_data_, cleanup_error);
        }
        if (com_initialized) {
            CoUninitialize();
        }
        return exit_code;
    }

private:
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        WebViewHost* self = reinterpret_cast<WebViewHost*>(
            GetWindowLongPtrW(window, GWLP_USERDATA)
        );
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            self = static_cast<WebViewHost*>(create->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self == nullptr) {
            return DefWindowProcW(window, message, wparam, lparam);
        }
        switch (message) {
        case WM_SIZE:
            if (self->controller_) {
                RECT bounds{};
                GetClientRect(window, &bounds);
                self->controller_->put_Bounds(bounds);
            }
            return 0;
        case WM_SETFOCUS:
            if (self->controller_) {
                self->controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            }
            return 0;
        case WM_CLOSE:
            if (!self->close()) {
                return 0;
            }
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window, message, wparam, lparam);
        }
    }

    bool close() {
        ScenarioBuilderOperationResult result = application_.confirm_discard_changes();
        if (!result.proceed) {
            return false;
        }
        apply(std::move(result));
        return true;
    }

    void create_window() {
        WNDCLASSEXW window_class_info{};
        window_class_info.cbSize = sizeof(window_class_info);
        window_class_info.lpfnWndProc = window_proc;
        window_class_info.hInstance = GetModuleHandleW(nullptr);
        window_class_info.hIcon = LoadIconW(
            window_class_info.hInstance, MAKEINTRESOURCEW(IDI_APP_ICON)
        );
        window_class_info.hIconSm = static_cast<HICON>(LoadImageW(
            window_class_info.hInstance,
            MAKEINTRESOURCEW(IDI_APP_ICON),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),
            GetSystemMetrics(SM_CYSMICON),
            LR_SHARED
        ));
        window_class_info.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        window_class_info.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        window_class_info.lpszClassName = window_class;
        if (!RegisterClassExW(&window_class_info)) {
            throw std::runtime_error("could not register the Scenario Builder window");
        }
        window_ = CreateWindowExW(
            0,
            window_class,
            L"DivergenceSplitter Scenario Builder",
            WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            1280,
            860,
            nullptr,
            nullptr,
            window_class_info.hInstance,
            this
        );
        if (window_ == nullptr) {
            throw std::runtime_error("could not create the Scenario Builder window");
        }
        platform_.set_owner(window_);
        update_title();
        ShowWindow(window_, SW_SHOW);
        UpdateWindow(window_);
    }
    void initialize_webview() {
        std::error_code error;
        if (application_.smoke_test()) {
            webview_user_data_ = std::filesystem::temp_directory_path()
                / "DivergenceSplitterScenarioBuilderSmoke"
                / std::to_string(GetCurrentProcessId());
            std::filesystem::remove_all(webview_user_data_, error);
            error.clear();
        }
        const auto user_data = application_.smoke_test()
            ? webview_user_data_
            : local_app_data() / "DivergenceSplitter" / "ScenarioBuilder";
        std::filesystem::create_directories(user_data, error);
        if (error) {
            throw std::runtime_error("could not create the WebView2 user data directory");
        }

        auto environment_handler =
            Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
                [this](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                    if (FAILED(result) || environment == nullptr) {
                        webview_failed(L"WebView2 environment initialization failed.");
                        return result;
                    }
                    auto controller_handler =
                        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                            [this](
                                HRESULT controller_result,
                                ICoreWebView2Controller* controller
                            ) -> HRESULT {
                                if (FAILED(controller_result) || controller == nullptr) {
                                    webview_failed(
                                        L"WebView2 controller initialization failed."
                                    );
                                    return controller_result;
                                }
                                controller_ = controller;
                                initialize_controller();
                                return S_OK;
                            }
                        );
                    environment->CreateCoreWebView2Controller(
                        window_, controller_handler.Get()
                    );
                    return S_OK;
                }
            );
        ComPtr<ICoreWebView2EnvironmentOptions> environment_options;
        if (application_.smoke_test()) {
            environment_options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
            environment_options->put_AdditionalBrowserArguments(
                L"--no-sandbox"
            );
        }
        const HRESULT result = CreateCoreWebView2EnvironmentWithOptions(
            nullptr,
            user_data.c_str(),
            environment_options.Get(),
            environment_handler.Get()
        );
        if (FAILED(result)) {
            throw std::runtime_error(
                "WebView2 Runtime is unavailable. Install the Microsoft Edge WebView2 Runtime."
            );
        }
    }

    void initialize_controller() {
        try {
            RECT bounds{};
            GetClientRect(window_, &bounds);
            controller_->put_Bounds(bounds);
            controller_->put_IsVisible(TRUE);
            controller_->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            controller_->get_CoreWebView2(webview_.ReleaseAndGetAddressOf());

            auto message_handler = Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    LPWSTR source_raw = nullptr;
                    if (FAILED(args->get_Source(&source_raw)) || source_raw == nullptr) {
                        return S_OK;
                    }
                    const std::wstring source = source_raw;
                    CoTaskMemFree(source_raw);
                    if (source.rfind(L"https://app.local/", 0) != 0
                        && source != L"https://app.local") {
                        return S_OK;
                    }

                    LPWSTR raw = nullptr;
                    if (FAILED(args->get_WebMessageAsJson(&raw)) || raw == nullptr) {
                        return S_OK;
                    }
                    const std::string text = to_utf8(raw);
                    CoTaskMemFree(raw);
                    handle_message(text);
                    return S_OK;
                }
            );
            webview_->add_WebMessageReceived(message_handler.Get(), nullptr);

            auto navigation_handler = Callback<ICoreWebView2NavigationStartingEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    LPWSTR uri_raw = nullptr;
                    if (FAILED(args->get_Uri(&uri_raw)) || uri_raw == nullptr) {
                        return S_OK;
                    }
                    const std::wstring uri = uri_raw;
                    CoTaskMemFree(uri_raw);
                    if (uri.rfind(L"https://app.local/", 0) != 0
                        && uri != L"https://app.local") {
                        args->put_Cancel(TRUE);
                    }
                    return S_OK;
                }
            );
            webview_->add_NavigationStarting(navigation_handler.Get(), nullptr);

            auto new_window_handler = Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    args->put_Handled(TRUE);
                    return S_OK;
                }
            );
            webview_->add_NewWindowRequested(new_window_handler.Get(), nullptr);

            const auto ui = executable_directory() / "scenario-builder-ui";
            if (!std::filesystem::exists(ui / "index.html")) {
                throw std::runtime_error(
                    "scenario-builder-ui/index.html was not found next to the executable"
                );
            }
            ComPtr<ICoreWebView2_3> webview3;
            if (FAILED(webview_.As(&webview3))) {
                throw std::runtime_error(
                    "the installed WebView2 Runtime does not support virtual host mapping"
                );
            }
            webview3->SetVirtualHostNameToFolderMapping(
                L"app.local",
                ui.c_str(),
                COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS
            );
            webview_->Navigate(L"https://app.local/index.html");
        } catch (const std::exception& error) {
            const std::wstring message = to_wide(error.what());
            webview_failed(message.c_str());
        }
    }

    void webview_failed(const wchar_t* message) {
        if (!application_.smoke_test()) {
            MessageBoxW(window_, message, L"Scenario Builder", MB_ICONERROR);
        }
        PostQuitMessage(1);
    }

    void handle_message(const std::string& text) {
        apply(bridge_.handle_message(text));
    }

    void apply(const ScenarioBuilderBridgeResult& result) {
        if (result.title) {
            update_title(*result.title);
        }
        for (const auto& message : result.messages) {
            post_message(message);
        }
        if (result.exit_code) {
            PostQuitMessage(*result.exit_code);
        }
    }

    void apply(ScenarioBuilderOperationResult operation) {
        if (operation.title) {
            update_title(*operation.title);
        }
        for (const auto& message : operation.messages) {
            post_message(message);
        }
    }

    void post_message(const nlohmann::json& message) {
        if (!webview_) {
            return;
        }
        const std::wstring serialized = to_wide(message.dump());
        webview_->PostWebMessageAsJson(serialized.c_str());
    }

    void update_title() {
        update_title(application_.window_title());
    }

    void update_title(const std::string& title) {
        SetWindowTextW(window_, to_wide(title).c_str());
    }

    Win32ScenarioBuilderPlatform platform_;
    ScenarioBuilderApplication application_;
    ScenarioBuilderBridge bridge_;
    std::filesystem::path webview_user_data_;
    HWND window_{};
    ComPtr<ICoreWebView2Controller> controller_;
    ComPtr<ICoreWebView2> webview_;
};

}  // namespace

int run_scenario_builder(
    const std::filesystem::path& initial_document,
    bool smoke_test
) {
    try {
        WebViewHost host{initial_document, smoke_test};
        return host.run();
    } catch (const std::exception& error) {
        if (!smoke_test) {
            const std::wstring message = to_wide(error.what());
            MessageBoxW(
                nullptr,
                message.c_str(),
                L"Scenario Builder",
                MB_ICONERROR
            );
        }
        return 1;
    }
}

}  // namespace divergencesplitter::scenario_builder
