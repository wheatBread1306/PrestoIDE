// "Content-Length: N\r\n\r\n<本文>" の組み立てと切り出し (LSP と DAP で共通)
#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace rpc {

std::string encodeFrame(std::string_view body);

// 届いたバイト列を渡すと、完成した本文だけを順に返す。どこで切れて届いてもよい。
// ヘッダ名の大文字小文字は区別しない。知らないヘッダ (Content-Type など) は読み飛ばす。
// 長さが無い・数字でない・kMaxBody を超える、またはヘッダが 8 KB を超えたら broken() になり、以後は何も返さない
class FrameDecoder {
public:
    static constexpr size_t kMaxBody = 256u * 1024 * 1024;
    std::vector<std::string> feed(std::string_view bytes);
    bool broken() const { return broken_; }

private:
    std::string buffer_;
    size_t need_ = 0;        // 本文の長さ (haveHeader_ のとき)
    bool haveHeader_ = false;
    bool broken_ = false;
};

}  // namespace rpc
