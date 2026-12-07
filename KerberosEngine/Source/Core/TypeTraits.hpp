#pragma once

#include <type_traits>
#include <variant>
#include <concepts>
#include <string>
#include <string_view>

template <typename T, typename Variant>
struct IsVariantMember : std::false_type{};

template <typename T, typename... Types>
struct IsVariantMember<T, std::variant<Types...>>
    : std::disjunction<std::is_same<T, Types>...> {};

template <typename T, typename Variant>
concept VariantMember = IsVariantMember<std::remove_cvref_t<T>, Variant>::value;

template <typename T>
concept StringLike = std::convertible_to<T, std::string_view> && !std::same_as<std::remove_cvref_t<T>, std::string>;