#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <type_traits>

// Bounds checked, little-endian fields. Decoding takes place in a temporary
// device state before any live emulation state is changed.
class StateIO {
public:
    explicit StateIO(std::span<const uint8_t> in) : data(in) {}
    explicit StateIO(std::span<uint8_t> out) : data(out), dest(out.data()) {}
    bool reading() const { return dest == nullptr; }
    bool good() const { return valid; }
    // Writing: the fields did not fit in the room
    bool full() const { return noRoom; }
    size_t position() const { return pos; }
    size_t remaining() const { return data.size() - pos; }
    void reject() { valid = false; }

    void bytes(void *p, size_t n) {
        if (valid && n > remaining()) noRoom = !reading();
        if (!valid || n > remaining()) { reject(); return; }
        if (n) {
            if (reading()) std::memcpy(p, data.data()+pos, n);
            else std::memcpy(dest+pos, p, n);
        }
        pos += n;
    }

    template<class T> void scalar(T &v) {
        if constexpr (std::is_same_v<T,bool>) {
            uint8_t b = v;
            scalar(b);
            if (b > 1) reject();
            v = b != 0;
        } else {
            static_assert(std::is_arithmetic_v<T>);
            uint8_t b[sizeof(T)]{};
            if (!reading()) std::memcpy(b, &v, sizeof(v));
            if constexpr (std::endian::native == std::endian::big)
                std::reverse(b, b+sizeof(T));
            bytes(b,sizeof(b));
            if (reading()) {
                if constexpr (std::endian::native == std::endian::big)
                    std::reverse(b,b+sizeof(T));
                std::memcpy(&v,b,sizeof(v));
            }
        }
    }
    template<class... Ts> void fields(Ts &...vs) { (scalar(vs), ...); }
    template<class A> void values(A &a) { for (auto &v : a) scalar(v); }
    template<class T> void optional(std::optional<T> &v) {
        bool has = v.has_value();
        scalar(has);
        if (!has) { if (reading()) v.reset(); return; }
        T value = v.value_or(T{});
        scalar(value);
        if (reading()) v = value;
    }
    template<class C> bool length(C &items, size_t max, size_t minBytes) {
        if (!reading() && items.size() > max) { reject(); return false; }
        uint32_t n = static_cast<uint32_t>(items.size());
        scalar(n);
        if (valid && n <= max && n > remaining()/minBytes) noRoom = !reading();
        if (!valid || n > max || n > remaining()/minBytes) { reject(); return false; }
        if (reading()) items.resize(n);
        return true;
    }
    template<class C> void blob(C &items, size_t max) {
        if (length(items,max,1)) bytes(items.data(),items.size());
    }

private:
    std::span<const uint8_t> data;
    uint8_t *dest = nullptr;
    size_t pos = 0;
    bool valid = true;
    bool noRoom = false;
};
