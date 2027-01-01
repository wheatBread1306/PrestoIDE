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
// 長さが無い・数字でない・kMaxBody を超える、またはヘッダが 8 KB を超えたら broken() になり、以後は何も返さない。
// kMaxBody は、大きな semantic token の答え (clangd、JDT.LS) が入り、JSON にしても数 GB にならない大きさ
class FrameDecoder {
public:
    static constexpr size_t kMaxBody = 64u * 1024 * 1024;
    std::vector<std::string> feed(std::string_view bytes);
    bool broken() const { return broken_; }
    bool tooLarge() const { return tooLarge_; }  // broken() の理由が、本文の長さが kMaxBody を超えたこと

private:
    std::string buffer_;
    size_t need_ = 0;        // 本文の長さ (haveHeader_ のとき)
    bool haveHeader_ = false;
    bool broken_ = false;
    bool tooLarge_ = false;
};

}  // namespace rpc
