#pragma once

namespace app {

// Direct2D と DirectWrite の最初の 1 回 (DLL、フォント、日本語の代替) は 100ms 以上かかる。
// ウィンドウを作っている間に、別のスレッドで捨てる絵を 1 枚描いて済ませておく
void warmUpDrawing();

}  // namespace app
