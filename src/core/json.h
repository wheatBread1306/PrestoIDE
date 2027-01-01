// 最小限の JSON (読み書き)。desktop-mascot の json.h に書き出しを足したもの
#pragma once
#include <concepts>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace json {

struct Member;

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;  // UTF-8
    std::vector<Value> array;
    std::vector<Member> object;

    Value() = default;
    template <std::same_as<bool> B>
    Value(B b) : type(Type::Bool), boolean(b) {}
    template <class N>
        requires((std::integral<N> || std::floating_point<N>) && !std::same_as<N, bool>)
    Value(N n) : type(Type::Number), number(static_cast<double>(n)) {}
    Value(const char* s) : type(Type::String), string(s) {}
    Value(std::string_view s) : type(Type::String), string(s) {}
    Value(std::string s) : type(Type::String), string(std::move(s)) {}

    static Value makeObject() { Value v; v.type = Type::Object; return v; }
    static Value makeArray() { Value v; v.type = Type::Array; return v; }

    bool isNull() const { return type == Type::Null; }
    bool isNumber() const { return type == Type::Number; }
    bool isString() const { return type == Type::String; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }
    bool isBool() const { return type == Type::Bool; }

    // オブジェクトのキーを探す。無ければ nullptr
    const Value* find(std::string_view key) const;
    // 無ければ Null の Value を返す。v["a"]["b"].str() のように安全に辿れる
    const Value& operator[](std::string_view key) const;

    std::string str(std::string_view fallback = {}) const { return isString() ? string : std::string(fallback); }
    double num(double fallback = 0) const { return isNumber() ? number : fallback; }
    // int に入らない数と NaN は fallback (そのまま変換すると未定義の動作になる)
    int integer(int fallback = 0) const {
        return isNumber() && number > -2147483649.0 && number < 2147483648.0 ? static_cast<int>(number) : fallback;
    }
    bool truthy(bool fallback = false) const { return isBool() ? boolean : fallback; }

    Value& set(std::string_view key, Value v);  // Object にして代入 (同じキーは上書き)。自分を返す
    Value& push(Value v);                       // Array にして追加。自分を返す

    static const Value kNull;
};

struct Member {
    std::string key;
    Value value;
};

// 失敗すると std::runtime_error (UTF-8) を投げる。入れ子は 512 段まで、値の数は kMaxValues まで (メモリーを使い切らない)
inline constexpr size_t kMaxValues = 10'000'000;
Value parse(std::string_view text, size_t maxValues = kMaxValues);
// 空白なし。2^53 未満の整数は小数点なしで書く
std::string dump(const Value& v);

}  // namespace json
