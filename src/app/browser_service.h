// feature_browser が他の機能に見せるもの
#pragma once
#include <filesystem>
#include <string>

namespace app {

class BrowserService {
public:
    virtual ~BrowserService() = default;
    virtual void navigate(const std::string& url) = 0;
    virtual void openHtml(const std::filesystem::path& path) = 0;
    virtual bool addressFocused() const = 0;  // アドレス欄を編集中か (Esc を欄に渡す)
};

}  // namespace app
