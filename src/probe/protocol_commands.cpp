#include "probe/protocol_commands.h"

int protocolMain(const std::string& cmd, std::vector<std::wstring> args) {
    if (cmd == "lsp") return lspCommand(args);
    if (cmd == "debug") return debugCommand(args);
    return -1;
}
