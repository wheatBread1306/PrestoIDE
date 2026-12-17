// 組み込みブラウザのアドレス欄の解決と URL 許可判定 (純粋関数)
#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace app {

// アドレス欄の入力を移動先の URL に直す。
// - "localhost:8000" や IPv4 / "[::1]" は http://、ドメインは https:// を補う
// - 空白を含むか点のない語は DuckDuckGo の検索 URL にする
// - http / https / about:blank 以外のスキーム (file:、javascript:、ms-* 等) や空は nullopt
std::optional<std::string> resolveWebAddress(std::string_view input);

// ナビゲーションを許可する URL か (http / https / about:blank のみ)
bool isAllowedNavigationUrl(std::string_view url);

// http(s) URL のホスト名 (小文字、ポートなし)。http(s) でなければ空
std::string urlHost(std::string_view url);

// パス要素 1 つをパーセントエンコードする (仮想ホストのファイル名用)
std::string percentEncodePathSegment(std::string_view segment);

}  // namespace app
