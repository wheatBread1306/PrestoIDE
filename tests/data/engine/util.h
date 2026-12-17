#pragma once
inline int addFromHeader(int a, int b) {
    int s = a;
    for (int i = 0; i < b; ++i) s = s * 3 + i;
    return s;
}
