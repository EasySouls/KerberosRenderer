#pragma once

#include <array>
#include <utility>
#include <functional>

namespace Kerberos {

template<typename T, std::size_t N, typename Func>
constexpr auto MapArray(const std::array<T, N>& arr, Func&& func)
{
    return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        return std::array { std::invoke(std::forward<Func>(func), arr[Is])... };
    }(std::make_index_sequence<N>{});
}

}